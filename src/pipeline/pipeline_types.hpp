#pragma once

#include "core/arena.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lexweir::pipeline {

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
  bool copy_on_write_triggered{false};
};

[[nodiscard]] constexpr std::string_view magic_token_prefix() noexcept {
  return "__AIGW_SEC_";
}

}  // namespace lexweir::pipeline
