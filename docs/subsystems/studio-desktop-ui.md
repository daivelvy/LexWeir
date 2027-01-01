# Subsystem Contract: LexWeir Studio Cross-Platform Desktop UI (`apps/studio/`)

- **Owning Source Paths**:
  - [`apps/studio/CMakeLists.txt`](../../apps/studio/CMakeLists.txt)
  - [`apps/studio/src/main.cpp`](../../apps/studio/src/main.cpp)
  - [`apps/studio/src/studio_types.hpp`](../../apps/studio/src/studio_types.hpp), [`apps/studio/src/studio_types.cpp`](../../apps/studio/src/studio_types.cpp)
  - [`apps/studio/src/control_plane_client.hpp`](../../apps/studio/src/control_plane_client.hpp)
  - [`apps/studio/src/mock_control_plane_client.hpp`](../../apps/studio/src/mock_control_plane_client.hpp), [`apps/studio/src/mock_control_plane_client.cpp`](../../apps/studio/src/mock_control_plane_client.cpp)
  - [`apps/studio/src/uds_control_plane_client.hpp`](../../apps/studio/src/uds_control_plane_client.hpp), [`apps/studio/src/uds_control_plane_client.cpp`](../../apps/studio/src/uds_control_plane_client.cpp)
  - [`apps/studio/src/sandbox_pack_engine.hpp`](../../apps/studio/src/sandbox_pack_engine.hpp), [`apps/studio/src/sandbox_pack_engine.cpp`](../../apps/studio/src/sandbox_pack_engine.cpp)
  - [`apps/studio/src/studio_controller.hpp`](../../apps/studio/src/studio_controller.hpp), [`apps/studio/src/studio_controller.cpp`](../../apps/studio/src/studio_controller.cpp)
  - [`apps/studio/qml/Main.qml`](../../apps/studio/qml/Main.qml), [`apps/studio/qml/Theme.qml`](../../apps/studio/qml/Theme.qml), [`apps/studio/qml/TopBar.qml`](../../apps/studio/qml/TopBar.qml), [`apps/studio/qml/Sidebar.qml`](../../apps/studio/qml/Sidebar.qml), [`apps/studio/qml/PoolsPage.qml`](../../apps/studio/qml/PoolsPage.qml), [`apps/studio/qml/UpstreamDrawer.qml`](../../apps/studio/qml/UpstreamDrawer.qml), [`apps/studio/qml/AgentsPage.qml`](../../apps/studio/qml/AgentsPage.qml), [`apps/studio/qml/AgentDrawer.qml`](../../apps/studio/qml/AgentDrawer.qml), [`apps/studio/qml/XRayInspectorView.qml`](../../apps/studio/qml/XRayInspectorView.qml), [`apps/studio/qml/SandboxPage.qml`](../../apps/studio/qml/SandboxPage.qml), [`apps/studio/qml/StudioModal.qml`](../../apps/studio/qml/StudioModal.qml)
- **Shared IPC & Policy Contracts (`L1B`)**: [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp), [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp), [`src/policy/policy_loader.hpp`](../../src/policy/policy_loader.hpp)
- **Verification Target**: [`apps/studio/tests/studio_viewmodel_test.cpp`](../../apps/studio/tests/studio_viewmodel_test.cpp) (`lexweir.studio.viewmodel`)
- **Architectural Boundary**: Standalone Qt 6 Quick / QML desktop subproject under `apps/studio/` (outside `L0`–`L4` core gateway targets; zero changes to root `CMakeLists.txt`, `vcpkg.json`, or `tests/guards/`).

## 1. Build Isolation & LGPLv3 License Boundary

