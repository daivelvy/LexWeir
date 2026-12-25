# Subsystem Contract: Dual-Mode HTTP/TLS Streaming Proxy Core (`L3`)

- **Owning Source Paths**: [`src/net/http_message.hpp`](../../src/net/http_message.hpp), [`src/net/http_message.cpp`](../../src/net/http_message.cpp), [`src/net/upstream_pool.hpp`](../../src/net/upstream_pool.hpp), [`src/net/upstream_pool.cpp`](../../src/net/upstream_pool.cpp), [`src/net/proxy_session.hpp`](../../src/net/proxy_session.hpp), [`src/net/proxy_session.cpp`](../../src/net/proxy_session.cpp)
- **Decoupling Header**: [`src/pipeline/pipeline_hook.hpp`](../../src/pipeline/pipeline_hook.hpp) (`PipelineHook`)
- **Verification Target**: [`tests/net/streaming_proxy_test.cpp`](../../tests/net/streaming_proxy_test.cpp) (`lexweir.net.streaming_proxy_core`)
- **Physical Layer**: `L3 src/net/` (Shared-Nothing worker-owned connection pool, zero mutexes, zero steady-state global heap allocations)

## 1. Dual-Mode Upstream Keep-Alive Pool

`UpstreamPool` maintains worker-private Keep-Alive sockets supporting both:
- **OpenSSL TLS 1.3** (`SSL_CTX_set_min_proto_version(..., TLS1_3_VERSION)`) with mandatory `SSL_set_tlsext_host_name` (SNI) and `SSL_set1_host` SAN/hostname peer verification.
- **Plaintext HTTP/1.1** for low-latency loopback/intranet targets (such as local `Gemini Web` sidecars at `127.0.0.1:4982` or intranet `vLLM` endpoints).
- Idle sockets are probed via non-blocking `poll` + `recv(..., MSG_PEEK | MSG_DONTWAIT)` before reuse; any socket reporting unread bytes or EOF is discarded immediately.

## 2. HTTP Header Hygiene & Compression Suppression

`build_sanitized_upstream_request_head` enforces three upstream invariants:
1. Rewrites `Host` to match `upstream_host[:port]` and TLS SNI verbatim.
2. Forces `Accept-Encoding: identity` so `L1A` streaming state machines always inspect uncompressed UTF-8 JSON/SSE bytes.
3. Strips RFC 9110 Hop-by-Hop headers (`Connection`, `Keep-Alive`, `Proxy-Authenticate`, `Proxy-Authorization`, `TE`, `Trailer`, `Transfer-Encoding`, `Upgrade`) plus any custom header names nominated inside the client's `Connection` header.

## 3. Zero-Buffering Backpressure & Anti-Pool-Poisoning

- `forward_single_http_transaction` flushes sanitized response headers immediately on `on_headers_complete` (recording microsecond `ttft_us`), then streams each decoded slice through `PipelineHook::on_response_chunk` inside `core::ChunkArena` (`32KB` inline), writes an HTTP/1.1 chunk synchronously with `poll` backpressure, and calls `chunk_arena.reset_chunk()` (`0` global heap allocations per chunk).
- **Anti-Pool-Poisoning Red Line**: An upstream socket is returned to `UpstreamPool` **if and only if** `llhttp` fires `on_message_complete`, the server permits Keep-Alive, and no downstream write error occurred. Mid-stream client disconnects (`Ctrl+C` / `EPIPE` / `ECONNRESET`) immediately close and discard the upstream socket.
- **Fail-Closed `502 Bad Gateway`**: Upstream dial or TLS failures return protocol-compatible JSON (`api_error` for `kAnthropicMessages`, `upstream_unavailable` for `kOpenAiChat`) without falling back to untrusted endpoints.
