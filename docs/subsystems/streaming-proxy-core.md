# Subsystem Contract: Dual-Mode HTTP/TLS Streaming Proxy Core & Live `GatewayServer` (`L3`)

- **Owning Source Paths**: [`src/net/http_message.hpp`](../../src/net/http_message.hpp), [`src/net/http_message.cpp`](../../src/net/http_message.cpp), [`src/net/upstream_pool.hpp`](../../src/net/upstream_pool.hpp), [`src/net/upstream_pool.cpp`](../../src/net/upstream_pool.cpp), [`src/net/proxy_session.hpp`](../../src/net/proxy_session.hpp), [`src/net/proxy_session.cpp`](../../src/net/proxy_session.cpp), [`src/net/gateway_server.hpp`](../../src/net/gateway_server.hpp), [`src/net/gateway_server.cpp`](../../src/net/gateway_server.cpp)
- **Decoupling Header**: [`src/pipeline/pipeline_hook.hpp`](../../src/pipeline/pipeline_hook.hpp) (`PipelineHook`)
- **Verification Targets**: [`tests/net/streaming_proxy_test.cpp`](../../tests/net/streaming_proxy_test.cpp), [`tests/net/gateway_e2e_test.cpp`](../../tests/net/gateway_e2e_test.cpp)
- **Physical Layer**: `L3 src/net/` (Shared-Nothing worker-owned connection pool, zero mutexes, zero steady-state global heap allocations)

## 1. End-to-End `GatewayServer` Pipeline (`L1B -> L1A -> L3`)

`GatewayServer` binds a non-blocking loopback TCP socket (`127.0.0.1:3425` for `lexweir serve`, or `127.0.0.1:0` ephemeral port via `getsockname` for `lexweir wrap`) and dispatches accepted connections across Shared-Nothing worker threads without data-plane mutexes:

1. Loads the active immutable `RuntimeGatewayPolicy` from `RcuGatewayPolicyManager` (hot-reloaded atomically on `SIGHUP` with monotonically increasing `rev()`).
2. Checks the lock-free atomic emergency Kill Switch (`set_kill_switch` / `is_kill_switch_active`): while active, all proxied `/agent/*` and `/v1/*` requests fail closed immediately with `503 gateway_killed` and zero upstream dials, while disabling resumes forwarding seamlessly without restarting listeners.
3. Selects the target upstream via `RuntimeGatewayPolicy::select_upstream_with_failover` backed by a fixed-capacity 64-slot lock-free atomic 429 cooldown table (CAS expired-slot reclamation, zero mutexes, zero steady-state heap): HTTP `429` responses enter cooldown **only** when an eligible failover peer exists (preferring upstream `Retry-After` delta-seconds over `cooldown_sec`) so subsequent requests switch to healthy same-tier peers by `weight` while honoring `no_cross_tier_failover`, `allowed_tiers`, and `confidential_min_tier`. Single-upstream routes or pools where all peers in the primary's tier are cooling fall back to the primary upstream for transparent `429` passthrough (never circuit-breaking for `60s` or emitting `400 confidential_*` on pool exhaustion).
4. Evaluates `policy::evaluate_agent_route` (`400 confidential_blocked_on_web_sidecar`, `400 confidential_blocked_cross_tier`, `403 tier_not_allowed`, `403 dns_rebinding_blocked`, `400 duplicate_v1_prefix`) and strips downstream commercial credentials (`Authorization`, `x-api-key`, `x-goog-api-key`, `anthropic-beta`, `anthropic-version`) on cross-channel and `web_session_sidecar` (Tier 3 forced `auth_mode: replace`) routes.
5. Selects and chains the active `PipelineHook`:
   - `PassThroughHook` when `IngressProto == EgressProto` and `ToolMode::kNative`;
   - `PromptToolShimHook` when `ZCode` (`kOpenAiChat`) calls a text-only `Gemini Web` sidecar (`kXmlShim`);
   - `ProtocolBridgeHook` when `Claude Code` (`kAnthropicMessages`) calls a native OpenAI upstream (`GLM`, `DeepSeek`, `vLLM`);
   - `ChainedBridgeAndShimHook` when `Claude Code` (`kAnthropicMessages`) calls a text-only `Gemini Web` sidecar (`Anthropic <-> OpenAI <-> XML Tool Shim`).
6. Exposes `GET /healthz` returning JSON liveness (`"ok"` or `"killed"`), active `policy_generation` / `policy_rev`, `kill_switch` state, and atomic request/shimmed-tool/audit/kill-switch counters.

## 2. Dual-Mode Upstream Pool, Backpressure & Anti-Pool-Poisoning

- `GatewayServer` decouples downstream client Keep-Alive request-read idle timeouts (`keepalive_idle_timeout_ms = 15000`, `15s`) from upstream forwarding and slow thinking-model SSE streaming timeouts (`io_timeout_ms = 180000`, `180s`), reclaiming idle ADE/Electron Keep-Alive sockets promptly without truncating long reasoning streams.
- `UpstreamPool` reuses worker-private Keep-Alive sockets across both OpenSSL TLS 1.3 (with mandatory SNI & `X509_VERIFY_PARAM_set1_host`) and plaintext loopback HTTP (`127.0.0.1:4982`), probing idle sockets with `MSG_PEEK | MSG_DONTWAIT`.
- All OpenSSL TLS 1.3 sockets bind via `attach_nosigpipe_socket_bio` (a lock-free, zero-steady-state-heap custom `BIO_METHOD` backed by `::send(..., MSG_NOSIGNAL)` on Linux and `SO_NOSIGPIPE` on macOS/BSD) instead of `SSL_set_fd` (`BIO_s_socket`), ensuring `SSL_connect`, `SSL_write`, and `SSL_shutdown` fail closed (`StreamIoStatus::kPeerClosedOrError`) without raising `SIGPIPE` even in library/test hosts that do not set global `SIG_IGN`.
- `forward_parsed_http_transaction` rewrites `Host` to match SNI, forces `Accept-Encoding: identity`, strips Hop-by-Hop + `Connection`-nominated headers, streams each chunk inside `core::ChunkArena` (`32KB` inline) with immediate `reset_chunk()`, and destroys the upstream socket on any mid-stream client abort (`Ctrl+C`) to prevent Keep-Alive pool poisoning.