- `apps/studio/CMakeLists.txt` builds independently of the root headless gateway (`cmake -S apps/studio -B build-studio`).
- Dynamically links **only** LGPLv3 Qt 6 modules: `Qt6::Core`, `Qt6::Gui`, `Qt6::Quick`, `Qt6::QuickControls2`, `Qt6::Network` (plus `Qt6::Test` for unit tests).
- Strictly forbids static Qt linking, commercial/GPL-only Qt modules (`Qt6Charts`, `Qt6Quick3D`, `Qt6DataVisualization`, `Qt6WebEngine`), and direct database linking (zero RocksDB or MongoDB dependencies).
- Reads `src/policy/control_plane_protocol.hpp` as a header-only C++20 DTO contract (`kControlPlaneProtocolVersion`, `FieldPermissionLevel`, `is_field_mutation_permitted`) and compiles pure C++20 zero-dependency `src/policy/agent_router.cpp` + `src/policy/policy_loader.cpp` into `lexweir_studio_core` so sandbox simulation, header-stripping checks, and `.lexweir-pack` validation stay 100% consistent with the gateway `L1B` router and YAML loader.

## 2. ControlPlaneClient Transport Abstraction & Dual Modes

All Studio state queries, draft validations, atomic `SIGHUP` publishes, Kill Switch toggles, probes, write-only credential updates, and reversible Agent hosting actions flow exclusively through `ControlPlaneClient`:

- **`Personal · Local` (`LocalUdsControlPlaneClient` / `MockControlPlaneClient`)**:
  - Connects via `QLocalSocket` to local `lexweird` Unix Domain Socket (default `~/.lexweir/ctl.sock`, authenticated with `0600` `ctl.token`; falls back to `MockControlPlaneClient` when `--mock` is passed or the local socket does not exist).
  - Hydrates complete non-secret policy configuration (`listen_workers`, full `upstreams[]` fields, and active `routes[]`) from `status_query` for lossless single-field edit -> full-YAML publish round-trips; fails closed if a partial projection omits `host` or `routes[]`.
  - Queries Op 7 `query_traffic_list` (`RedactedTrafficItem`, header names only, zero plaintext) to drive the production X-Ray v1 inspection drawer.
  - Scrubs outbound request buffers immediately after socket write.
  - All policy fields are `editable` (except Tier 3 `web_session_sidecar` `auth_mode`, which remains coerced/locked to `replace`).
- **`Enterprise · Managed` (`MockControlPlaneClient` in MVP 1.0)**:
  - Enforces 3-level field governance (`editable | constrained | locked`) in both QML UI controls and fail-closed `StudioController` C++ setters:
    - `locked`: global `no_cross_tier_failover`, enterprise-owned upstreams (`corp_vllm_internal`, `anthropic_zdr_prod`, `openai_zdr_backup`), `routes[].confidential_min_tier`, `routes[].reasoning_effort_max`, and enterprise-restricted agents (`gemini`).
    - `constrained`: personal upstreams cannot escalate into Tier 0 (`local_private`) or Tier 1 (`enterprise_zdr`); `claude` route restricts `default_upstream` and `allowed_tiers` to confidential-capable Tiers 0–1.
    - `editable`: approved model override fields (e.g. `zcode` `override_model`).

## 3. Global Status Bar, Draft Lifecycle & Degraded Behavior

- **Top Status Bar (`TopBar.qml`)**:
  - Gateway live status indicator (`Running · <host>:<port> · rev #<N>`, `Killed (Fail-Closed · 503)`, or `Disconnected · rev #<N>`).
  - `Personal · Local` / `Enterprise · Managed` mode switcher.
  - Unsaved draft pill (`未发布草稿 (N)` with `放弃` and `校验并应用 (SIGHUP)`).
  - Emergency `Kill Switch` toggle (displays full-width fail-closed `503 gateway_killed` banner when active).
- **Fail-Closed Validation & Disconnect Preservation**:
  - Deleting or disabling an upstream referenced by any `routes[].default_upstream`, or leaving an upstream `host` blank, is intercepted locally before publish (`TestBrokenFileIsKept`), keeping the active `rev` untouched and opening `StudioModal` (`validation_error`) with a direct jump action to the offending Agent route or upstream.
  - `serializePolicyDraftYaml()` quotes user-editable string scalars (`listen.host`, `id`, `plugin`, `host`, `base_path_prefix`, `agent`, `default_upstream`, `override_model`, `reasoning_override_model`, `reasoning_model_suffix`) via `yamlQuote(...)` so `#` characters are never truncated by `policy_loader` inline-comment stripping.
  - Write-only credential updates (`saveUpstreamCredential`) persist immediately to `cf_config` and sync `committedUpstreams_` without marking the `policy.yaml` draft dirty (`dirtyCount` unchanged), so clicking `放弃` never reverts persisted `credMask`/health state.
  - When `lexweird` disconnects or returns a server-side validation error, Studio displays `Disconnected` / inline diagnostics and **preserves the unsaved local draft (`dirtyCount` and edited fields) without data loss**.

