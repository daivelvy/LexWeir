# Subsystem Contract: LexWeir Studio Cross-Platform Desktop UI (`apps/studio/`)

- **Owning Source Paths**:
  - [`apps/studio/CMakeLists.txt`](../../apps/studio/CMakeLists.txt)
  - [`apps/studio/src/main.cpp`](../../apps/studio/src/main.cpp)
  - [`apps/studio/src/studio_types.hpp`](../../apps/studio/src/studio_types.hpp), [`apps/studio/src/studio_types.cpp`](../../apps/studio/src/studio_types.cpp)
  - [`apps/studio/src/control_plane_client.hpp`](../../apps/studio/src/control_plane_client.hpp)
  - [`apps/studio/src/mock_control_plane_client.hpp`](../../apps/studio/src/mock_control_plane_client.hpp), [`apps/studio/src/mock_control_plane_client.cpp`](../../apps/studio/src/mock_control_plane_client.cpp)
  - [`apps/studio/src/uds_control_plane_client.hpp`](../../apps/studio/src/uds_control_plane_client.hpp), [`apps/studio/src/uds_control_plane_client.cpp`](../../apps/studio/src/uds_control_plane_client.cpp)
  - [`apps/studio/src/traffic_viewmodel.hpp`](../../apps/studio/src/traffic_viewmodel.hpp), [`apps/studio/src/traffic_viewmodel.cpp`](../../apps/studio/src/traffic_viewmodel.cpp)
  - [`apps/studio/src/studio_controller.hpp`](../../apps/studio/src/studio_controller.hpp), [`apps/studio/src/studio_controller.cpp`](../../apps/studio/src/studio_controller.cpp)
  - [`apps/studio/src/studio_tray_controller.hpp`](../../apps/studio/src/studio_tray_controller.hpp), [`apps/studio/src/studio_tray_controller.cpp`](../../apps/studio/src/studio_tray_controller.cpp)
  - [`apps/studio/qml/Main.qml`](../../apps/studio/qml/Main.qml), [`apps/studio/qml/Theme.qml`](../../apps/studio/qml/Theme.qml), [`apps/studio/qml/TopBar.qml`](../../apps/studio/qml/TopBar.qml), [`apps/studio/qml/Sidebar.qml`](../../apps/studio/qml/Sidebar.qml), [`apps/studio/qml/TrafficPage.qml`](../../apps/studio/qml/TrafficPage.qml), [`apps/studio/qml/TrafficDrawer.qml`](../../apps/studio/qml/TrafficDrawer.qml), [`apps/studio/qml/TrayPulsePopover.qml`](../../apps/studio/qml/TrayPulsePopover.qml), [`apps/studio/qml/PoolsPage.qml`](../../apps/studio/qml/PoolsPage.qml), [`apps/studio/qml/UpstreamDrawer.qml`](../../apps/studio/qml/UpstreamDrawer.qml), [`apps/studio/qml/AgentsPage.qml`](../../apps/studio/qml/AgentsPage.qml), [`apps/studio/qml/AgentDrawer.qml`](../../apps/studio/qml/AgentDrawer.qml), [`apps/studio/qml/StudioModal.qml`](../../apps/studio/qml/StudioModal.qml)
- **Shared IPC Contract (`L1B`)**: [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp)
- **Verification Target**: [`apps/studio/tests/studio_viewmodel_test.cpp`](../../apps/studio/tests/studio_viewmodel_test.cpp) (`lexweir.studio.viewmodel`)
- **Architectural Boundary**: Standalone Qt 6 Quick / QML desktop subproject under `apps/studio/` (outside `L0`–`L4` core gateway targets; zero changes to root `CMakeLists.txt`, `vcpkg.json`, or `tests/guards/`).

## 1. Build Isolation & LGPLv3 License Boundary

- `apps/studio/CMakeLists.txt` builds independently of the root headless gateway (`cmake -S apps/studio -B build-studio`).
- Dynamically links **only** LGPLv3 Qt 6 modules: `Qt6::Core`, `Qt6::Gui`, `Qt6::Quick`, `Qt6::QuickControls2`, `Qt6::Network`, and `Qt6::Widgets` (used solely for native `QApplication`, `QSystemTrayIcon`, and `QMenu` system-tray pulse integration, plus `Qt6::Test` for unit tests).
- Strictly forbids static Qt linking, commercial/GPL-only Qt modules (`Qt6Charts`, `Qt6Quick3D`, `Qt6DataVisualization`, `Qt6WebEngine`), and direct database linking (zero RocksDB or MongoDB dependencies).
- Reads `src/policy/control_plane_protocol.hpp` as a header-only C++20 DTO contract (`kControlPlaneProtocolVersion`, `kAllMvp11CapabilitiesMask`, `FieldPermissionLevel`, `is_field_mutation_permitted`).

## 2. ControlPlaneClient Transport Abstraction & Dual Modes

All Studio state queries, redacted traffic queries (`kQueryTrafficList`), draft validations, atomic `SIGHUP` publishes, Kill Switch toggles, `Audit-Only` toggles, probes, write-only credential updates, and reversible Agent hosting actions flow exclusively through `ControlPlaneClient`:

