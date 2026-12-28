#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::guards {

struct IncludeDirective {
  std::size_t line{1};
  std::string header;
  bool is_angled{false};  // true for <...>, false for "..."
};

struct StrippedCodeLine {
  std::size_t line{1};
  int brace_depth_at_start{0};
  std::string code;  // Comments & string/char literal bodies replaced with spaces
};

struct StringLiteral {
  std::size_t line{1};
  std::string value;
};

struct ScannedTranslationUnit {
  std::vector<IncludeDirective> includes;
  std::vector<StrippedCodeLine> lines;
  std::vector<StringLiteral> string_literals;
};

// Lexical C++20 scanner that strips // line comments, /* ... */ block comments,
// "..." escaped string literals, R"delim(...)delim" raw string literals, and
// '...' char literals while preserving exact 1-based line numbers.
// Prevents false positives on comments/docstrings while catching real violations.
inline ScannedTranslationUnit scan_cpp_source(std::string_view src) {
  enum class State {
    kCode,
    kLineComment,
    kBlockComment,
    kStringLiteral,
    kRawStringLiteral,
    kCharLiteral,
  };

  ScannedTranslationUnit out;
  State state = State::kCode;
  std::string raw_delim;

  std::size_t current_line = 1;
  int brace_depth = 0;
  int line_start_brace_depth = 0;
  std::string clean_line;
  std::string cur_string;
  std::size_t cur_string_line = 1;

  auto flush_line = [&]() {
    // Parse #include directive if present on this stripped line.
    // Note: #include header names themselves are scanned before literal masking
    // by inspecting the raw line slice when '#' leads the stripped line.
    out.lines.push_back(
        StrippedCodeLine{current_line, line_start_brace_depth, clean_line});
    clean_line.clear();
    ++current_line;
    line_start_brace_depth = brace_depth;
  };

  // Track raw line start index so #include <...> or "..." retains its header name
  // even though normal string literals are masked out in clean_line.
  std::size_t line_begin_idx = 0;

  auto try_extract_include = [&](std::size_t line_end_idx,
                                 std::string_view masked_line,
                                 std::size_t line_no) {
    // Quick check: first non-space char in masked_line must be '#'
    std::size_t p = 0;
    while (p < masked_line.size() &&
           (masked_line[p] == ' ' || masked_line[p] == '\t')) {
      ++p;
    }
    if (p >= masked_line.size() || masked_line[p] != '#') {
      return;
    }
    ++p;
    while (p < masked_line.size() &&
           (masked_line[p] == ' ' || masked_line[p] == '\t')) {
      ++p;
    }
    constexpr std::string_view kInc = "include";
    if (masked_line.substr(p, kInc.size()) != kInc) {
      return;
    }
    p += kInc.size();
    if (p < masked_line.size() &&
        std::isalnum(static_cast<unsigned char>(masked_line[p]))) {
      return;
    }

    // Extract target header from raw line slice starting at offset p
    std::string_view raw_line = src.substr(line_begin_idx, line_end_idx - line_begin_idx);
    while (p < raw_line.size() && (raw_line[p] == ' ' || raw_line[p] == '\t')) {
      ++p;
    }
    if (p >= raw_line.size()) {
      return;
    }
    const char opener = raw_line[p];
    if (opener != '<' && opener != '"') {
      return;
    }
    const char closer = (opener == '<') ? '>' : '"';
    const std::size_t close_pos = raw_line.find(closer, p + 1);
    if (close_pos == std::string_view::npos) {
      return;
    }
    out.includes.push_back(IncludeDirective{
        line_no,
        std::string(raw_line.substr(p + 1, close_pos - (p + 1))),
        opener == '<',
    });
  };

  std::size_t i = 0;
  while (i < src.size()) {
    const char c = src[i];
    const char next = (i + 1 < src.size()) ? src[i + 1] : '\0';

    if (c == '\n') {
      if (state == State::kLineComment) {
        state = State::kCode;
      } else if (state == State::kRawStringLiteral) {
        cur_string += '\n';
      }
      try_extract_include(i, clean_line, current_line);
      flush_line();
      ++i;
      line_begin_idx = i;
      continue;
    }

    if (c == '\r') {
      ++i;
      continue;
    }

    switch (state) {
      case State::kCode: {
        if (c == '/' && next == '/') {
          state = State::kLineComment;
          clean_line += "  ";
          i += 2;
          break;
        }
        if (c == '/' && next == '*') {
          state = State::kBlockComment;
          clean_line += "  ";
          i += 2;
          break;
        }
        // Raw string literal: R"delim(...)delim"
        if (c == 'R' && next == '"') {
          const std::size_t paren = src.find('(', i + 2);
          const std::size_t nl = src.find('\n', i + 2);
          if (paren != std::string_view::npos &&
              (nl == std::string_view::npos || paren < nl)) {
            raw_delim = ")" + std::string(src.substr(i + 2, paren - (i + 2))) + "\"";
            state = State::kRawStringLiteral;
            cur_string.clear();
            cur_string_line = current_line;
            clean_line += "\"\"";
            i = paren + 1;
            break;
          }
        }
        if (c == '"') {
          state = State::kStringLiteral;
          cur_string.clear();
          cur_string_line = current_line;
          clean_line += '"';
          ++i;
          break;
        }
        if (c == '\'') {
          state = State::kCharLiteral;
          clean_line += '\'';
          ++i;
          break;
        }
        if (c == '{') {
          ++brace_depth;
        } else if (c == '}' && brace_depth > 0) {
          --brace_depth;
        }
        clean_line += c;
        ++i;
        break;
      }

      case State::kLineComment: {
        clean_line += ' ';
        ++i;
        break;
      }

      case State::kBlockComment: {
        if (c == '*' && next == '/') {
          state = State::kCode;
          clean_line += "  ";
          i += 2;
        } else {
          clean_line += ' ';
          ++i;
        }
        break;
      }

      case State::kStringLiteral: {
        if (c == '\\' && i + 1 < src.size() && src[i + 1] != '\n') {
          cur_string += c;
          cur_string += src[i + 1];
          clean_line += "  ";
          i += 2;
        } else if (c == '"') {
          state = State::kCode;
          out.string_literals.push_back(
              StringLiteral{cur_string_line, std::move(cur_string)});
          cur_string.clear();
          clean_line += '"';
          ++i;
        } else {
          cur_string += c;
          clean_line += ' ';
          ++i;
        }
        break;
      }

      case State::kRawStringLiteral: {
        if (src.substr(i, raw_delim.size()) == raw_delim) {
          state = State::kCode;
          out.string_literals.push_back(
              StringLiteral{cur_string_line, std::move(cur_string)});
          cur_string.clear();
          clean_line += ' ';
          i += raw_delim.size();
        } else {
          cur_string += c;
          clean_line += ' ';
          ++i;
        }
        break;
      }

      case State::kCharLiteral: {
        if (c == '\\' && i + 1 < src.size() && src[i + 1] != '\n') {
          clean_line += "  ";
          i += 2;
        } else if (c == '\'') {
          state = State::kCode;
          clean_line += '\'';
          ++i;
        } else {
          clean_line += ' ';
          ++i;
        }
        break;
      }
    }
  }

  if (!clean_line.empty() || line_begin_idx < src.size()) {
    try_extract_include(src.size(), clean_line, current_line);
    out.lines.push_back(
        StrippedCodeLine{current_line, line_start_brace_depth, clean_line});
  }
  return out;
}

