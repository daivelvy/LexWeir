#pragma once

#include "core/arena.hpp"
#include "net/http_message.hpp"
#include "net/upstream_pool.hpp"
#include "pipeline/pipeline_hook.hpp"
#include "pipeline/pipeline_types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lexweir::net {

struct ProxyTransactionStats {
  bool ok{false};
  std::uint16_t status_code{0};
  std::uint32_t retry_after_sec{0};
  bool has_retry_after{false};
  std::uint64_t ttft_us{0};
  std::uint64_t upstream_wait_us{0};
  std::size_t downstream_body_bytes{0};
  std::size_t downstream_chunks_flushed{0};
  bool reused_upstream_connection{false};
  bool returned_upstream_to_pool{false};
  bool fail_closed_502_emitted{false};
  // Zero-heap upstream usage counters sniffed from SSE / non-streaming JSON responses.
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};
  // Rewritten upstream model / reasoning_effort when request hook modified body.
  bool request_body_modified{false};
  std::array<char, 96> rewritten_model{};
  std::array<char, 24> rewritten_effort{};
};

// Formats a protocol-compatible 502 Bad Gateway JSON HTTP/1.1 response when an
// upstream (e.g. local Gemini Web sidecar or Tier 2 intranet vLLM) is unreachable.
// Never falls back to an untrusted endpoint.
[[nodiscard]] std::string format_fail_closed_502_response(
    pipeline::IngressProto ingress_proto,
    std::string_view reason);

// Forwards an already-parsed downstream HTTP/1.1 request (used by GatewayServer
// after policy route evaluation & cross-channel credential header stripping).
[[nodiscard]] ProxyTransactionStats forward_parsed_http_transaction(
    int downstream_fd,
    const ParsedHttpRequest& parsed_req,
    const UpstreamTargetSpec& target_upstream,
    std::string_view target_path_override,
    pipeline::IngressProto ingress_proto,
    pipeline::PipelineHook& hook,
    UpstreamPool& pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena,
    int io_timeout_ms = 5000);

// Convenience wrapper that reads & parses one HTTP/1.1 request from downstream_fd
// and delegates to forward_parsed_http_transaction.
[[nodiscard]] ProxyTransactionStats forward_single_http_transaction(
    int downstream_fd,
    const UpstreamTargetSpec& target_upstream,
    std::string_view target_path_override,
    pipeline::IngressProto ingress_proto,
    pipeline::PipelineHook& hook,
    UpstreamPool& pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena,
    int io_timeout_ms = 5000);

}  // namespace lexweir::net
