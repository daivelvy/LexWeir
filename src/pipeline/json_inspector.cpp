#include "pipeline/json_inspector.hpp"

#include "pipeline/arena_json_writer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <string_view>
#include <vector>

namespace lexweir::pipeline {
namespace {

enum class ContainerKind : std::uint8_t {
  kObject = 0,
  kArray = 1,
};

enum class ObjectScope : std::uint8_t {
  kRoot = 0,
  kMessage = 1,
  kContentBlock = 2,
  kToolCall = 3,
  kToolFunction = 4,
  kToolInput = 5,
  kGeminiPart = 6,
  kGeneric = 7,
};

struct ParserFrame {
  ContainerKind kind{ContainerKind::kObject};
  ObjectScope scope{ObjectScope::kRoot};
  SpanRole role{SpanRole::kUserText};
  bool role_override_seen{false};
  bool is_tool_use_block{false};
  bool is_tool_result_block{false};
  std::size_t span_start_index{0};
  std::string_view parent_key{};
  std::string_view current_key{};
  bool expecting_key{false};
  bool expecting_colon{false};
  bool expecting_value{false};
  bool has_element{false};
};

[[nodiscard]] constexpr bool is_json_ws(unsigned char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] constexpr int hex_val(unsigned char c) noexcept {
  if (c >= '0' && c <= '9') {
    return static_cast<int>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + static_cast<int>(c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + static_cast<int>(c - 'A');
  }
  return -1;
}

void append_utf8_codepoint(std::uint32_t cp, std::pmr::vector<char>& dst) {
  if (cp <= 0x7Fu) {
    dst.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    dst.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
    dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    dst.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
    dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    dst.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
    dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

[[nodiscard]] bool parse_hex4(std::string_view raw,
                              std::size_t pos,
                              std::uint16_t& out) noexcept {
  if (pos + 4 > raw.size()) {
    return false;
  }
  std::uint16_t val = 0;
  for (std::size_t k = 0; k < 4; ++k) {
    const int d = hex_val(static_cast<unsigned char>(raw[pos + k]));
    if (d < 0) {
      return false;
    }
    val = static_cast<std::uint16_t>((val << 4) | static_cast<std::uint16_t>(d));
  }
  out = val;
  return true;
}

[[nodiscard]] bool unescape_json_string(std::string_view raw_inner,
                                        std::pmr::vector<char>& dst) {
  dst.clear();
  dst.reserve(raw_inner.size());
  const std::size_t n = raw_inner.size();
  for (std::size_t i = 0; i < n; ++i) {
    const char c = raw_inner[i];
    if (c != '\\') {
      dst.push_back(c);
      continue;
    }
    if (i + 1 >= n) {
      return false;
    }
    const char esc = raw_inner[++i];
    switch (esc) {
      case '"':
        dst.push_back('"');
        break;
      case '\\':
        dst.push_back('\\');
        break;
      case '/':
        dst.push_back('/');
        break;
      case 'b':
        dst.push_back('\b');
        break;
      case 'f':
        dst.push_back('\f');
        break;
      case 'n':
        dst.push_back('\n');
        break;
      case 'r':
        dst.push_back('\r');
        break;
      case 't':
        dst.push_back('\t');
        break;
      case 'u': {
        std::uint16_t u1 = 0;
        if (!parse_hex4(raw_inner, i + 1, u1)) {
          return false;
        }
        i += 4;
        std::uint32_t cp = u1;
        if (u1 >= 0xD800u && u1 <= 0xDBFFu && i + 6 < n &&
            raw_inner[i + 1] == '\\' && raw_inner[i + 2] == 'u') {
          std::uint16_t u2 = 0;
          if (parse_hex4(raw_inner, i + 3, u2) && u2 >= 0xDC00u && u2 <= 0xDFFFu) {
            i += 6;
            cp = 0x10000u +
                 ((static_cast<std::uint32_t>(u1 - 0xD800u) << 10) |
                  static_cast<std::uint32_t>(u2 - 0xDC00u));
          }
        }
        append_utf8_codepoint(cp, dst);
        break;
      }
      default:
        return false;
    }
  }
  return true;
}

void append_json_escaped_body(std::string_view raw, ArenaJsonWriter& out) {
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char uc : raw) {
    switch (uc) {
      case '"':
        out.append_raw("\\\"");
        break;
      case '\\':
        out.append_raw("\\\\");
        break;
      case '\b':
        out.append_raw("\\b");
        break;
      case '\f':
        out.append_raw("\\f");
        break;
      case '\n':
        out.append_raw("\\n");
        break;
      case '\r':
        out.append_raw("\\r");
        break;
      case '\t':
        out.append_raw("\\t");
        break;
      default:
        if (uc < 0x20) {
          std::array<char, 6> esc = {'\\', 'u', '0', '0',
                                     kHex[(uc >> 4) & 0x0Fu], kHex[uc & 0x0Fu]};
          out.append_raw(std::string_view(esc.data(), esc.size()));
        } else {
          out.append_char(static_cast<char>(uc));
        }
        break;
    }
  }
}

[[nodiscard]] bool skip_json_string(std::string_view s,
                                    std::size_t& pos,
                                    std::size_t& inner_begin,
                                    std::size_t& inner_end,
                                    bool& has_escapes) noexcept {
  const std::size_t n = s.size();
  if (pos >= n || s[pos] != '"') {
    return false;
  }
  ++pos;
  inner_begin = pos;
  has_escapes = false;

  while (pos < n) {
    const unsigned char uc = static_cast<unsigned char>(s[pos]);
    if (uc == '"') {
      inner_end = pos;
      ++pos;
      return true;
    }
    if (uc < 0x20) {
      return false;
    }
    if (uc == '\\') {
      has_escapes = true;
      ++pos;
      if (pos >= n) {
        return false;
      }
      const char esc = s[pos];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
        case 'b':
        case 'f':
        case 'n':
        case 'r':
        case 't':
          ++pos;
          break;
        case 'u': {
          if (pos + 4 >= n) {
            return false;
          }
          for (std::size_t k = 1; k <= 4; ++k) {
            if (hex_val(static_cast<unsigned char>(s[pos + k])) < 0) {
              return false;
            }
          }
          pos += 5;
          break;
        }
        default:
          return false;
      }
      continue;
    }
    ++pos;
  }
  return false;
}

[[nodiscard]] bool skip_json_number(std::string_view s, std::size_t& pos) noexcept {
  const std::size_t n = s.size();
  if (pos < n && s[pos] == '-') {
    ++pos;
  }
  if (pos >= n) {
    return false;
  }
  if (s[pos] == '0') {
    ++pos;
  } else if (s[pos] >= '1' && s[pos] <= '9') {
    while (pos < n && s[pos] >= '0' && s[pos] <= '9') {
      ++pos;
    }
  } else {
    return false;
  }
  if (pos < n && s[pos] == '.') {
    ++pos;
    if (pos >= n || s[pos] < '0' || s[pos] > '9') {
      return false;
    }
    while (pos < n && s[pos] >= '0' && s[pos] <= '9') {
      ++pos;
    }
  }
  if (pos < n && (s[pos] == 'e' || s[pos] == 'E')) {
    ++pos;
    if (pos < n && (s[pos] == '+' || s[pos] == '-')) {
      ++pos;
    }
    if (pos >= n || s[pos] < '0' || s[pos] > '9') {
      return false;
    }
    while (pos < n && s[pos] >= '0' && s[pos] <= '9') {
      ++pos;
    }
  }
  return true;
}

[[nodiscard]] bool skip_json_literal(std::string_view s,
                                     std::size_t& pos,
                                     std::string_view lit) noexcept {
  if (pos + lit.size() > s.size() ||
      std::memcmp(s.data() + pos, lit.data(), lit.size()) != 0) {
    return false;
  }
  pos += lit.size();
  return true;
}

[[nodiscard]] bool classify_role_string(std::string_view role_str,
                                        SpanRole& out_role) noexcept {
  if (role_str == "system" || role_str == "developer") {
    out_role = SpanRole::kSystemPrompt;
    return true;
  }
  if (role_str == "user") {
    out_role = SpanRole::kUserText;
    return true;
  }
  if (role_str == "assistant" || role_str == "model") {
    out_role = SpanRole::kAssistantText;
    return true;
  }
  if (role_str == "tool") {
    out_role = SpanRole::kToolResultOutput;
    return true;
  }
  return false;
}

[[nodiscard]] bool should_inspect_string_value(
    const std::array<ParserFrame, JsonInspector::kMaxNestingDepth>& stack,
    std::size_t depth,
    SpanRole& out_role) noexcept {
  if (depth == 0) {
    return false;
  }
  const ParserFrame& cur = stack[depth - 1];

  // Any string inside an Anthropic tool_use.input object is inspectable tool input.
  for (std::size_t d = 0; d < depth; ++d) {
    if (stack[d].scope == ObjectScope::kToolInput) {
      out_role = SpanRole::kToolUseInput;
      return true;
    }
  }

  if (cur.kind == ContainerKind::kObject) {
    const std::string_view key = cur.current_key;
    if (cur.scope == ObjectScope::kRoot) {
      if (key == "system" || key == "instructions") {
        out_role = SpanRole::kSystemPrompt;
        return true;
      }
      if (key == "input" || key == "prompt") {
        out_role = SpanRole::kUserText;
        return true;
      }
      return false;
    }
    if (cur.scope == ObjectScope::kMessage) {
      if (key == "content" || key == "text") {
        out_role = cur.role;
        return true;
      }
      return false;
    }
    if (cur.scope == ObjectScope::kContentBlock) {
      if (key == "text" || key == "content") {
        if (cur.is_tool_result_block) {
          out_role = SpanRole::kToolResultOutput;
        } else {
          out_role = cur.role;
        }
        return true;
      }
      return false;
    }
    if (cur.scope == ObjectScope::kToolFunction) {
      if (key == "arguments") {
        out_role = SpanRole::kToolUseInput;
        return true;
      }
      return false;
    }
    if (cur.scope == ObjectScope::kGeminiPart) {
      if (key == "text") {
        out_role = cur.role;
        return true;
      }
      return false;
    }
    return false;
  }

  // Direct string elements inside an array (e.g., OpenAI Responses `input: ["..."]`
  // or `system: ["..."]` if string elements appear)
  if (cur.kind == ContainerKind::kArray) {
    if (cur.parent_key == "system") {
      out_role = SpanRole::kSystemPrompt;
      return true;
    }
    if (cur.parent_key == "input") {
      out_role = SpanRole::kUserText;
      return true;
    }
  }
  return false;
}

[[nodiscard]] ObjectScope infer_child_object_scope(
    const ParserFrame& parent,
    SpanRole& child_role) noexcept {
  child_role = parent.role;
  if (parent.kind == ContainerKind::kArray) {
    if (parent.parent_key == "messages" || parent.parent_key == "contents") {
      child_role = SpanRole::kUserText;
      return ObjectScope::kMessage;
    }
    if (parent.parent_key == "system") {
      child_role = SpanRole::kSystemPrompt;
      return ObjectScope::kContentBlock;
    }
    if (parent.parent_key == "content" || parent.parent_key == "input") {
      return ObjectScope::kContentBlock;
    }
    if (parent.parent_key == "tool_calls") {
      child_role = SpanRole::kToolUseInput;
      return ObjectScope::kToolCall;
    }
    if (parent.parent_key == "parts") {
      return ObjectScope::kGeminiPart;
    }
    return ObjectScope::kGeneric;
  }

  // Parent is an object
  const std::string_view key = parent.current_key;
  if (parent.scope == ObjectScope::kRoot && key == "systemInstruction") {
    child_role = SpanRole::kSystemPrompt;
    return ObjectScope::kMessage;
  }
  if (parent.scope == ObjectScope::kToolCall && key == "function") {
    child_role = SpanRole::kToolUseInput;
    return ObjectScope::kToolFunction;
  }
  if (parent.scope == ObjectScope::kContentBlock && key == "input") {
    child_role = SpanRole::kToolUseInput;
    return ObjectScope::kToolInput;
  }
  if (parent.scope == ObjectScope::kToolInput) {
    child_role = SpanRole::kToolUseInput;
    return ObjectScope::kToolInput;
  }
  return ObjectScope::kGeneric;
}

}  // namespace

JsonScanResult JsonInspector::scan_spans(
    std::span<const std::byte> request_body,
    std::pmr::vector<InspectedSpan>& out_spans) noexcept {
  out_spans.clear();
  const std::string_view s(reinterpret_cast<const char*>(request_body.data()),
                           request_body.size());
  const std::size_t n = s.size();
  std::size_t pos = 0;

  auto skip_ws = [&]() noexcept {
    while (pos < n && is_json_ws(static_cast<unsigned char>(s[pos]))) {
      ++pos;
    }
  };

  skip_ws();
  if (pos >= n || (s[pos] != '{' && s[pos] != '[')) {
    return JsonScanResult{false, "json_root_must_be_object_or_array"};
  }

  std::array<ParserFrame, kMaxNestingDepth> stack{};
  std::size_t depth = 0;

  auto push_container = [&](ContainerKind kind) -> bool {
    if (depth >= kMaxNestingDepth) {
      return false;
    }
    ParserFrame frame;
    frame.kind = kind;
    frame.span_start_index = out_spans.size();
    if (depth == 0) {
      frame.scope = ObjectScope::kRoot;
      frame.role = SpanRole::kUserText;
    } else {
      const ParserFrame& parent = stack[depth - 1];
      if (kind == ContainerKind::kArray) {
        frame.parent_key =
            (parent.kind == ContainerKind::kObject) ? parent.current_key : std::string_view{};
        frame.scope = parent.scope;
        frame.role =
            (frame.parent_key == "system") ? SpanRole::kSystemPrompt : parent.role;
      } else {
        frame.scope = infer_child_object_scope(parent, frame.role);
      }
    }
    if (kind == ContainerKind::kObject) {
      frame.expecting_key = true;
    } else {
      frame.expecting_value = true;
    }
    stack[depth++] = frame;
    return true;
  };

  auto value_completed = [&]() noexcept {
    if (depth == 0) {
      return;
    }
    ParserFrame& top = stack[depth - 1];
    top.has_element = true;
    top.expecting_value = false;
    top.expecting_key = false;
    top.expecting_colon = false;
  };

  try {
    const char root_ch = s[pos++];
    if (!push_container(root_ch == '{' ? ContainerKind::kObject : ContainerKind::kArray)) {
      return JsonScanResult{false, "json_max_nesting_depth_exceeded"};
    }

    while (depth > 0) {
      skip_ws();
      if (pos >= n) {
        return JsonScanResult{false, "json_unexpected_eof"};
      }

      ParserFrame& top = stack[depth - 1];
      const char c = s[pos];

      if (top.kind == ContainerKind::kObject) {
        if (top.expecting_key) {
          if (c == '}') {
            if (top.has_element) {
              return JsonScanResult{false, "json_trailing_comma_in_object"};
            }
            ++pos;
            --depth;
            value_completed();
            continue;
          }
          if (c != '"') {
            return JsonScanResult{false, "json_expected_object_key"};
          }
          std::size_t kb = 0;
          std::size_t ke = 0;
          bool kesc = false;
          if (!skip_json_string(s, pos, kb, ke, kesc)) {
            return JsonScanResult{false, "json_invalid_key_string"};
          }
          top.current_key = s.substr(kb, ke - kb);
          top.expecting_key = false;
          top.expecting_colon = true;
          continue;
        }

        if (top.expecting_colon) {
          if (c != ':') {
            return JsonScanResult{false, "json_expected_colon"};
          }
          ++pos;
          top.expecting_colon = false;
          top.expecting_value = true;
          continue;
        }

        if (!top.expecting_value) {
          if (c == ',') {
            ++pos;
            top.expecting_key = true;
            continue;
          }
          if (c == '}') {
            ++pos;
            --depth;
            value_completed();
            continue;
          }
          return JsonScanResult{false, "json_expected_comma_or_object_end"};
        }
      } else {
        // Array
        if (top.expecting_value) {
          if (c == ']') {
            if (top.has_element) {
              return JsonScanResult{false, "json_trailing_comma_in_array"};
            }
            ++pos;
            --depth;
            value_completed();
            continue;
          }
        } else {
          if (c == ',') {
            ++pos;
            top.expecting_value = true;
            continue;
          }
          if (c == ']') {
            ++pos;
            --depth;
            value_completed();
            continue;
          }
          return JsonScanResult{false, "json_expected_comma_or_array_end"};
        }
      }

      // Parse a JSON value at `pos`
      if (c == '{') {
        ++pos;
        if (!push_container(ContainerKind::kObject)) {
          return JsonScanResult{false, "json_max_nesting_depth_exceeded"};
        }
      } else if (c == '[') {
        ++pos;
        if (!push_container(ContainerKind::kArray)) {
          return JsonScanResult{false, "json_max_nesting_depth_exceeded"};
        }
      } else if (c == '"') {
        std::size_t vb = 0;
        std::size_t ve = 0;
        bool vesc = false;
        if (!skip_json_string(s, pos, vb, ve, vesc)) {
          return JsonScanResult{false, "json_invalid_value_string"};
        }
        const std::string_view raw_val = s.substr(vb, ve - vb);

        // Track message `role` and content block `type` even if ordered after `content`/`text`
        if (top.kind == ContainerKind::kObject) {
          if (top.scope == ObjectScope::kMessage && top.current_key == "role" && !vesc) {
            SpanRole parsed_role = top.role;
            if (classify_role_string(raw_val, parsed_role)) {
              top.role = parsed_role;
              top.role_override_seen = true;
              for (std::size_t idx = top.span_start_index; idx < out_spans.size(); ++idx) {
                if (out_spans[idx].span.role != SpanRole::kToolUseInput &&
                    out_spans[idx].span.role != SpanRole::kToolResultOutput) {
                  out_spans[idx].span.role = parsed_role;
                }
              }
            }
          } else if (top.scope == ObjectScope::kContentBlock &&
                     top.current_key == "type" && !vesc) {
            if (raw_val == "tool_result") {
              top.is_tool_result_block = true;
              top.role = SpanRole::kToolResultOutput;
              for (std::size_t idx = top.span_start_index; idx < out_spans.size(); ++idx) {
                out_spans[idx].span.role = SpanRole::kToolResultOutput;
              }
            } else if (raw_val == "tool_use") {
              top.is_tool_use_block = true;
            }
          }
        }

        SpanRole span_role = SpanRole::kUserText;
        if (should_inspect_string_value(stack, depth, span_role)) {
          out_spans.push_back(InspectedSpan{
              PayloadSpan{vb, ve, span_role},
              vesc,
          });
        }
        value_completed();
      } else if (c == 't') {
        if (!skip_json_literal(s, pos, "true")) {
          return JsonScanResult{false, "json_invalid_literal"};
        }
        value_completed();
      } else if (c == 'f') {
        if (!skip_json_literal(s, pos, "false")) {
          return JsonScanResult{false, "json_invalid_literal"};
        }
        value_completed();
      } else if (c == 'n') {
        if (!skip_json_literal(s, pos, "null")) {
          return JsonScanResult{false, "json_invalid_literal"};
        }
        value_completed();
      } else if (c == '-' || (c >= '0' && c <= '9')) {
        if (!skip_json_number(s, pos)) {
          return JsonScanResult{false, "json_invalid_number"};
        }
        value_completed();
      } else {
        return JsonScanResult{false, "json_unexpected_token"};
      }
    }

    skip_ws();
    if (pos != n) {
      return JsonScanResult{false, "json_trailing_characters"};
    }
    return JsonScanResult{true, {}};
  } catch (...) {
    return JsonScanResult{false, "json_scan_allocation_failed"};
  }
}

JsonInspectionResult JsonInspector::inspect_and_transform(
    std::span<const std::byte> request_body,
    core::ChunkArena& chunk_arena,
    SecretVault* vault,
    const ContextSlimmer* slimmer,
    std::string_view focus_symbol,
    PipelineMetrics* metrics_out,
    ContextSlimmingReport* slim_report_out) noexcept {
  JsonInspectionResult res;
  res.output_bytes = request_body;
  res.cow_fast_path = true;
  res.modified = false;

  if (slim_report_out != nullptr) {
    *slim_report_out = ContextSlimmingReport{};
  }

  try {
    std::pmr::vector<InspectedSpan> spans(chunk_arena.resource());
    spans.reserve(32);

    const JsonScanResult scan_res = scan_spans(request_body, spans);
    if (!scan_res.ok) {
      res.ok = false;
      res.error_reason = scan_res.error_reason;
      return res;
    }

    res.spans_scanned = static_cast<std::uint32_t>(spans.size());
    if (spans.empty() || (vault == nullptr && slimmer == nullptr)) {
      return res;
    }

    struct PendingPatch {
      std::size_t begin_offset{0};
      std::size_t end_offset{0};
      std::string_view replacement{};
    };

    std::pmr::vector<PendingPatch> patches(chunk_arena.resource());
    patches.reserve(8);
    std::pmr::vector<char> unescaped_scratch(chunk_arena.resource());

    const std::string_view raw_json(
        reinterpret_cast<const char*>(request_body.data()), request_body.size());

    for (const auto& item : spans) {
      const std::string_view raw_slice =
          raw_json.substr(item.span.begin_offset, item.span.byte_length());
      std::string_view current = raw_slice;

      if (item.has_escapes) {
        if (!unescape_json_string(raw_slice, unescaped_scratch)) {
          res.ok = false;
          res.error_reason = "json_string_unescape_failed";
          return res;
        }
        current = std::string_view(unescaped_scratch.data(), unescaped_scratch.size());
      }

      bool span_modified = false;

      // Stage A: Context Slimming (runs before SecretVault so placeholders are never folded)
      if (slimmer != nullptr) {
        const ContextSlimResult slim_res =
            slimmer->slim_text(current, item.span.role, chunk_arena, focus_symbol);
        if (slim_report_out != nullptr) {
          slim_report_out->tokens_before_estimate +=
              slim_res.report.tokens_before_estimate;
          slim_report_out->tokens_after_estimate +=
              slim_res.report.tokens_after_estimate;
          slim_report_out->tokens_saved_log_compactor +=
              slim_res.report.tokens_saved_log_compactor;
          slim_report_out->tokens_saved_ast_folding +=
              slim_res.report.tokens_saved_ast_folding;
          slim_report_out->log_lines_compacted += slim_res.report.log_lines_compacted;
          slim_report_out->ast_functions_folded += slim_res.report.ast_functions_folded;
          slim_report_out->log_compactor_applied =
              slim_report_out->log_compactor_applied ||
              slim_res.report.log_compactor_applied;
          slim_report_out->ast_folding_applied =
              slim_report_out->ast_folding_applied ||
              slim_res.report.ast_folding_applied;
          if (slim_res.report.failed_open) {
            slim_report_out->failed_open = true;
            slim_report_out->fallback_reason = slim_res.report.fallback_reason;
          }
        }
        if (metrics_out != nullptr) {
          metrics_out->log_lines_compacted += slim_res.report.log_lines_compacted;
          metrics_out->ast_functions_folded += slim_res.report.ast_functions_folded;
        }
        if (slim_res.modified) {
          current = slim_res.output;
          span_modified = true;
        }
      }

      // Stage B: Three-stage SecretVault redaction
      if (vault != nullptr) {
        const VaultTextResult vault_res = vault->vault_text(current, chunk_arena);
        if (metrics_out != nullptr) {
          metrics_out->secrets_vaulted_count += vault_res.replacements_made;
        }
        if (vault_res.modified) {
          current = vault_res.output;
          span_modified = true;
        }
      }

      if (span_modified) {
        // Persist replacement slice inside chunk_arena if it aliases unescaped_scratch
        if (item.has_escapes && current.data() == unescaped_scratch.data()) {
          char* copy = static_cast<char*>(
              chunk_arena.resource()->allocate(current.size(), 1));
          std::memcpy(copy, current.data(), current.size());
          current = std::string_view(copy, current.size());
        }
        patches.push_back(PendingPatch{
            item.span.begin_offset, item.span.end_offset, current});
      }
    }

    // Copy-on-Write fast path: zero bytes copied when nothing changed!
    if (patches.empty()) {
      res.ok = true;
      res.cow_fast_path = true;
      res.modified = false;
      res.output_bytes = request_body;
      res.spans_modified = 0;
      return res;
    }

    // Copy-on-Write rewrite path: splice only modified string spans into ChunkArena
    ArenaJsonWriter out(chunk_arena, request_body.size() + 256);
    std::size_t cursor = 0;
    for (const auto& patch : patches) {
      if (patch.begin_offset > cursor) {
        out.append_raw(raw_json.substr(cursor, patch.begin_offset - cursor));
      }
      append_json_escaped_body(patch.replacement, out);
      cursor = patch.end_offset;
    }
    if (cursor < raw_json.size()) {
      out.append_raw(raw_json.substr(cursor));
    }

    res.ok = true;
    res.cow_fast_path = false;
    res.modified = true;
    res.output_bytes = out.as_byte_span();
    res.spans_modified = static_cast<std::uint32_t>(patches.size());
    if (metrics_out != nullptr) {
      metrics_out->copy_on_write_triggered = true;
    }
    return res;
  } catch (...) {
    res.ok = false;
    res.cow_fast_path = true;
    res.modified = false;
    res.output_bytes = request_body;
    res.error_reason = "json_inspector_internal_error";
    return res;
  }
}

}  // namespace lexweir::pipeline
