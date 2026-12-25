#pragma once

#include "core/arena.hpp"
#include "pipeline/pipeline_types.hpp"

#include <cstddef>
#include <span>
#include <string_view>

namespace lexweir::pipeline {

// Header-First parallel collaboration contract between L3 (src/net/) and
// L1A (src/pipeline/). Pure I/O-free: operates strictly on memory spans and
// two-tier std::pmr arenas so L3 network engineers and L1A algorithm engineers
// can develop and test in parallel git worktrees with zero file collisions.
struct TransformResult {
  std::span<const std::byte> output_bytes{};
  bool modified{false};
  bool ok{true};
  std::string_view error_reason{};
};

class PipelineHook {
 public:
  virtual ~PipelineHook() = default;

  // Inspects or rewrites the complete upstream request body (e.g. log slimming,
  // secret vaulting, Anthropic->OpenAI protocol rewrite, or XML tool schema injection).
  // When modified == false, L3 forwards request_body zero-copy.
  [[nodiscard]] virtual TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept = 0;

  // Transforms a single incoming upstream SSE / HTTP body chunk inside chunk_arena.
  // L3 flushes output_bytes immediately via async_write and then calls chunk_arena.reset_chunk().
  [[nodiscard]] virtual TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept = 0;

  // Called once when upstream reaches clean EOF so hold-back state machines
  // (OpenAiToAnthropicStreamFsm / XmlToolTagInterceptFsm / HoldBackRestorer)
  // can flush any trailing buffered bytes or closing SSE events.
  [[nodiscard]] virtual TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept = 0;
};

// Default zero-copy pass-through hook used when IngressProto == EgressProto
// and no payload mutation is active.
class PassThroughHook final : public PipelineHook {
 public:
  [[nodiscard]] TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& /*session_arena*/,
      core::ChunkArena& /*chunk_arena*/) noexcept override {
    return TransformResult{request_body, false, true, {}};
  }

  [[nodiscard]] TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& /*session_arena*/,
      core::ChunkArena& /*chunk_arena*/) noexcept override {
    return TransformResult{upstream_chunk, false, true, {}};
  }

  [[nodiscard]] TransformResult on_response_end(
      core::SessionArena& /*session_arena*/,
      core::ChunkArena& /*chunk_arena*/) noexcept override {
    return TransformResult{{}, false, true, {}};
  }
};

}  // namespace lexweir::pipeline