- **`Personal · Local` (`LocalUdsControlPlaneClient` / `MockControlPlaneClient`)**:
  - Connects via `QLocalSocket` to local `lexweird` Unix Domain Socket (default `~/.lexweir/ctl.sock`, authenticated with `0600` `ctl.token`; falls back to `MockControlPlaneClient` when `--mock` is passed or the local socket does not exist).
  - Hydrates complete non-secret policy configuration (`listen_workers`, full `upstreams[]` fields, active `routes[]`, `gateway_overhead_p99_us`, `dropped_trace_count`, and `supported_capabilities_mask`) from `status_query` for lossless single-field edit -> full-YAML publish round-trips; fails closed if a partial projection omits `host` or `routes[]`.
  - Consumes strictly redacted `TrafficTraceSummary` metadata via Op 7 (`query_traffic_list`), validating `stripped_headers` as header names only (rejecting any `:` key-value payloads) and never accessing RocksDB or displaying raw source code / plaintext credentials.
  - Scrubs outbound request buffers immediately after socket write.
  - All policy fields are `editable` (except Tier 3 `web_session_sidecar` `auth_mode`, which remains coerced/locked to `replace`).
- **`Enterprise · Managed` (`MockControlPlaneClient` in MVP 1.1)**:
  - Displays team member badges (`@member`) alongside aggregated redacted traffic metadata while enforcing zero cross-machine plaintext transmission.
  - Enforces 3-level field governance (`editable | constrained | locked`) in QML controls, `StudioController` C++ setters, decision-metro remediation actions, and native system-tray `QAction` menus:
    - `locked`: global `no_cross_tier_failover`, global `audit_only` (`Audit-Only 15m` disabled and fail-closed in drawer & tray), enterprise-owned upstreams (`corp_vllm_internal`, `anthropic_zdr_prod`, `openai_zdr_backup`), `routes[].confidential_min_tier`, `routes[].reasoning_effort_max`, and enterprise-restricted agents (`gemini`).
    - `constrained`: personal upstreams cannot escalate into Tier 0 (`local_private`) or Tier 1 (`enterprise_zdr`); `claude` route restricts `default_upstream` and `allowed_tiers` to confidential-capable Tiers 0–1.
    - `editable`: approved model override fields (e.g. `zcode` `override_model`).

## 3. Global Status Bar, Draft Lifecycle, Audit-Only & Degraded Behavior

- **Top Status Bar (`TopBar.qml`)**:
  - Gateway live status indicator (`Running · <host>:<port> · rev #<N>`, `Audit-Only · <host>:<port> · rev #<N>`, `Killed (Fail-Closed · 503)`, or `Disconnected · rev #<N>`).
  - Engineering micro-badge (`⚡ p99 <ms> · 0-heap`).
  - `Personal · Local` / `Enterprise · Managed` mode switcher.
  - Unsaved draft pill (`草稿 (N)` with `放弃` and `校验并应用`).
  - System-tray pulse popover button (`托盘微件`) mirroring `StudioTrayController` live state.
  - Emergency `Kill Switch` toggle (never blocked by traffic loading; displays full-width fail-closed `503 gateway_killed` banner when active).
- **Audit-Only 15m Trial Window (`StudioController::setAuditOnlyMode`)**:
  - Publishes `audit_only` atomically against the committed baseline so unsaved local `upstreams[]`/`routes[]` draft edits are neither prematurely published nor lost.
  - Starts a 15-minute countdown timer (`auditOnlyRemainingText`) with a top warning banner and automatic restoration to Fail-Closed when expired; strictly rejected (`fail_closed`) under `Enterprise · Managed` or disconnected states.
- **Fail-Closed Validation & Disconnect Preservation**:
  - Deleting or disabling an upstream referenced by any `routes[].default_upstream`, or leaving an upstream `host` blank, is intercepted locally before publish (`TestBrokenFileIsKept`), keeping the active `rev` untouched and opening `StudioModal` (`validation_error`) with a direct jump action to the offending Agent route or upstream.
  - `serializePolicyDraftYaml()` quotes user-editable string scalars via `yamlQuote(...)` so `#` characters are never truncated by `policy_loader` inline-comment stripping.
  - Write-only credential updates (`saveUpstreamCredential`) persist immediately to `cf_config` and sync `committedUpstreams_` without marking the `policy.yaml` draft dirty (`dirtyCount` unchanged).
  - When `lexweird` disconnects or returns a server-side validation error, Studio switches the traffic stream to `Disconnected · 显示离线快照`, **retains all already-fetched traffic rows for offline inspection, automatically disables all one-click remediation write buttons, and preserves unsaved local policy drafts (`dirtyCount` and edited fields) without data loss**.

## 4. Active Pages, Decision Metro Map & System-Tray Pulse Contracts

