#pragma once

#include "core/arena.hpp"
#include "pipeline/context_slimming.hpp"
#include "pipeline/pipeline_types.hpp"
#include "pipeline/secret_vault.hpp"

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

namespace lexweir::pipeline {

// Byte span inside an HTTP request JSON string value (excluding surrounding quotes).
struct InspectedSpan {
  PayloadSpan span{};
  bool has_escapes{false};
};

// Result of Copy-on-Write single-pass JSON inspection and optional transformation.
// When no redaction, slimming, or rewrite is triggered, `cow_fast_path == true`
// and `output_bytes` aliases the caller's original `request_body` buffer zero-copy.
struct JsonInspectionResult {
  bool ok{true};
  bool cow_fast_path{true};
  bool modified{false};
  std::span<const std::byte> output_bytes{};
  std::uint32_t spans_scanned{0};
  std::uint32_t spans_modified{0};
  std::string_view error_reason{};
};

struct JsonScanResult {
  bool ok{true};
  std::string_view error_reason{};
};

// Single-pass zero-copy RFC 8259 JSON inspector with Copy-on-Write rewrite path.
// Scans OpenAI Chat, Anthropic Messages, OpenAI Responses, and Gemini GenerateContent
// request JSON payloads in O(N) time with a fixed nesting stack (zero heap allocs
// during scanning).
class JsonInspector {
 public:
  static constexpr std::size_t kMaxNestingDepth = 64;

  // Single-pass zero-copy structural scan collecting inspectable payload string spans
  // into `out_spans` (which should use `chunk_arena.resource()`).
  [[nodiscard]] static JsonScanResult scan_spans(
      std::span<const std::byte> request_body,
      std::pmr::vector<InspectedSpan>& out_spans) noexcept;

  // Runs single-pass inspection + optional ContextSlimmer (first) + optional
  // SecretVault (second). If no span changes, returns `cow_fast_path = true`
  // with `output_bytes.data() == request_body.data()` (strict zero-copy pass-through).
  [[nodiscard]] static JsonInspectionResult inspect_and_transform(
      std::span<const std::byte> request_body,
      core::ChunkArena& chunk_arena,
      SecretVault* vault = nullptr,
      const ContextSlimmer* slimmer = nullptr,
      std::string_view focus_symbol = {},
      PipelineMetrics* metrics_out = nullptr,
      ContextSlimmingReport* slim_report_out = nullptr) noexcept;
};

}  // namespace lexweir::pipeline
