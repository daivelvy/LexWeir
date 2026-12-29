# Subsystem Design References & Semantic PR Guide

Pages under `docs/subsystems/` document **current, merged runtime responsibilities, state machines, wire contracts, and failure behaviors** on `main`.

- **Current Runtime Truth vs. GitHub Issues**: `docs/subsystems/` is the **only** authoritative record of what currently runs on `main`. Planned work and task cards live exclusively in **GitHub Issues** (never in `docs/rfcs/`, enforced automatically by [`tests/guards/doc_contract_guard.py`](../../tests/guards/doc_contract_guard.py)).
- **Security gaps are open bugs**: If a subsystem page states a concrete security omission, treat it as an open bug and file/link a GitHub Issue in the same commit.

## 1. Subsystem Ownership & Current Status Matrix

Start with the subsystem relevant to your task and follow its source links to verify the implementation before changing code:

| Subsystem | Owning Source & Guard Paths | Current Merged Status (`main`) | Target Runtime Spec |
| :--- | :--- | :--- | :--- |
| **Core Memory & Wipe (`L0`)** | [`src/core/arena.hpp`](../../src/core/arena.hpp), [`src/core/secure_zero.hpp`](../../src/core/secure_zero.hpp), [`tests/guards/arena_budget_guard_test.cpp`](../../tests/guards/arena_budget_guard_test.cpp) | **Active**: 16KB `SessionArena` + `SecureTrackingResource` spillover scrub, 32KB `ChunkArena` zero-heap SSE frame reset, `-O2`-safe `secure_zero` | `docs/subsystems/core-memory.md` |
| **Architecture, Budget & Doc Guards** | [`tests/guards/arch_guard_test.cpp`](../../tests/guards/arch_guard_test.cpp), [`tests/guards/doc_contract_guard.py`](../../tests/guards/doc_contract_guard.py), [`tests/guards/ablation_verify.sh`](../../tests/guards/ablation_verify.sh), [`scripts/agent/review_prep.sh`](../../scripts/agent/review_prep.sh) | **Active**: Lexical C++20 DAG, loopback-only bind & banned-lib guard, zero-heap trap, pure-Issues doc contract guard, 9-way red-green ablation runner, worktree/nightly PR review automation, GitHub Actions CI | [`verification-gates.md`](verification-gates.md) |
| **Pure Data-Plane Pipeline (`L1A`)** | [`src/pipeline/protocol_bridge.hpp`](../../src/pipeline/protocol_bridge.hpp), [`src/pipeline/tool_prompt_shim.hpp`](../../src/pipeline/tool_prompt_shim.hpp) | **Active**: `Anthropic <-> OpenAI` 0-heap streaming FSM, nonce-guarded `PromptToolShim` (SSE + non-streaming JSON + multi-part content arrays) | [`protocol-bridge.md`](protocol-bridge.md), [`web-llm-tool-shim.md`](web-llm-tool-shim.md) |
| **Lock-Free RCU Policy & Router (`L1B`)** | [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp), [`src/policy/policy_loader.hpp`](../../src/policy/policy_loader.hpp), [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp) | **Active**: `/agent/{zcode,claude,codex,gemini}` routing, 4-tier ordered Trust-Tier (`local_private` < `enterprise_zdr` < `personal_paid` < `web_session_sidecar`), `no_cross_tier_failover` & `confidential_min_tier` fences, `SIGHUP` RCU hot-reload (`rev()` + CAS) & ControlPlane IPC contract | [`agent-wiring-and-routing.md`](agent-wiring-and-routing.md) |
| **Tamper-Evident Audit (`L2`)** | [`src/audit/audit_record.hpp`](../../src/audit/audit_record.hpp) | **Baseline record active** (`AuditDecisionRecord` fixed-size metadata struct) | `docs/subsystems/compliance-routing-and-audit.md` |
| **Shared-Nothing Net, CLI, Control Plane & Plugins (`L3–L4`)** | [`src/net/gateway_server.hpp`](../../src/net/gateway_server.hpp), [`src/cli/wrap_command.hpp`](../../src/cli/wrap_command.hpp), [`src/cli/plugin_manager.hpp`](../../src/cli/plugin_manager.hpp), [`src/cli/control_plane_store.hpp`](../../src/cli/control_plane_store.hpp), [`src/cli/control_plane_ipc.hpp`](../../src/cli/control_plane_ipc.hpp), [`src/cli/agent_hosting.hpp`](../../src/cli/agent_hosting.hpp) | **Active**: 0-heap HTTP/TLS 1.3 streaming proxy, `GatewayServer`, zero-invasion `lexweir wrap`, SHA-256 verified `lexweir plugin` supervisor (`gemini-web`), optional `-DLEXWEIR_ENABLE_CONTROL_PLANE=ON` `lexweird` (RocksDB 4-CF, UDS IPC, AES-256-GCM credentials, Opt-In reversible Agent hosting) | [`streaming-proxy-core.md`](streaming-proxy-core.md), [`cli-wrap.md`](cli-wrap.md), [`gemini-web-plugin.md`](gemini-web-plugin.md), [`control-plane-storage.md`](control-plane-storage.md) |

## 2. How to Describe Semantic Changes in a PR

Follow [`.github/pull_request_template.md`](../../.github/pull_request_template.md) and [`docs/contributors.md`](../contributors.md) on every PR:

1. **Affected Subsystem & Runtime Path**: Name the subsystem (`L0`–`L4`) and whether the path runs per-startup, per-reload (`SIGHUP`), per-request, or per-SSE-chunk.
2. **Observable Before / After Behavior**: State the exact trigger and how external behavior changes (or explicitly state when a refactor preserves existing wire & failure semantics).
3. **Failure, Security & Protocol Compatibility**: Document `fail_closed` behavior, memory wipe impact, and compatibility with downstream Agents (`ZCode`, `Claude Code`, `Codex`, `Gemini CLI`).
4. **Break-It-On-Purpose & Unverified Disclosure**: Paste the real behavioral `FAIL` from breaking the guarded code, paste test outputs, and explicitly list checks that were **not** run.