inline bool contains_identifier_token(std::string_view code,
                                      std::string_view token) noexcept {
  auto is_ident_char = [](char ch) noexcept {
    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
  };

  std::size_t pos = 0;
  while ((pos = code.find(token, pos)) != std::string_view::npos) {
    const bool left_ok = (pos == 0) || !is_ident_char(code[pos - 1]);
    const std::size_t end = pos + token.size();
    const bool right_ok = (end >= code.size()) || !is_ident_char(code[end]);
    if (left_ok && right_ok) {
      return true;
    }
    pos += 1;
  }
  return false;
}

inline bool contains_ipv4_wildcard(std::string_view text) noexcept {
  constexpr std::string_view kWildcard = "0.0.0.0";
  auto is_digit = [](char ch) noexcept {
    return ch >= '0' && ch <= '9';
  };

  std::size_t pos = 0;
  while ((pos = text.find(kWildcard, pos)) != std::string_view::npos) {
    const bool left_ok = (pos == 0) || !is_digit(text[pos - 1]);
    const std::size_t end = pos + kWildcard.size();
    const bool right_ok = (end >= text.size()) || !is_digit(text[end]);
    if (left_ok && right_ok) {
      return true;
    }
    pos += 1;
  }
  return false;
}

}  // namespace lexweir::guards