## 4. MVP 1.0 Pages & Interaction Contracts

1. **Page 1 — Pools & Trust Tiers (`PoolsPage.qml` + `UpstreamDrawer.qml`)**:
   - Top global guardrail switch (`禁止高敏流量跨级 Failover`, locked in Enterprise mode).
   - Four vertical swimlanes ordered by trust rank: Tier 0 (`local_private`), Tier 1 (`enterprise_zdr`), Tier 2 (`personal_paid`), Tier 3 (`web_session_sidecar`).
   - Upstream cards show protocol, `tool_mode`, `plugin`, enterprise lock, and `429 冷却中` chips, latency, single/bulk zero-token probe (`测速` / `全部轻探活`), enable toggle, and inline error bar with clipboard Cookie import.
   - Right edit drawer maps all `upstreams[]` fields (`id`, `trust_tier`, `plugin`, `host`, `port`, `tls`, `base_path_prefix`, `protocol`, `tool_mode`, `auth_mode`, write-only credential update returning masked preview only, `weight`, `cooldown_sec`).
   - Downgrading a confidential-capable Tier 0–1 upstream to Tier 2–3 while referenced by any Agent route opens a `403 fail-closed` confirmation modal before applying (and coerces `auth_mode` to `replace` when entering Tier 3).
2. **Page 2 — Agents & Routing (`AgentsPage.qml` + `AgentDrawer.qml`)**:
   - Five Agent cards (`ZCode`, `Claude Code`, `Codex CLI`, `Gemini CLI`, `Default`) with one-click endpoint copy, 4-state attach badge (`未接入` / `Wrap 零侵入` / `已托管 · 可无痕还原` / `⚠️ 配置已漂移`, plus `上游不可用 (fail-closed)` and `🔒 企业已禁用`), default upstream + Tier pill, and model/thinking summary.
   - **Tab 1 (`路由与思考映射`)**: `default_upstream`, `allowed_tiers`, `confidential_min_tier`, `override_model`, `reasoning_override_model`, `reasoning_model_suffix`, `reasoning_effort_max`, and real-time `Live Route Preview` enforcing `reasoning_override_model > override_model > client model`, idempotent suffix append, and strictly downward `reasoning_effort_max` clamping.
   - **Tab 2 (`接入方式`)**:
     - **Wrap zero-invasion mode**: exact command copy, default system terminal launch (disabled in QML and fail-closed in `StudioController::launchWrapInDefaultTerminal` for `default` template containing `<your-agent-cmd>` and enterprise-blocked clients), and environment variable preview (`claude` omits `/v1` to prevent `400 duplicate_v1_prefix`; `codex` includes `/v1`).
     - **Opt-In reversible hosting**: unified Diff confirmation modal before write, backup SHA-256 display, one-click lossless restore, and 3-way Drift resolution (`查看 Diff`, `覆盖为托管配置`, `还原托管前备份`).
