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
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::pipeline {

// Derives a deterministic, session-stable 4-hex-char tool tag nonce using pure
// C++20 SipHash-2-4 (zero OpenSSL dependency, zero heap allocations) keyed by
// process-level random (key_k0, key_k1) over the first user message anchor.
[[nodiscard]] std::array<char, 4> derive_session_tool_nonce(
    std::uint64_t key_k0,
    std::uint64_t key_k1,
    std::string_view request_body) noexcept;

// 4-state deterministic streaming automaton intercepting randomized nonce XML
// tool blocks (<lexw_call_xxxx>...</lexw_call_xxxx>) from plain-text Web LLM
// sidecars (e.g. gemini-web2api-go) without swallowing C++ template brackets.
struct XmlToolTagInterceptFsm {
  enum class State : std::uint8_t {
    kStreamingText = 0,
    kMatchingOpenTag = 1,
    kCapturingToolPayload = 2,
    kDrainingPostToolHallucination = 3,
  };

  enum class ResponseFormat : std::uint8_t {
    kUndecided = 0,
    kSse = 1,
    kNonStreamJson = 2,
  };

  static constexpr std::size_t kMaxSseLineBytes = 12 * 1024;
  static constexpr std::size_t kHoldBufCapacity = 24;
  static constexpr std::size_t kMaxToolPayloadBytes = 64 * 1024;

  State state{State::kStreamingText};
  ResponseFormat resp_format{ResponseFormat::kUndecided};

  // Fixed 16-byte "<lexw_call_xxxx>" and 17-byte "</lexw_call_xxxx>"
  std::array<char, 16> open_tag{};
  std::array<char, 17> close_tag{};

  std::array<char, kHoldBufCapacity> hold_buf{};
  std::size_t hold_len{0};

  std::array<char, kMaxSseLineBytes> sse_line_buf{};
  std::size_t sse_line_len{0};
  bool sse_line_overflowed{false};

  std::uint32_t emitted_tool_calls{0};
  bool saw_done{false};
  bool flushed_eof_residuals{false};

  void configure_nonce(std::array<char, 4> hex_nonce) noexcept;
};

struct OpenAiRequestRewriteOptions {
  std::string_view override_model{};
  std::string_view reasoning_override_model{};
  std::string_view reasoning_model_suffix{};
  std::string_view reasoning_effort_max{};

  [[nodiscard]] constexpr bool has_any_rewrite() const noexcept {
    return !override_model.empty() || !reasoning_override_model.empty() ||
           !reasoning_model_suffix.empty() || !reasoning_effort_max.empty();
  }
};

// Lightweight pure I/O-free L1A PipelineHook for same-protocol OpenAI Chat
// (`tool_mode: native`) routes that need model override or reasoning_effort
// normalization/model mapping. Takes a zero-parse, zero-copy fast path for
// ordinary requests without reasoning_effort when override_model is empty, and
// passes all response chunks (including reasoning_content / usage) zero-copy.
class OpenAiRequestRewriteHook final : public PipelineHook {
 public:
  explicit OpenAiRequestRewriteHook(
      OpenAiRequestRewriteOptions rewrite_opts,
      std::size_t max_json_document_bytes = 256 * 1024);

  [[nodiscard]] TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override;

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

 private:
  std::string override_model_{};
  std::string reasoning_override_model_{};
  std::string reasoning_model_suffix_{};
  std::string reasoning_effort_max_{};
  std::size_t max_json_doc_bytes_{256 * 1024};
  simdjson::dom::parser parser_{};
  simdjson::dom::document doc_{};
  bool parser_ready_{false};
};

// Pure I/O-free L1A PipelineHook adding native OpenAI tool_calls capability to
// text-only Web LLM sidecars (tool_mode: xml_shim). Supports both SSE streaming
// (`stream: true`) and non-streaming JSON (`stream: false`, e.g. ZCode "Test model")
// and chains directly ahead of ProtocolBridgeHook for Claude Code.
class PromptToolShimHook final : public PipelineHook {
 public:
  explicit PromptToolShimHook(
      std::array<char, 4> session_hex_nonce = {'a', '7', 'f', '2'},
      std::size_t max_json_document_bytes = 256 * 1024,
      bool emit_non_stream_as_sse = false,
      OpenAiRequestRewriteOptions rewrite_opts = {});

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

  void reset_stream_state() noexcept;

  [[nodiscard]] std::string_view open_tag_view() const noexcept {
    return std::string_view(fsm_.open_tag.data(), fsm_.open_tag.size());
  }

  [[nodiscard]] std::string_view close_tag_view() const noexcept {
    return std::string_view(fsm_.close_tag.data(), fsm_.close_tag.size());
  }

  [[nodiscard]] std::uint32_t shimmed_tool_call_count() const noexcept {
    return fsm_.emitted_tool_calls;
  }

 private:
  void process_sse_line(std::string_view raw_line,
                        core::ChunkArena& chunk_arena,
                        ArenaJsonWriter& out) noexcept;

  void feed_content_text(std::string_view chunk_id,
                         std::string_view model_name,
                         std::string_view delta_text,
                         core::ChunkArena& chunk_arena,
                         ArenaJsonWriter& out) noexcept;

  void flush_residual_buffers_as_text(std::string_view chunk_id,
                                      std::string_view model_name,
                                      ArenaJsonWriter& out) noexcept;

  void emit_openai_reasoning_chunk(std::string_view chunk_id,
                                   std::string_view model_name,
                                   std::string_view reasoning_content,
                                   std::string_view reasoning,
                                   ArenaJsonWriter& out) noexcept;

  void emit_openai_text_chunk(std::string_view chunk_id,
                              std::string_view model_name,
                              std::string_view text,
                              ArenaJsonWriter& out) noexcept;

  void emit_openai_tool_call_chunk(std::string_view chunk_id,
                                   std::string_view model_name,
                                   std::uint32_t tool_index,
                                   std::string_view tool_name,
                                   std::string_view arguments_json,
                                   ArenaJsonWriter& out) noexcept;

  [[nodiscard]] TransformResult finalize_non_stream_json_response(
      core::ChunkArena& chunk_arena) noexcept;

  std::array<char, 4> nonce_;
  std::size_t max_json_doc_bytes_{256 * 1024};
  bool emit_non_stream_as_sse_{false};
  std::string override_model_{};
  std::string reasoning_override_model_{};
  std::string reasoning_model_suffix_{};
  std::string reasoning_effort_max_{};
  XmlToolTagInterceptFsm fsm_{};
  // Pre-allocated 64KB tool JSON capture storage so steady-state chunk calls do 0 heap allocs
  std::vector<char> payload_capture_buf_{};
  std::size_t payload_len_{0};

  // Lazy spillover used ONLY when a single SSE line exceeds 12KB inline sse_line_buf
  std::string sse_spillover_line_{};

  // Lazy accumulator used ONLY when upstream replies with non-SSE JSON (`stream: false`)
  std::vector<char> non_stream_json_buf_{};
  bool non_stream_overflowed_{false};

  std::array<char, 64> last_chunk_id_buf_{"chatcmpl_lexw_shim"};
  std::size_t last_chunk_id_len_{18};
  std::array<char, 64> last_model_buf_{"gemini-web"};
  std::size_t last_model_len_{10};

  simdjson::dom::parser sse_parser_{};
  simdjson::dom::document sse_doc_{};
  simdjson::dom::parser tool_parser_{};
  simdjson::dom::document tool_doc_{};
  bool parsers_ready_{false};
};

}  // namespace lexweir::pipeline