1. **Page 1 — Real-Time Security Traffic Waterfall & Decision Metro Map (`TrafficPage.qml` + `TrafficDrawer.qml` + `TrafficViewModel`)**:
   - **Stream Controls & Backpressure Guard**:
     - `Live 实时滚动 / 暂停` toggle (auto-polls `kQueryTrafficList` only while active on the traffic page), quick filter pills (`全部` / `仅拦截` / `429 接管` / `含脱敏 / 围栏` / `慢请求 >2s`), Agent dropdown filter, `按请求平铺 / 按会话折叠` collapsible session grouping, `隐藏自检流量` (`synthetic_self_test`) toggle, and `p99 · 0-heap · FIFO N/2000` micro-badge.
     - Enforces a strict **2,000-entry in-memory ring buffer cap** (`TrafficViewModel::kMaxRingBufferSize = 2000`, evicting oldest `seq` entries) and **100ms frame coalescing throttle** (`kThrottleIntervalMs = 100`) backed by a virtualized `QAbstractListModel` (`TrafficListModel`) for steady RSS and smooth 60fps scrolling.
     - Covers all four UI states: normal live waterfall, non-blocking loading bar, empty guide (`启动 60 秒红蓝自检` / `复制 lexweir wrap 命令`), and disconnected offline snapshot.
   - **Request Waterfall Rows**:
     - Displays status color strip (`block`/`failover`/`audit`/`ok`), millisecond timestamp, Agent & Trust-Tier (`T0`–`T3`) badges, Enterprise `@member` badge, `failoverFrom ✕429 → upstream` failover chain, miniature latency Gantt bar (gateway µs + upstream TTFT + streaming duration, or red blocked bar), cross-protocol / effort-clamping / Secret Vault / confidential fence / synthetic self-test badges, and gateway microsecond overhead.
   - **Right Inspection Drawer (`TrafficDrawer.qml`, 465px, zero clipping at `1120×720`)**:
     - **Tab 1 (`🚇 决策地铁图 (Why This Route?)`)**: Deterministic 6-station vertical pipeline (`buildDecisionMetroMap`):
       1. 入口识别 (`L1B Router`)
       2. 边界安检与机密扫描 (`L1A / L1B`) — exact `err` stop on `403 dns_rebinding_blocked` and `503 gateway_killed` (Stations 3–6 `skip`)
       3. 四级信任围栏与同级 Failover — exact `err` stop on `400 confidential_blocked_cross_tier` / `confidential_blocked_on_web_sidecar` (Stations 4–6 `skip`, `0 Bytes 外发`); `warn` on `429 Same-Tier Failover` and `Audit-Only`
       4. 模型与思考钳位 (`warn` when model mapped or `reasoning_effort` clamped)
       5. 跨协议桥接与凭证剥离 (header names only)
       6. 上游往返与 `SessionArena secure_zero`
     - **Bottom One-Click Remediation Bar (`buildRemediationActions`)**: Context-aware actions (`Audit-Only 15m` with Enterprise `locked` guard, `调整路由至 Tier 1`, `跳转主池调权`, `probe_upstream`, `恢复网关流量`), all automatically disabled when `lexweird` is disconnected.
     - **Tab 2 (`🔬 X-Ray 透视`)**: Reserved placeholder displaying the zero-plaintext security boundary and stripped header names (full X-Ray & sandbox views delivered by parallel MVP 1.1 Issues).
2. **System-Tray Pulse Widget (`StudioTrayController` + `TrayPulsePopover.qml`)**:
   - Attaches a native `QSystemTrayIcon` + `QMenu` (under `QApplication` when a desktop tray is available; safe no-op in headless/offscreen CI) paired with an in-app `TopBar` popover sharing identical live state.
   - Dynamically renders a Trust-Tier colored pulse icon (`T0` green / `T1` blue / `T2` amber / `T3` purple; red on `Kill Switch`, amber on `Audit-Only` / `Disconnected`), recent block summary (click raises Studio and jumps to the blocked trace), 1-second `Kill Switch`, and Enterprise-locked `Audit-Only` toggle (`QAction::isEnabled() == false` in Enterprise or disconnected modes).
3. **Page 2 — Pools & Trust Tiers (`PoolsPage.qml` + `UpstreamDrawer.qml`)**:
   - Top global guardrail switch (`禁止高敏流量跨级 Failover`, locked in Enterprise mode), four Trust-Tier swimlanes, single/bulk zero-token probe (`测速` / `全部轻探活`), write-only credential updates, and Tier 0–1 -> Tier 2–3 `403 fail-closed` downgrade confirmation modal.
4. **Page 3 — Agents & Routing (`AgentsPage.qml` + `AgentDrawer.qml`)**:
   - Five Agent cards (`ZCode`, `Claude Code`, `Codex CLI`, `Gemini CLI`, `Default`), live route & effort-clamping preview, zero-invasion `lexweir wrap` command/env preview & terminal launch, and Opt-In reversible hosting with unified Diff confirmation and 3-way Drift resolution.
5. **Remaining MVP 1.1 Placeholders**: Sidebar retains placeholder entries for Quota & Token Bloat, Audit & Compliance Replay, and Policy Sandbox / Red-Blue Drill (delivered by parallel MVP 1.1 Issues).
