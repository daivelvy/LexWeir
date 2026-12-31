#include "pipeline/context_slimming.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <string_view>
#include <vector>

namespace lexweir::pipeline {
namespace {

[[nodiscard]] constexpr char ascii_lower(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a')
                                : static_cast<char>(c);
}

[[nodiscard]] bool contains_exact(std::string_view hay,
                                  std::string_view needle) noexcept {
  return !needle.empty() && hay.find(needle) != std::string_view::npos;
}

[[nodiscard]] bool contains_icase(std::string_view hay,
                                  std::string_view lower_needle) noexcept {
  if (lower_needle.empty() || hay.size() < lower_needle.size()) {
    return false;
  }
  const std::size_t last = hay.size() - lower_needle.size();
  for (std::size_t i = 0; i <= last; ++i) {
    bool ok = true;
    for (std::size_t j = 0; j < lower_needle.size(); ++j) {
      if (ascii_lower(static_cast<unsigned char>(hay[i + j])) != lower_needle[j]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      return true;
    }
  }
  return false;
}

void append_sv(std::pmr::vector<char>& buf, std::string_view sv) {
  buf.insert(buf.end(), sv.begin(), sv.end());
}

void append_uint(std::pmr::vector<char>& buf, std::size_t val) {
  std::array<char, 24> tmp{};
  auto [ptr, ec] = std::to_chars(tmp.data(), tmp.data() + tmp.size(), val);
  if (ec == std::errc{}) {
    append_sv(buf, std::string_view(tmp.data(), static_cast<std::size_t>(ptr - tmp.data())));
  }
}

[[nodiscard]] std::string_view persist_in_chunk_arena(
    const std::pmr::vector<char>& src,
    core::ChunkArena& arena) {
  if (src.empty()) {
    return {};
  }
  char* mem = static_cast<char*>(arena.resource()->allocate(src.size(), 1));
  std::memcpy(mem, src.data(), src.size());
  return std::string_view(mem, src.size());
}

[[nodiscard]] bool is_high_signal_diagnostic_line(std::string_view line) noexcept {
  return contains_icase(line, "error:") ||
         contains_icase(line, "[error]") ||
         contains_icase(line, "fatal") ||
         contains_icase(line, "panic:") ||
         contains_icase(line, "traceback") ||
         contains_icase(line, "exception") ||
         contains_icase(line, "assertion") ||
         contains_icase(line, "failed") ||
         contains_icase(line, "sanitizer") ||
         contains_icase(line, "caused by:") ||
         contains_icase(line, "undefined reference") ||
         contains_icase(line, "segmentation fault");
}

[[nodiscard]] bool is_log_or_stack_line(std::string_view line) noexcept {
  if (is_high_signal_diagnostic_line(line)) {
    return true;
  }
  if (contains_icase(line, "[info]") || contains_icase(line, "[debug]") ||
      contains_icase(line, "[warn]") || contains_icase(line, "warning:") ||
      contains_icase(line, "note:") || contains_exact(line, "Building ") ||
      contains_exact(line, "Linking ") || contains_exact(line, "Compiling ") ||
      contains_exact(line, "File \"") || contains_exact(line, "    at ") ||
      contains_exact(line, "\tat ") || contains_exact(line, "goroutine ") ||
      contains_exact(line, "ctest") || contains_exact(line, "make[") ||
      contains_exact(line, "ninja:") || contains_exact(line, "npm ERR!")) {
    return true;
  }
  // Common frame/progress prefixes: "#0 ", "[ 42%]", "2026-12-..."
  if (line.size() >= 4 && line[0] == '#' && line[1] >= '0' && line[1] <= '9') {
    return true;
  }
  if (line.size() >= 6 && line[0] == '[' && line.find("%]") != std::string_view::npos) {
    return true;
  }
  if (line.size() >= 10 && line[0] >= '0' && line[0] <= '9' && line[4] == '-' &&
      line[7] == '-') {
    return true;
  }
  return false;
}

[[nodiscard]] std::size_t count_newlines(std::string_view sv) noexcept {
  std::size_t count = 0;
  for (char c : sv) {
    if (c == '\n') {
      ++count;
    }
  }
  return count;
}

// Checks whether text immediately preceding an opening '{' looks like a
// function/method header (has a matching '(...)' parameter list and is not a
// control-flow keyword like if/for/while/switch/catch/else/struct/class/namespace).
[[nodiscard]] bool looks_like_function_header(std::string_view header_line) noexcept {
  const std::size_t close_paren = header_line.rfind(')');
  if (close_paren == std::string_view::npos) {
    return false;
  }
  const std::size_t open_paren = header_line.rfind('(', close_paren);
  if (open_paren == std::string_view::npos) {
    return false;
  }
  // Reject control-flow keywords right before '('
  std::size_t ident_end = open_paren;
  while (ident_end > 0 &&
         (header_line[ident_end - 1] == ' ' || header_line[ident_end - 1] == '\t')) {
    --ident_end;
  }
  std::size_t ident_start = ident_end;
  while (ident_start > 0) {
    const unsigned char c = static_cast<unsigned char>(header_line[ident_start - 1]);
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '_') {
      --ident_start;
    } else {
      break;
    }
  }
  if (ident_start == ident_end) {
    return false;
  }
  const std::string_view kw = header_line.substr(ident_start, ident_end - ident_start);
  static constexpr std::array<std::string_view, 9> kControlFlow = {
      "if", "for", "while", "switch", "catch", "else", "return", "sizeof", "alignof",
  };
  for (std::string_view cf : kControlFlow) {
    if (kw == cf) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] std::string_view extract_header_context(std::string_view src,
                                                      std::size_t open_brace_pos) noexcept {
  std::size_t start = open_brace_pos;
  std::size_t lines_back = 0;
  while (start > 0 && lines_back < 3) {
    --start;
    if (src[start] == ';' || src[start] == '{' || src[start] == '}') {
      ++start;
      break;
    }
    if (src[start] == '\n') {
      ++lines_back;
    }
  }
  return src.substr(start, open_brace_pos - start);
}

}  // namespace

AstFoldOutcome LightweightBraceAstFolder::fold_code(
    std::string_view source,
    std::string_view focus_symbol,
    std::uint32_t max_steps,
    core::ChunkArena& chunk_arena) const noexcept {
  AstFoldOutcome outcome;
  if (source.empty()) {
    outcome.status = AstFoldStatus::kUnchanged;
    return outcome;
  }

  struct FoldRange {
    std::size_t open_brace{0};
    std::size_t close_brace{0};
    std::size_t body_lines{0};
  };

  try {
    std::pmr::vector<FoldRange> folds(chunk_arena.resource());
    folds.reserve(16);

    bool in_line_comment = false;
    bool in_block_comment = false;
    bool in_double_quote = false;
    bool in_single_quote = false;
    bool escaped = false;

    std::int32_t depth = 0;
    bool tracking_func_body = false;
    std::size_t func_open_brace = 0;
    std::int32_t func_body_depth = 0;

    std::uint32_t steps = 0;
    const std::size_t n = source.size();
    for (std::size_t i = 0; i < n; ++i) {
      if (++steps > max_steps) {
        outcome.status = AstFoldStatus::kBudgetExceeded;
        return outcome;
      }

      const char c = source[i];
      const char next = (i + 1 < n) ? source[i + 1] : '\0';

      if (in_line_comment) {
        if (c == '\n') {
          in_line_comment = false;
        }
        continue;
      }
      if (in_block_comment) {
        if (c == '*' && next == '/') {
          in_block_comment = false;
          ++i;
        }
        continue;
      }
      if (in_double_quote) {
        if (escaped) {
          escaped = false;
        } else if (c == '\\') {
          escaped = true;
        } else if (c == '"') {
          in_double_quote = false;
        } else if (c == '\n') {
          // Unclosed single-line string literal -> Fail-Open parse error
          outcome.status = AstFoldStatus::kParseError;
          return outcome;
        }
        continue;
      }
      if (in_single_quote) {
        if (escaped) {
          escaped = false;
        } else if (c == '\\') {
          escaped = true;
        } else if (c == '\'') {
          in_single_quote = false;
        } else if (c == '\n') {
          outcome.status = AstFoldStatus::kParseError;
          return outcome;
        }
        continue;
      }

      if (c == '/' && next == '/') {
        in_line_comment = true;
        ++i;
        continue;
      }
      if (c == '/' && next == '*') {
        in_block_comment = true;
        ++i;
        continue;
      }
      if (c == '"') {
        in_double_quote = true;
        continue;
      }
      if (c == '\'') {
        in_single_quote = true;
        continue;
      }

      if (c == '{') {
        if (!tracking_func_body && depth <= 2) {
          const std::string_view hdr = extract_header_context(source, i);
          if (looks_like_function_header(hdr)) {
            tracking_func_body = true;
            func_open_brace = i;
            func_body_depth = depth + 1;
          }
        }
        ++depth;
      } else if (c == '}') {
        if (depth == 0) {
          outcome.status = AstFoldStatus::kParseError;
          return outcome;
        }
        if (tracking_func_body && depth == func_body_depth) {
          const std::string_view body =
              source.substr(func_open_brace + 1, i - func_open_brace - 1);
          const std::string_view hdr = extract_header_context(source, func_open_brace);
          const bool touches_focus =
              !focus_symbol.empty() &&
              (contains_exact(hdr, focus_symbol) || contains_exact(body, focus_symbol));
          const std::size_t body_lines = count_newlines(body);
          if (!touches_focus && body_lines >= min_body_lines_to_fold_) {
            folds.push_back(FoldRange{func_open_brace, i, body_lines});
          }
          tracking_func_body = false;
        }
        --depth;
      }
    }

    // Strict balanced-syntax validation: unclosed comment, string, or brace -> Fail-Open!
    if (in_block_comment || in_double_quote || in_single_quote || depth != 0) {
      outcome.status = AstFoldStatus::kParseError;
      return outcome;
    }

    if (folds.empty()) {
      outcome.status = AstFoldStatus::kUnchanged;
      return outcome;
    }

    std::pmr::vector<char> out(chunk_arena.resource());
    out.reserve(source.size());
    std::size_t cursor = 0;
    for (const auto& fr : folds) {
      if (fr.open_brace > cursor) {
        append_sv(out, source.substr(cursor, fr.open_brace - cursor));
      }
      append_sv(out, "{ /* ... folded ");
      append_uint(out, fr.body_lines);
      append_sv(out, " lines by LexWeir ... */ }");
      cursor = fr.close_brace + 1;
    }
    if (cursor < source.size()) {
      append_sv(out, source.substr(cursor));
    }

    if (out.size() >= source.size()) {
      outcome.status = AstFoldStatus::kUnchanged;
      return outcome;
    }

    outcome.status = AstFoldStatus::kFolded;
    outcome.folded_text = persist_in_chunk_arena(out, chunk_arena);
    outcome.functions_folded = static_cast<std::uint32_t>(folds.size());
    return outcome;
  } catch (...) {
    outcome.status = AstFoldStatus::kParseError;
    return outcome;
  }
}

ContextSlimResult ContextSlimmer::compact_log_only(
    std::string_view input,
    core::ChunkArena& chunk_arena) const noexcept {
  ContextSlimResult res;
  res.output = input;
  res.report.tokens_before_estimate = estimate_token_count(input);
  res.report.tokens_after_estimate = res.report.tokens_before_estimate;

  if (!config_.enable_log_compactor) {
    res.report.fallback_reason = SlimmingFallbackReason::kDisabled;
    return res;
  }
  if (input.size() <= config_.log_compact_min_bytes) {
    return res;
  }
  if (input.size() > config_.log_budget_max_bytes) {
    res.report.failed_open = true;
    res.report.fallback_reason = SlimmingFallbackReason::kBudgetExceeded;
    return res;
  }

  try {
    // Split into line views inside ChunkArena with deterministic step accounting.
    std::pmr::vector<std::string_view> lines(chunk_arena.resource());
    lines.reserve(256);

    std::uint32_t steps = 0;
    std::size_t pos = 0;
    std::size_t log_like_lines = 0;
    std::size_t consecutive_repeat_lines = 0;
    std::string_view prev_line{};
    while (pos < input.size()) {
      if (++steps > config_.max_processing_steps) {
        res.report.failed_open = true;
        res.report.fallback_reason = SlimmingFallbackReason::kBudgetExceeded;
        return res;
      }
      const std::size_t nl = input.find('\n', pos);
      const std::size_t end = (nl == std::string_view::npos) ? input.size() : nl;
      std::string_view line = input.substr(pos, end - pos);
      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      if (!lines.empty() && line == prev_line && !line.empty()) {
        ++consecutive_repeat_lines;
      }
      prev_line = line;
      if (is_log_or_stack_line(line)) {
        ++log_like_lines;
      }
      lines.push_back(line);
      pos = (nl == std::string_view::npos) ? input.size() : (nl + 1);
    }

    const std::size_t min_lines =
        config_.log_head_lines + config_.log_tail_lines + 4;
    if (lines.size() < min_lines) {
      return res;
    }

    // Require clear log/stack-trace or high-repetition signal so normal prose/code
    // is never accidentally truncated.
    const bool looks_like_log =
        (log_like_lines * 5 >= lines.size()) ||  // >= 20% log/stack lines
        (consecutive_repeat_lines * 4 >= lines.size());  // >= 25% repeated lines
    if (!looks_like_log) {
      return res;
    }

    std::pmr::vector<char> out(chunk_arena.resource());
    out.reserve(std::min<std::size_t>(input.size(), 8192));

    const std::size_t head_end = std::min(config_.log_head_lines, lines.size());
    const std::size_t tail_start =
        (lines.size() > config_.log_tail_lines)
            ? std::max(head_end, lines.size() - config_.log_tail_lines)
            : head_end;

    auto emit_line = [&](std::string_view l) {
      append_sv(out, l);
      out.push_back('\n');
    };

    // 1. Emit head lines (deduplicating long runs of identical consecutive lines)
    std::uint32_t compacted_count = 0;
    auto emit_range_dedup = [&](std::size_t from, std::size_t to) {
      std::size_t idx = from;
      while (idx < to) {
        const std::string_view cur = lines[idx];
        std::size_t run_end = idx + 1;
        while (run_end < to && lines[run_end] == cur && !cur.empty()) {
          ++run_end;
        }
        const std::size_t run_len = run_end - idx;
        emit_line(cur);
        if (run_len > 2) {
          const std::size_t omitted = run_len - 1;
          compacted_count += static_cast<std::uint32_t>(omitted);
          append_sv(out, "... [LexWeir LogCompactor: omitted ");
          append_uint(out, omitted);
          append_sv(out, " repeated lines] ...\n");
        } else if (run_len == 2) {
          emit_line(cur);
        }
        idx = run_end;
      }
    };

    emit_range_dedup(0, head_end);

    // 2. Scan middle region: keep high-signal diagnostic lines, collapse low-signal noise.
    std::size_t diag_kept = 0;
    std::size_t pending_omitted = 0;
    auto flush_omitted_marker = [&]() {
      if (pending_omitted > 0) {
        compacted_count += static_cast<std::uint32_t>(pending_omitted);
        append_sv(out, "... [LexWeir LogCompactor: compacted ");
        append_uint(out, pending_omitted);
        append_sv(out, " lines] ...\n");
        pending_omitted = 0;
      }
    };

    for (std::size_t i = head_end; i < tail_start; ++i) {
      if (++steps > config_.max_processing_steps) {
        res.report.failed_open = true;
        res.report.fallback_reason = SlimmingFallbackReason::kBudgetExceeded;
        return res;
      }
      const std::string_view cur = lines[i];
      const bool duplicate_of_prev = (i > head_end && cur == lines[i - 1] && !cur.empty());
      if (!duplicate_of_prev && diag_kept < config_.log_max_diagnostic_lines &&
          is_high_signal_diagnostic_line(cur)) {
        flush_omitted_marker();
        emit_line(cur);
        ++diag_kept;
      } else {
        ++pending_omitted;
      }
    }
    flush_omitted_marker();

    // 3. Emit tail lines (deduplicating long repeated runs)
    emit_range_dedup(tail_start, lines.size());

    if (!out.empty() && input.back() != '\n' && out.back() == '\n') {
      out.pop_back();
    }

    const std::uint64_t after_tokens =
        estimate_token_count(std::string_view(out.data(), out.size()));
    if (out.size() >= input.size() || after_tokens >= res.report.tokens_before_estimate) {
      res.report.fallback_reason = SlimmingFallbackReason::kOutputNotSmaller;
      return res;
    }

    res.output = persist_in_chunk_arena(out, chunk_arena);
    res.modified = true;
    res.report.log_compactor_applied = true;
    res.report.log_lines_compacted = compacted_count;
    res.report.tokens_after_estimate = after_tokens;
    res.report.tokens_saved_log_compactor =
        res.report.tokens_before_estimate - after_tokens;
    return res;
  } catch (...) {
    res.report.failed_open = true;
    res.report.fallback_reason = SlimmingFallbackReason::kParseError;
    return res;
  }
}

ContextSlimResult ContextSlimmer::slim_text(
    std::string_view input,
    SpanRole role,
    core::ChunkArena& chunk_arena,
    std::string_view focus_symbol) const noexcept {
  ContextSlimResult res;
  res.output = input;
  res.report.tokens_before_estimate = estimate_token_count(input);
  res.report.tokens_after_estimate = res.report.tokens_before_estimate;

  if (input.empty()) {
    return res;
  }

  std::string_view current = input;
  std::uint64_t current_tokens = res.report.tokens_before_estimate;

  // Stage A: Default-on >4KB stack-trace / build-log compaction
  if (config_.enable_log_compactor &&
      current.size() > config_.log_compact_min_bytes) {
    const ContextSlimResult log_res = compact_log_only(current, chunk_arena);
    if (log_res.report.failed_open) {
      res.report.failed_open = true;
      res.report.fallback_reason = log_res.report.fallback_reason;
    } else if (log_res.modified) {
      current = log_res.output;
      res.modified = true;
      res.report.log_compactor_applied = true;
      res.report.log_lines_compacted = log_res.report.log_lines_compacted;
      res.report.tokens_saved_log_compactor = log_res.report.tokens_saved_log_compactor;
      current_tokens = log_res.report.tokens_after_estimate;
    }
  }

  // Stage B: Strictly Opt-In semantic/AST folding (NEVER runs unless enable_ast_folding == true)
  if (config_.enable_ast_folding && role != SpanRole::kSystemPrompt &&
      current.size() >= config_.ast_fold_min_bytes) {
    if (current.size() > config_.ast_budget_max_bytes) {
      res.report.failed_open = true;
      res.report.fallback_reason = SlimmingFallbackReason::kBudgetExceeded;
    } else {
      const AstFoldingHook* hook =
          (custom_ast_hook_ != nullptr) ? custom_ast_hook_ : &default_ast_folder_;
      const AstFoldOutcome fold_out =
          hook->fold_code(current, focus_symbol, config_.max_processing_steps, chunk_arena);
      switch (fold_out.status) {
        case AstFoldStatus::kFolded: {
          const std::uint64_t folded_tokens = estimate_token_count(fold_out.folded_text);
          if (!fold_out.folded_text.empty() &&
              fold_out.folded_text.size() < current.size() &&
              folded_tokens < current_tokens) {
            res.report.tokens_saved_ast_folding = current_tokens - folded_tokens;
            res.report.ast_functions_folded = fold_out.functions_folded;
            res.report.ast_folding_applied = true;
            current = fold_out.folded_text;
            current_tokens = folded_tokens;
            res.modified = true;
          } else {
            res.report.fallback_reason = SlimmingFallbackReason::kOutputNotSmaller;
          }
          break;
        }
        case AstFoldStatus::kUnchanged:
          break;
        case AstFoldStatus::kParseError:
          res.report.failed_open = true;
          res.report.fallback_reason = SlimmingFallbackReason::kParseError;
          break;
        case AstFoldStatus::kTimeout:
          res.report.failed_open = true;
          res.report.fallback_reason = SlimmingFallbackReason::kTimeout;
          break;
        case AstFoldStatus::kBudgetExceeded:
          res.report.failed_open = true;
          res.report.fallback_reason = SlimmingFallbackReason::kBudgetExceeded;
          break;
      }
    }
  }

  res.output = current;
  res.report.tokens_after_estimate = current_tokens;
  return res;
}

}  // namespace lexweir::pipeline
