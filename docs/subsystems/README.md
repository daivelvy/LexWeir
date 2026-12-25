# Subsystem Design References & Semantic PR Guide

Pages under `docs/subsystems/` document **current, merged runtime responsibilities, state machines, wire contracts, and failure behaviors** on `main`.

- **Current Runtime Truth vs. GitHub Issues**: `docs/subsystems/` is the **only** authoritative record of what currently runs on `main`. Planned work and task cards live exclusively in **GitHub Issues** (never in `docs/rfcs/`, enforced automatically by [`tests/guards/doc_contract_guard.py`](../../tests/guards/doc_contract_guard.py)).
- **Security gaps are open bugs**: If a subsystem page states a concrete security omission, treat it as an open bug and file/link a GitHub Issue in the same commit.

## 1. Subsystem Ownership & Current Status Matrix

Start with the subsystem relevant to your task and follow its source links to verify the implementation before changing code:

| Subsystem | Owning Source & Guard Paths | Current Merged Status (`main`) | Target Runtime Spec (Created When Card Merges) |
| :--- | :--- | :--- | :--- |
| **Core Memory & Wipe (`L0`)** | [`src/core/arena.hpp`](../../src/core/arena.hpp), [`src/core/secure_zero.hpp`](../../src/core/secure_zero.hpp), [`tests/guards/arena_budget_guard_test.cpp`](../../tests/guards/arena_budget_guard_test.cpp) | **Active**: 16KB `SessionArena` + `SecureTrackingResource` spillover scrub, 32KB `ChunkArena` zero-heap SSE frame reset, `-O2`-safe `secure_zero` | `docs/subsystems/core-memory.md` |
| **Architecture, Budget & Doc Guards** | [`tests/guards/arch_guard_test.cpp`](../../tests/guards/arch_guard_test.cpp), [`tests/guards/doc_contract_guard.py`](../../tests/guards/doc_contract_guard.py), [`tests/guards/ablation_verify.sh`](../../tests/guards/ablation_verify.sh) | **Active**: Lexical C++20 DAG & banned-lib guard, zero-heap trap, pure-Issues doc contract guard, 8-way red-green ablation runner, GitHub Actions CI | `docs/subsystems/verification-gates.md` |
| **Pure Data-Plane Pipeline (`L1A`)** | [`src/pipeline/pipeline_types.hpp`](../../src/pipeline/pipeline_types.hpp), [`src/pipeline/pipeline_hook.hpp`](../../src/pipeline/pipeline_hook.hpp) | **Header-First Interface Locked**: `IngressProto`/`EgressProto`/`ToolMode`, `__LEXW_SEC_` prefix, pure I/O-free `PipelineHook` & `PassThroughHook` ready for parallel `L1A` + `L3` worktrees | `docs/subsystems/protocol-bridge.md`, `docs/subsystems/web-llm-tool-shim.md`, `docs/subsystems/secret-vault-sse.md` |
| **Lock-Free RCU Policy (`L1B`)** | [`src/policy/policy_snapshot.hpp`](../../src/policy/policy_snapshot.hpp) | **Baseline store active** (`PolicySnapshot` & atomic `RcuPolicyStore`) | `docs/subsystems/agent-wiring-and-routing.md`, `docs/subsystems/compliance-routing-and-audit.md` |
| **Tamper-Evident Audit (`L2`)** | [`src/audit/audit_record.hpp`](../../src/audit/audit_record.hpp) | **Baseline record active** (`AuditDecisionRecord` fixed-size metadata struct) | `docs/subsystems/compliance-routing-and-audit.md` |
| **Shared-Nothing Net & CLI (`L3–L4`)** | [`src/net/upstream_tier.hpp`](../../src/net/upstream_tier.hpp), [`src/cli/main.cpp`](../../src/cli/main.cpp) | **Baseline CLI skeleton active** (`--version` & usage help) | `docs/subsystems/streaming-proxy-core.md`, `docs/subsystems/agent-wiring-and-routing.md` |

## 2. How to Describe Semantic Changes in a PR

Follow [`.github/pull_request_template.md`](../../.github/pull_request_template.md) and [`docs/contributors.md`](../contributors.md) on every PR:

1. **Affected Subsystem & Runtime Path**: Name the subsystem (`L0`–`L4`) and whether the path runs per-startup, per-reload (`SIGHUP`), per-request, or per-SSE-chunk.
2. **Observable Before / After Behavior**: State the exact trigger and how external behavior changes (or explicitly state when a refactor preserves existing wire & failure semantics).
3. **Failure, Security & Protocol Compatibility**: Document `fail_closed` behavior, memory wipe impact, and compatibility with downstream Agents (`ZCode`, `Claude Code`, `Codex`, `Gemini CLI`).
4. **Break-It-On-Purpose & Unverified Disclosure**: Paste the real behavioral `FAIL` from breaking the guarded code, paste test outputs, and explicitly list checks that were **not** run.
