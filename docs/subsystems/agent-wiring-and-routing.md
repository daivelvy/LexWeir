# Subsystem Contract: Multi-Agent Prefix Router & Security Fences

- **Owning Source Paths**: [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp), [`src/policy/agent_router.cpp`](../../src/policy/agent_router.cpp)
- **Verification Target**: [`tests/policy/agent_router_test.cpp`](../../tests/policy/agent_router_test.cpp) (`lexweir.policy.agent_router_and_fences`)
- **Physical Layer**: `L1B src/policy/` (pure policy evaluation, isolated from `L1A src/pipeline/`)

## 1. Runtime Responsibilities & Wire Path Mapping

`evaluate_agent_route` classifies downstream Coding Agent requests using explicit `/agent/<id>/...` path prefixes first and native endpoint + `User-Agent` sniffing as a fallback:

- **ZCode (`zcode` CLI & Desktop ADE)**: `/agent/zcode/v1/chat/completions` (`kOpenAiChat`) or `/agent/zcode/v1/messages` (`kAnthropicMessages`).
- **Claude Code**: `/agent/claude/v1/messages` (`kAnthropicMessages`). Accidental `/v1/v1/...` double-prefix requests return `400 duplicate_v1_prefix` immediately so misconfigured `ANTHROPIC_BASE_URL` values fail loudly.
- **Codex CLI**: `/agent/codex/v1/responses` (`kOpenAiResponses`) or `/chat/completions` (`kOpenAiChat`).
- **Gemini CLI**: `/agent/gemini/v1beta/models/{m}:streamGenerateContent?alt=sse` (`kGeminiGenerate`).
- **Query String Invariant**: Query strings (such as `?alt=sse` and `?beta=true`) are preserved byte-for-byte when joining `UpstreamEndpointPolicy::base_path_prefix` with the stripped subpath.

## 2. Security Fences (`fail_closed`)

1. **Cross-Channel Credential Isolation**: Whenever `auth_mode != kPassthrough`, `ingress_proto != egress_proto`, or `trust_tier == kWebSessionSidecar`, `should_strip_downstream_auth_header` strips `Authorization`, `x-api-key`, `x-goog-api-key`, `anthropic-beta`, and `anthropic-version` case-insensitively so commercial subscription tokens never leak to local sidecars or third-party relays.
2. **Web-Session Sidecar Confidential Fence**: Any request body containing `@confidential`, `.env.prod`, protected formula directories, or PEM/OpenSSH private key headers targeting `UpstreamTrustTier::kWebSessionSidecar` is rejected `fail_closed` with `403 confidential_blocked_on_web_sidecar`.
3. **Loopback DNS-Rebinding Guard**: When listening on loopback (`127.0.0.1`, `::1`, `localhost`), requests lacking a loopback `Host` header or carrying a non-loopback / `null` browser `Origin` header are rejected with `403 dns_rebinding_blocked`.
