# Subsystem Contract: Multi-Agent Prefix Router, Policy Hot-Reload & Security Fences

- **Owning Source Paths**: [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp), [`src/policy/agent_router.cpp`](../../src/policy/agent_router.cpp), [`src/policy/policy_loader.hpp`](../../src/policy/policy_loader.hpp), [`src/policy/policy_loader.cpp`](../../src/policy/policy_loader.cpp)
- **Verification Targets**: [`tests/policy/agent_router_test.cpp`](../../tests/policy/agent_router_test.cpp), [`tests/policy/policy_hot_reload_test.cpp`](../../tests/policy/policy_hot_reload_test.cpp)
- **Physical Layer**: `L1B src/policy/` (pure policy evaluation & RCU snapshot management, isolated from `L1A src/pipeline/`)

## 1. Runtime Responsibilities & Wire Path Mapping

`evaluate_agent_route` classifies downstream Coding Agent requests using explicit `/agent/<id>/...` path prefixes first and native endpoint + `User-Agent` sniffing as a fallback:

- **ZCode (`zcode` CLI & ZCode Desktop ADE)**: `/agent/zcode/v1/chat/completions` (`kOpenAiChat`) or `/agent/zcode/v1/messages` (`kAnthropicMessages`). For `ZCode Desktop`, point `~/.zcode/v2/config.json` (or `~/.zcode/cli/config.json`) to `127.0.0.1:3425/agent/zcode/v1`.
- **Claude Code**: `/agent/claude/v1/messages` (`kAnthropicMessages`). Accidental `/v1/v1/...` double-prefix requests return `400 duplicate_v1_prefix` immediately so misconfigured `ANTHROPIC_BASE_URL` values fail loudly.
- **Codex CLI**: `/agent/codex/v1/responses` (`kOpenAiResponses`) or `/chat/completions` (`kOpenAiChat`).
- **Gemini CLI**: `/agent/gemini/v1beta/models/{m}:streamGenerateContent?alt=sse` (`kGeminiGenerate`).
- **Query String Invariant**: Query strings (such as `?alt=sse` and `?beta=true`) are preserved byte-for-byte when joining `UpstreamEndpointPolicy::base_path_prefix` with the stripped subpath.

## 2. Atomic `SIGHUP` RCU Hot-Reload (`TestBrokenFileIsKept`) & Reasoning Route Mapping

`parse_gateway_policy_yaml` and `RcuGatewayPolicyManager::reload_from_yaml` parse `policy.yaml` (`listen`, `upstreams`, `routes`) off-thread and enforce strict enum and referential integrity checks:

- Every `routes[].default_upstream` must match an existing `upstreams[].id`.
- `RuntimeGatewayPolicy::resolve_route_for_agent(agent)` resolves the exact `AgentRouteBinding` (falling back to `agent: default` / `kOpenAiGeneric`) so both upstream selection and request-side model/reasoning rewrites apply consistently across `tool_mode: native` and `tool_mode: xml_shim`.
- Optional per-route reasoning & model mapping fields (`routes[]`):
  - `override_model`: Unconditionally overrides request `model` (applies to both cross-protocol and same-protocol `OpenAI Chat -> OpenAI Chat` routes).
  - `reasoning_override_model`: Overrides `model` **only** when the request carries an active `reasoning_effort` (non-empty and not `none`/`off`/`disabled`), taking precedence over `override_model` (e.g. `gemini-3.1-pro-thinking`).
  - `reasoning_model_suffix`: Appends a suffix to the effective `model` (if not already present) **only** when active `reasoning_effort` is present (e.g. `@think=high` or `-thinking`).
  - `reasoning_effort_max` (`low | medium | high | xhigh`): Clamps higher client efforts (such as ZCode's `xhigh`) down to the upstream's supported ceiling (e.g. `high`) without downgrading lower efforts (`medium`) or mutating non-thinking requests.
- On any syntax error, out-of-range port, invalid enum (`protocol`, `tool_mode`, `trust_tier`, `auth_mode`, `reasoning_effort_max`), or dangling upstream reference, `reload_from_yaml` reports the exact 1-indexed `error_line` and **preserves the previous immutable `RuntimeGatewayPolicy` snapshot**.
- In-flight SSE streams retain their `std::shared_ptr<const RuntimeGatewayPolicy>` until stream completion with zero data-plane mutexes.

### Example: Built-in `gemini-web` vs. External High-Thinking Web2API Upstream

```yaml
upstreams:
  # Built-in Mag1cFall/Gemini-Web2API v0.2.4 (processSession; Low/Medium/High thinking, XML or native tools)
  - id: local_gemini_web
    plugin: gemini-web
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: replace

  # External compatible Web2API supporting processSession High thinking (@think=high / reasoning_effort: high)
  - id: external_web2api_high
    host: 127.0.0.1
    port: 8888
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: replace

routes:
  - agent: zcode
    default_upstream: external_web2api_high
    override_model: gemini-3.1-pro
    reasoning_model_suffix: "@think=high"
    reasoning_effort_max: high
```

## 3. Security Fences (`fail_closed`)

1. **Cross-Channel Credential Isolation**: Whenever `auth_mode != kPassthrough`, `ingress_proto != egress_proto`, or `trust_tier == kWebSessionSidecar`, `should_strip_downstream_auth_header` strips `Authorization`, `x-api-key`, `x-goog-api-key`, `anthropic-beta`, and `anthropic-version` case-insensitively.
2. **Web-Session Sidecar Confidential Fence**: Any request body containing zero-tolerance secret markers (`.env.prod`, `src/combat/formulas/`, PEM/OpenSSH private key headers) anywhere, or a source-comment-scoped `@confidential` marker (preceded by `//`, `/*`, `#`, `--`, `<!--`, or line-start/`*` block-comment prefix, including JSON-escaped `\n`/`\t`, while avoiding false positives on Markdown prose or backtick citations) targeting `UpstreamTrustTier::kWebSessionSidecar` is rejected `fail_closed` with `400 confidential_blocked_on_web_sidecar` (avoiding downstream UI conflation of `403` with API-key auth failures). When `audit_only: true` (or CLI `--audit-only`) is active, matching requests are allowed with `RouteDecision::audit_logged_confidential = true` and increment `policy_audited_requests`.
3. **Loopback DNS-Rebinding Guard**: When listening on loopback (`127.0.0.1`, `::1`, `localhost`), requests lacking a loopback `Host` header or carrying a non-loopback / `null` browser `Origin` header are rejected with `403 dns_rebinding_blocked`.
