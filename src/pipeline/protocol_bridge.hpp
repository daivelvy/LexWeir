#pragma once

#include "core/arena.hpp"
#include "pipeline/arena_json_writer.hpp"
#include "pipeline/pipeline_hook.hpp"
#include "pipeline/pipeline_types.hpp"

#include <simdjson.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace lexweir::pipeline {

// Returns false when IngressProto and EgressProto match and native tools are
// used, enabling L3 to bind PassThroughHook for zero-parse byte forwarding.
[[nodiscard]] constexpr bool requires_protocol_bridge(
    IngressProto ingress,
    EgressProto egress,
    ToolMode tool_mode = ToolMode::kNative) noexcept {
  if (tool_mode != ToolMode::kNative) {
    return true;
  }
  return static_cast<std::uint8_t>(ingress) != static_cast<std::uint8_t>(egress);
}

// Fixed-size downstream streaming state machine translating flat OpenAI Chat
// SSE chunks into strictly bracketed Anthropic Messages SSE events.
// Designed for placement inside SessionArena or stack with zero dynamic heap growth.
struct OpenAiToAnthropicStreamFsm {
  static constexpr std::size_t kMaxLineBytes = 12 * 1024;
  static constexpr std::size_t kMaxToolSlots = 16;

  enum class BlockKind : std::uint8_t {
    kNone = 0,
    kThinking = 1,
    kText = 2,
    kToolUse = 3,
  };

  struct ToolSlotState {
    std::int32_t anthropic_idx{-1};
    bool saw_non_empty_args{false};
  };

  std::array<char, kMaxLineBytes> line_buf{};
  std::size_t line_len{0};
  bool line_overflowed{false};

  bool message_started{false};
  bool message_stopped{false};
  BlockKind active_kind{BlockKind::kNone};
  std::uint32_t next_block_idx{0};
  std::uint32_t active_block_idx{0};
  std::int32_t active_tool_slot{-1};
  std::array<ToolSlotState, kMaxToolSlots> tool_slots{};

  std::array<char, 24> mapped_stop_reason{"end_turn"};
  std::size_t mapped_stop_reason_len{8};
  std::uint64_t input_tokens{0};
  std::uint64_t output_tokens{0};

  [[nodiscard]] std::string_view stop_reason_view() const noexcept {
    return std::string_view(mapped_stop_reason.data(), mapped_stop_reason_len);
  }

  void set_stop_reason(std::string_view reason) noexcept;
};

// Fixed-size reverse streaming state machine translating Anthropic Messages SSE
// events into OpenAI Chat Completions SSE chunks.
struct AnthropicToOpenAiStreamFsm {
  static constexpr std::size_t kMaxLineBytes = 12 * 1024;

  std::array<char, kMaxLineBytes> line_buf{};
  std::size_t line_len{0};
  bool line_overflowed{false};

  bool emitted_role{false};
  bool stream_done{false};
  std::int32_t current_tool_call_index{-1};
};

// Pure I/O-free L1A PipelineHook bridging Anthropic Messages <-> OpenAI Chat.
// Pre-allocates simdjson's parser tape once during construction so steady-state
// SSE chunk transformations execute with 0 global heap allocations.
class ProtocolBridgeHook final : public PipelineHook {
 public:
  ProtocolBridgeHook(IngressProto ingress,
                     EgressProto egress,
                     std::string_view override_model = {},
                     std::size_t max_json_document_bytes = 256 * 1024);

  [[nodiscard]] TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override;

  [[nodiscard]] TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override;

  [[nodiscard]] TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override;

  void reset_stream_state() noexcept {
    oai_to_anth_ = OpenAiToAnthropicStreamFsm{};
    anth_to_oai_ = AnthropicToOpenAiStreamFsm{};
  }

 private:
  [[nodiscard]] TransformResult rewrite_anthropic_to_openai_request(
      std::span<const std::byte> request_body,
      core::ChunkArena& chunk_arena) noexcept;

  [[nodiscard]] TransformResult rewrite_openai_to_anthropic_request(
      std::span<const std::byte> request_body,
      core::ChunkArena& chunk_arena) noexcept;

  void process_openai_sse_line(std::string_view line,
                               core::ChunkArena& chunk_arena,
                               ArenaJsonWriter& out) noexcept;

  void close_active_anthropic_block(ArenaJsonWriter& out) noexcept;
  void emit_anthropic_stream_close(ArenaJsonWriter& out) noexcept;

  void process_anthropic_sse_line(std::string_view line,
                                  core::ChunkArena& chunk_arena,
                                  ArenaJsonWriter& out) noexcept;

  IngressProto ingress_;
  EgressProto egress_;
  std::array<char, 128> override_model_buf_{};
  std::size_t override_model_len_{0};
  simdjson::dom::parser parser_{};
  simdjson::dom::document doc_{};
  bool parser_ready_{false};
  OpenAiToAnthropicStreamFsm oai_to_anth_{};
  AnthropicToOpenAiStreamFsm anth_to_oai_{};
};

}  // namespace lexweir::pipeline
