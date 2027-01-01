#pragma once

#include "core/arena.hpp"
#include "pipeline/arena_json_writer.hpp"
#include "pipeline/pipeline_hook.hpp"
#include "pipeline/pipeline_types.hpp"
#include "pipeline/secret_vault.hpp"

#include <simdjson.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace lexweir::pipeline {

// Four streaming restoration channels supported by the dual-layer SSE HoldBackRestorer.
enum class RestoreChannel : std::uint8_t {
  kAnthropicTextDelta = 0,       // Anthropic: delta.type == "text_delta" ("text")
  kAnthropicInputJsonDelta = 1,  // Anthropic: delta.type == "input_json_delta" ("partial_json")
  kOpenAiDeltaContent = 2,       // OpenAI:    choices[0].delta.content
  kOpenAiFunctionArguments = 3,  // OpenAI:    choices[0].delta.tool_calls[i].function.arguments
};

inline constexpr std::size_t kRestoreChannelCount = 4;

// Zero-plaintext, zero-heap per-channel restoration counters emitted to L3/L4
// observability & ControlPlane X-Ray v2 IPC layers.
struct RestorerChannelTelemetry {
  std::uint64_t total_restored{0};
  std::array<std::uint64_t, kRestoreChannelCount> per_channel_restored{};
  std::uint64_t unknown_placeholders_passthrough{0};
  std::uint64_t holdback_flushes{0};
  std::uint32_t max_hold_bytes_observed{0};
};

// Per-channel fixed 24-byte holdback state (0 heap allocations).
struct ChannelHoldState {
  static constexpr std::size_t kHoldBufCapacity = 24;
  static constexpr std::size_t kMaxHoldPrefixLen = kSecretPlaceholderLength - 1;  // 15B

  std::array<char, kHoldBufCapacity> hold_buf{};
  std::size_t hold_len{0};

  // Context metadata used to emit valid synthetic flush frames on block stop / [DONE] / EOF.
  std::uint32_t block_index{0};
  std::array<char, 64> chunk_id{};
  std::size_t chunk_id_len{0};
  std::array<char, 64> model_name{};
  std::size_t model_name_len{0};
  bool active{false};

  void set_openai_context(std::string_view id,
                          std::string_view model,
                          std::uint32_t idx) noexcept;
  void clear_hold() noexcept { hold_len = 0; }
};

static_assert(ChannelHoldState::kHoldBufCapacity == 24,
              "Each HoldBackRestorer channel must maintain a fixed 24-byte hold_buf.");

// Dual-layer pure I/O-free SSE HoldBackRestorer:
//   Layer 1: Fixed inline SSE line splitter (arbitrary 1..17B+ chunk splits)
//   Layer 2: 4-channel 24B hold_buf_ placeholder restorer with secondary JSON
//            escaping for inner JSON fragment channels (`input_json_delta` and
//            `function.arguments`).
//
// Pre-allocates simdjson tape once on construction so steady-state SSE chunks
// allocate exclusively from ChunkArena (0 global heap allocations after reset_chunk()).
class HoldBackRestorer final : public PipelineHook {
 public:
  static constexpr std::size_t kMaxSseLineBytes = 16 * 1024;

  explicit HoldBackRestorer(const SecretVault& vault,
                            std::size_t max_json_document_bytes = 16 * 1024);

  HoldBackRestorer(const HoldBackRestorer&) = delete;
  HoldBackRestorer& operator=(const HoldBackRestorer&) = delete;