3. **Page 3 — Policy Drill Sandbox, 60s Red/Blue Self-Test, Team Pack & Production X-Ray v1 (`SandboxPage.qml` + `XRayInspectorView.qml`)**:
   - **Production X-Ray Inspector v1 (`XRayInspectorView.qml`, Drawer Tab 2)**:
     - Permanently enforces the **Zero-Plaintext-Into-GUI** security red-line at both DTO (`RedactedTrafficItem`) and ViewModel (`buildProductionXRayViewModel`) layers: never holds or emits raw prompts, source code, real API keys, cookies, or PEM blocks; sanitizes `strippedHeaders` to header names only.
     - Displays a permanent red-line banner and split-pane comparison: left pane shows downstream header names stripped by `should_strip_downstream_auth_header` plus redacted token/byte skeleton; right pane shows replaced egress auth state (`<TIER_VAULT_CRED_REPLACED>` / `auth_mode: none`) or a crimson diagonal-stripe **`0 Bytes Sent to Upstream`** physical interception shield whenever `!allowed` (`fail_closed` 400/403/503).
     - Accessible from the production inspection drawer and reusable directly as Tab 2 by traffic waterfall views.
   - **Policy Drill Sandbox (`SandboxPage.qml` sub-tab `xray`)**:
     - Restricted strictly to manually chosen/typed synthetic payloads (3 built-in safe presets: synthetic Anthropic key + `.env.prod`, synthetic RSA key + `@confidential`, and high-entropy synthetic webhook/AWS tokens).
     - Evaluates real `L1B` `evaluate_agent_route`, `detect_confidential_rule_kind`, and `should_strip_downstream_auth_header` across selectable target Trust-Tiers (`T0`–`T3`) plus linear-time synthetic token scanning & Shannon entropy preview (`__LEXW_SEC_XXXX_`).
     - Never persists to `cf_traffic_redacted`; physically scrubs (`scrubQString`) all in-memory synthetic inputs and preview outputs immediately upon leaving the `sandbox` page, switching away from the `xray` sub-tab, or controller destruction.
   - **60-Second Red/Blue Adversarial Self-Test (`SandboxPage.qml` sub-tab `drill` + Sidebar shortcut)**:
     - All probes carry `LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE`, `X-LexWeir-Synthetic: true`, and `User-Agent: lexweir-self-test/1.1` (tagged `synthetic_self_test: true` to isolate from production metrics). Loopback-only `QTcpSocket` probe fails closed on any non-loopback host.
     - **Stage 1**: Sends synthetic `// @confidential` + `.env.prod` probe to low-trust route and verifies `HTTP 400 fail_closed` (when `audit_only=true`, strictly reports amber `warn` and refuses to emit a green pass receipt; when `Kill Switch` is active or control plane is `Disconnected`, pauses/blocks without false-green).
     - **Stage 2**: Verifies 5/5 cross-protocol sensitive header stripping (`should_strip_downstream_auth_header`) and sends `Origin: https://evil.example` against `/healthz` expecting `HTTP 403 dns_rebinding_blocked`.
     - **Stage 3**: Executes zero-token `probe_upstream` liveness check and verifies `reasoning_effort: xhigh` route mapping & downward clamping.
     - Generates a copyable local security verification receipt **only** when all 3 stages pass green with `audit_only=false`.
   - **Team Configuration Pack (`.lexweir-pack`, `SandboxPage.qml` sub-tab `pack` + Agents quick entry)**:
     - **Exporter (`exportTeamPack`)**: Enforces `Zero-Secret-In-Pack` (`credentials_included == 0`, strips all `api_key` / `cookie` / `upstream_bearer_token` / credential masks), normalizes loopback listen host, computes canonical 64-hex SHA-256 checksum, and embeds recommended hostable Agent IDs.
     - **3-Step Safe Importer (`validateAndPreviewTeamPack`)**: Supports `DropArea` drag-and-drop, local path loading, and built-in clean/poisoned sample verification. Step 1 hard-rejects (`fail_closed`, zero draft/disk mutation) any non-zero `credentials_included`, any recursive non-empty secret key or raw secret signature in JSON/YAML, any SHA-256 mismatch, or any non-loopback `listen.host`. Step 2 runs real `parse_gateway_policy_yaml` + `ControlPlaneClient::validateDraft` and computes semantic policy diffs. Step 3 previews reversible Agent hosting diffs (reusing `requestAgentHostingPreview` modal) and imports into local draft (refused in `Enterprise · Managed` mode to preserve enterprise locks) before guiding the user into the 60-second Red/Blue self-test.
4. **Remaining MVP 1.1 Placeholders**: Sidebar retains reserved entries for Live Traffic Waterfall and Audit Replay.
