# Subsystem Contract: Multi-Agent Prefix Router, Policy Hot-Reload & Security Fences

- **Owning Source Paths**: [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp), [`src/policy/agent_router.cpp`](../../src/policy/agent_router.cpp), [`src/policy/policy_loader.hpp`](../../src/policy/policy_loader.hpp), [`src/policy/policy_loader.cpp`](../../src/policy/policy_loader.cpp), [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp)
- **Verification Targets**: [`tests/policy/agent_router_test.cpp`](../../tests/policy/agent_router_test.cpp), [`tests/policy/policy_hot_reload_test.cpp`](../../tests/policy/policy_hot_reload_test.cpp), [`tests/policy/control_plane_protocol_test.cpp`](../../tests/policy/control_plane_protocol_test.cpp)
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
- On any syntax error, out-of-range port/weight/cooldown, invalid enum (`protocol`, `tool_mode`, `trust_tier`, `auth_mode`, `reasoning_effort_max`, `allowed_tiers`, `confidential_min_tier`), or dangling upstream reference, `reload_from_yaml` reports the exact 1-indexed `error_line` and **preserves the previous immutable `RuntimeGatewayPolicy` snapshot** (`TestBrokenFileIsKept`).
- `RcuGatewayPolicyManager::rev()` exposes the monotonically increasing RCU snapshot revision number (`validate_yaml_draft` performs dry-run validation without mutating `rev()`, and `reload_from_yaml_cas` enforces optimistic `expected_rev` CAS).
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

## 3. Four-Tier Trust Model, Same-Tier Failover & Security Fences (`fail_closed`)

1. **Ordered 4-Tier `UpstreamTrustTier` Hierarchy**:
   - `local_private` (Tier 0, highest trust; backward-compatible alias `internal_trusted`) < `enterprise_zdr` (Tier 1) < `personal_paid` (Tier 2; backward-compatible alias `public_cloud`) < `web_session_sidecar` (Tier 3, lowest trust).
   - Each upstream supports optional pooling fields `weight` (`1..10000`, default `1`) and `cooldown_sec` (`0..86400`, default `60`).
2. **Global `no_cross_tier_failover` & Route `allowed_tiers` / `confidential_min_tier`**:
   - Top-level `no_cross_tier_failover` defaults to `true`: when a primary upstream enters 429 cooldown, `RuntimeGatewayPolicy::select_upstream_with_failover` selects healthy same-tier peers by `weight` with zero heap allocations and zero locks, and refuses to downgrade across trust tiers (`503 cross_tier_failover_blocked` for normal traffic; `400 confidential_blocked_cross_tier` / `400 confidential_blocked_on_web_sidecar` for confidential traffic).
   - Route-level `allowed_tiers` (inline `[tier1, tier2]` or YAML block list) restricts eligible trust tiers (`403 tier_not_allowed` on violation).
   - Route-level `confidential_min_tier` (default `enterprise_zdr`, Tier 1) hard-locks requests containing zero-tolerance secret markers (`.env.prod`, `src/combat/formulas/`, PEM/OpenSSH private key headers) or source-comment-scoped `@confidential` tags (preceded by `//`, `/*`, `#`, `--`, `<!--`, or line-start/`*` block-comment prefix, avoiding false positives on Markdown prose or backtick citations) to tiers at or above `confidential_min_tier`—even when `no_cross_tier_failover: false`, confidential payloads can never downgrade to Tier 2 (`personal_paid`) or Tier 3 (`web_session_sidecar`).
   - Violations fail closed with HTTP `400` (`confidential_blocked_on_web_sidecar` on Tier 3, `confidential_blocked_cross_tier` on non-sidecar tiers below `confidential_min_tier`, avoiding downstream UI conflation of `403` with API-key auth failures). When `audit_only: true` (or CLI `--audit-only`) is active, matching requests are allowed with `RouteDecision::audit_logged_confidential = true` and increment `policy_audited_requests`.
3. **Cross-Channel & Tier 3 Credential Isolation**:
   - Tier 3 (`web_session_sidecar`) forbids `auth_mode: passthrough`: `parse_gateway_policy_yaml` and `evaluate_agent_route` automatically coerce `passthrough` (or omitted `auth_mode`) to `auth_mode: replace` (while keeping explicit `auth_mode: none` backward-compatible for unauthenticated external sidecars).
   - Whenever `effective_auth_mode != kPassthrough`, `ingress_proto != egress_proto`, or `trust_tier == kWebSessionSidecar`, `should_strip_downstream_auth_header` strips `Authorization`, `x-api-key`, `x-goog-api-key`, `anthropic-beta`, and `anthropic-version` case-insensitively.
4. **Loopback DNS-Rebinding Guard**: When listening on loopback (`127.0.0.1`, `::1`, `localhost`), requests lacking a loopback `Host` header or carrying a non-loopback / `null` browser `Origin` header are rejected with `403 dns_rebinding_blocked`.

## 4. ControlPlane IPC Contract (`control_plane_protocol.hpp`)

[`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp) locks the pure C++20 data structures and error codes (`kControlPlaneProtocolVersion = 1`, zero I/O, zero mutexes, zero RocksDB/Qt dependencies) shared by `lexweird` and GUI ControlPlane clients:

- Operations (`ControlPlaneOp`): `kStatusQuery`, `kValidateDraft`, `kPublishPolicy`, `kSetKillSwitch`, `kProbeUpstream`, `kListFieldPermissions`.
- DTOs: `ControlStatus{Request,Response}` (gateway liveness, Kill Switch state, RCU `active_rev`, upstream pool cooldown status), `PolicyDraftValidate{Request,Response}`, `PolicyPublish{Request,Response}` (with optimistic `expected_rev` CAS), `KillSwitchToggle{Request,Response}`, and `Probe{Request,Response}`.
- Enterprise 3-level field governance (`FieldPermissionLevel` + `FieldPermissionDescriptor`): `editable | constrained | locked` (`is_field_mutation_permitted`).
