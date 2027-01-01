#pragma once

#include "core/arena.hpp"
#include "pipeline/pipeline_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lexweir::pipeline {

enum class SlimmingFallbackReason : std::uint8_t {
  kNone = 0,
  kParseError = 1,
  kTimeout = 2,
  kBudgetExceeded = 3,
  kOutputNotSmaller = 4,
  kDisabled = 5,
};

[[nodiscard]] constexpr std::string_view to_string(
    SlimmingFallbackReason reason) noexcept {
  switch (reason) {
    case SlimmingFallbackReason::kNone:
      return "none";
    case SlimmingFallbackReason::kParseError:
      return "parse_error";
    case SlimmingFallbackReason::kTimeout:
      return "timeout";
    case SlimmingFallbackReason::kBudgetExceeded:
      return "budget_exceeded";
    case SlimmingFallbackReason::kOutputNotSmaller:
      return "output_not_smaller";
    case SlimmingFallbackReason::kDisabled:
      return "disabled";
  }
  return "unknown";
}

enum class AstFoldStatus : std::uint8_t {
  kFolded = 0,
  kUnchanged = 1,
  kParseError = 2,
  kTimeout = 3,
  kBudgetExceeded = 4,
};

struct AstFoldOutcome {
  AstFoldStatus status{AstFoldStatus::kUnchanged};
  std::string_view folded_text{};
  std::uint32_t functions_folded{0};
};

// Pure L1A extension interface for semantic/AST code folding (e.g. future
// tree-sitter integration or built-in lightweight structural folder).
class AstFoldingHook {
 public:
  virtual ~AstFoldingHook() = default;

  [[nodiscard]] virtual AstFoldOutcome fold_code(
      std::string_view source,
      std::string_view focus_symbol,
      std::uint32_t max_steps,
      core::ChunkArena& chunk_arena) const noexcept = 0;
};

// Built-in pure C++20 structural brace-scope folder (zero external dependencies).
// Strict Fail-Open on unbalanced braces, unclosed string/comment literals, or
// exceeded step budgets.
class LightweightBraceAstFolder final : public AstFoldingHook {
 public:
  explicit LightweightBraceAstFolder(std::size_t min_body_lines_to_fold = 6) noexcept
      : min_body_lines_to_fold_(min_body_lines_to_fold) {}

  [[nodiscard]] AstFoldOutcome fold_code(
      std::string_view source,
      std::string_view focus_symbol,
      std::uint32_t max_steps,
      core::ChunkArena& chunk_arena) const noexcept override;

 private:
  std::size_t min_body_lines_to_fold_{6};
};

struct ContextSlimmingConfig {
  // Default-enabled lossless-diagnostic compaction for >4KB logs / stack traces.
  bool enable_log_compactor{true};
  std::size_t log_compact_min_bytes{4096};
  std::size_t log_head_lines{12};
  std::size_t log_tail_lines{20};
  std::size_t log_max_diagnostic_lines{24};
  std::size_t log_budget_max_bytes{4 * 1024 * 1024};

  // Semantic-lossy AST/code folding is STRICTLY Opt-In (default false).
  bool enable_ast_folding{false};
  std::size_t ast_fold_min_bytes{512};
  std::size_t ast_budget_max_bytes{512 * 1024};

  // Deterministic step budget cap -> Fail-Open lossless fallback if exceeded.
  std::uint32_t max_processing_steps{500000};
};

static_assert(!ContextSlimmingConfig{}.enable_ast_folding,
              "Semantic-lossy AST folding MUST default to false (strictly Opt-In).");

struct ContextSlimmingReport {
  std::uint64_t tokens_before_estimate{0};
  std::uint64_t tokens_after_estimate{0};
  std::uint64_t tokens_saved_log_compactor{0};
  std::uint64_t tokens_saved_ast_folding{0};
  std::uint32_t log_lines_compacted{0};
  std::uint32_t ast_functions_folded{0};
  bool log_compactor_applied{false};
  bool ast_folding_applied{false};
  bool failed_open{false};
  SlimmingFallbackReason fallback_reason{SlimmingFallbackReason::kNone};
};

struct ContextSlimResult {
  std::string_view output{};
  bool modified{false};
  ContextSlimmingReport report{};
};

[[nodiscard]] constexpr std::uint64_t estimate_token_count(
    std::string_view text) noexcept {
  return text.empty() ? 0u : static_cast<std::uint64_t>((text.size() + 3u) / 4u);
}

// Pure I/O-free L1A Context Slimmer combining:
//  1) Default-on >4KB stack-trace / build-log compactor (Log Compactor)
//  2) Strictly Opt-In (default false) AST/structural code folding hook
// Both operators enforce Fail-Open lossless fallback on parse errors, timeouts,
// or budget overflows and record exact token estimates + fallback reasons.
class ContextSlimmer {
 public:
  explicit ContextSlimmer(ContextSlimmingConfig config = {},
                          const AstFoldingHook* custom_ast_hook = nullptr) noexcept
      : config_(config), custom_ast_hook_(custom_ast_hook) {}

  [[nodiscard]] const ContextSlimmingConfig& config() const noexcept {
    return config_;
  }

  [[nodiscard]] ContextSlimResult slim_text(
      std::string_view input,
      SpanRole role,
      core::ChunkArena& chunk_arena,
      std::string_view focus_symbol = {}) const noexcept;

  [[nodiscard]] ContextSlimResult compact_log_only(
      std::string_view input,
      core::ChunkArena& chunk_arena) const noexcept;

 private:
  ContextSlimmingConfig config_;
  LightweightBraceAstFolder default_ast_folder_{};
  const AstFoldingHook* custom_ast_hook_{nullptr};
};

}  // namespace lexweir::pipeline
