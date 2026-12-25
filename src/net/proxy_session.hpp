#pragma once

#include "core/arena.hpp"
#include "net/http_message.hpp"
#include "net/upstream_pool.hpp"
#include "pipeline/pipeline_hook.hpp"
#include "pipeline/pipeline_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lexweir::net {

struct ProxyTransactionStats {
  bool ok{false};
  std::uint16_t status_code{0};
  std::uint64_t ttft_us{0};
  std::size_t downstream_body_bytes{0};
  std::size_t downstream_chunks_flushed{0};
  bool reused_upstream_connection{false};
  bool returned_upstream_to_pool{false};
  bool fail_closed_502_emitted{false};
};

// Formats a protocol-compatible 502 Bad Gateway JSON HTTP/1.1 response when an
// upstream (e.g. local Gemini Web sidecar or Tier 2 intranet vLLM) is unreachable.
// Never falls back to an untrusted endpoint.
[[nodiscard]] std::string format_fail_closed_502_response(
    pipeline::IngressProto ingress_proto,
    std::string_view reason);

// Forwards one complete HTTP/1.1 transaction from downstream_fd to target_upstream:
// 1. Reads downstream HTTP request & applies PipelineHook::on_request_body.
// 2. Acquires Keep-Alive connection from UpstreamPool (or emits fail-closed 502).
// 3. Writes sanitized request headers (Host==SNI, Hop-by-Hop stripped, Accept-Encoding: identity).
// 4. Streams upstream response headers immediately (recording TTFT), then loops:
//    read slice -> PipelineHook::on_response_chunk -> HTTP/1.1 chunked write ->
//    chunk_arena.reset_chunk() (0 steady-state global heap allocations, natural TCP backpressure).
// 5. Anti-pool-poisoning invariant: returns upstream connection to pool ONLY if
//    llhttp fired on_message_complete AND downstream never disconnected mid-stream.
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