  // PipelineHook interface (on_request_body is a zero-copy pass-through).
  [[nodiscard]] TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    return TransformResult{request_body, false, true, {}};
  }

  [[nodiscard]] TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    return process_chunk(upstream_chunk, chunk_arena);
  }

  [[nodiscard]] TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    return finish(chunk_arena);
  }

  // Direct streaming API for callers operating outside PipelineHook.
  [[nodiscard]] TransformResult process_chunk(
      std::span<const std::byte> upstream_chunk,
      core::ChunkArena& chunk_arena) noexcept;

  [[nodiscard]] TransformResult finish(core::ChunkArena& chunk_arena) noexcept;

  void reset() noexcept;

  [[nodiscard]] std::uint64_t restored_placeholders_count() const noexcept {
    return restored_placeholders_;
  }

  [[nodiscard]] std::uint64_t channel_restored_count(
      RestoreChannel ch) const noexcept {
    return channel_restored_counts_[static_cast<std::size_t>(ch)];
  }

  [[nodiscard]] RestorerChannelTelemetry telemetry() const noexcept {
    RestorerChannelTelemetry t{};
    t.total_restored = restored_placeholders_;
    t.per_channel_restored = channel_restored_counts_;
    t.unknown_placeholders_passthrough = unknown_placeholders_passthrough_;
    t.holdback_flushes = holdback_flushes_;
    t.max_hold_bytes_observed = max_hold_bytes_observed_;
    return t;
  }

  [[nodiscard]] std::size_t channel_hold_len(RestoreChannel ch) const noexcept {
    return channels_[static_cast<std::size_t>(ch)].hold_len;
  }

  [[nodiscard]] bool is_parser_ready() const noexcept { return parser_ready_; }

 private:
  void process_sse_line(std::string_view raw_line,
                        bool had_cr,
                        bool has_newline,
                        core::ChunkArena& chunk_arena,
                        std::pmr::vector<char>& restored_scratch,
                        ArenaJsonWriter& out) noexcept;

  void feed_channel_text(RestoreChannel channel,
                         std::string_view incoming,
                         bool inner_json_escape,
                         std::pmr::vector<char>& out_text) noexcept;

  void flush_channel_frame(RestoreChannel channel, ArenaJsonWriter& out) noexcept;
  void flush_anthropic_channels(ArenaJsonWriter& out) noexcept;
  void flush_openai_channels(ArenaJsonWriter& out) noexcept;
  void flush_all_channels(ArenaJsonWriter& out) noexcept;
  void emit_pending_anthropic_delta_event(ArenaJsonWriter& out) noexcept;

  void emit_anthropic_frame(RestoreChannel channel,
                            std::uint32_t block_index,
                            std::string_view payload,
                            bool include_event_prefix,
                            ArenaJsonWriter& out) noexcept;

  void emit_openai_content_frame(const ChannelHoldState& st,
                                 std::string_view content,
                                 ArenaJsonWriter& out) noexcept;

  void emit_openai_tool_args_frame(const ChannelHoldState& st,
                                   std::string_view args_fragment,
                                   ArenaJsonWriter& out) noexcept;

  const SecretVault& vault_;
  std::size_t max_json_doc_bytes_{16 * 1024};

  // Layer 1: Fixed inline SSE line buffer + pre-padded SIMDJSON parse scratch buffer
  std::array<char, kMaxSseLineBytes> line_buf_{};
  std::size_t line_len_{0};
  bool line_overflowed_{false};
  bool saw_anthropic_event_line_{false};
  bool pending_anthropic_delta_event_{false};
  bool pending_anthropic_delta_event_had_cr_{false};

  alignas(64) std::array<std::uint8_t, kMaxSseLineBytes + simdjson::SIMDJSON_PADDING>
      parse_scratch_{};

  // Layer 2: 4 independent 24B hold_buf_ channel states
  std::array<ChannelHoldState, kRestoreChannelCount> channels_{};
  std::uint64_t restored_placeholders_{0};
  std::array<std::uint64_t, kRestoreChannelCount> channel_restored_counts_{};
  std::uint64_t unknown_placeholders_passthrough_{0};
  std::uint64_t holdback_flushes_{0};
  std::uint32_t max_hold_bytes_observed_{0};

  simdjson::dom::parser parser_{};
  simdjson::dom::document doc_{};
  bool parser_ready_{false};
};

}  // namespace lexweir::pipeline
