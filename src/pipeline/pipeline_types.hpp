#pragma once

#include "core/arena.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lexweir::pipeline {

// Downstream Coding Agent wire protocol family
enum class IngressProto : std::uint8_t {
  kAnthropicMessages = 0,  // Claude Code (/v1/messages)
  kOpenAiChat = 1,         // ZCode, Cursor, OpenCode (/v1/chat/completions)
  kOpenAiResponses = 2,    // Codex CLI (/v1/responses)
  kGeminiGenerate = 3,     // Gemini CLI (/v1beta/models/*:streamGenerateContent)
};

// Upstream LLM provider wire protocol family
enum class EgressProto : std::uint8_t {
  kAnthropicMessages = 0,
  kOpenAiChat = 1,
  kOpenAiResponses = 2,
  kGeminiGenerate = 3,
};

// Tool-calling capability mode of the target upstream
enum class ToolMode : std::uint8_t {
  kNative = 0,   // Upstream supports native structured tools / tool_calls JSON
  kXmlShim = 1,  // Web-session sidecar (e.g. Gemini Web) requiring PromptToolShim
};

enum class SpanRole : std::uint8_t {
  kSystemPrompt = 0,
  kUserText = 1,
  kAssistantText = 2,
  kToolUseInput = 3,
  kToolResultOutput = 4,
};

// Zero-copy byte range [begin_offset, end_offset) located inside the padded
// HTTP request body buffer inspected by simdjson::ondemand.
struct PayloadSpan {
  std::size_t begin_offset{0};
  std::size_t end_offset{0};
  SpanRole role{SpanRole::kUserText};

  [[nodiscard]] constexpr std::size_t byte_length() const noexcept {
    return end_offset >= begin_offset ? (end_offset - begin_offset) : 0;
  }
};

struct PipelineMetrics {
  std::uint32_t secrets_vaulted_count{0};
  std::uint32_t log_lines_compacted{0};
  std::uint32_t ast_functions_folded{0};
  std::uint32_t xml_tool_calls_shimmed{0};
  bool copy_on_write_triggered{false};
  bool protocol_bridged{false};
};

[[nodiscard]] constexpr std::string_view magic_token_prefix() noexcept {
  return "__LEXW_SEC_";
}

}  // namespace lexweir::pipeline
