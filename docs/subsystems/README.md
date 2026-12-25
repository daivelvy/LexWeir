# Subsystem Design References & Semantic PR Guide

Pages under `docs/subsystems/` document **current, merged runtime responsibilities, state machines, wire contracts, and failure behaviors** on `main`.

- **Current behavior vs. Blueprint**: Future designs and unimplemented milestones live in [`docs/ARCHITECTURE_RFC.md`](../ARCHITECTURE_RFC.md) or in Issues/PRs—**never** document unimplemented behavior in `docs/subsystems/` as if it already runs.
- **Security gaps are open bugs**: If a subsystem page states a concrete security omission (e.g., *"Host header is not yet validated on local loopback"*), treat it as an open bug and file/link an Issue in the same commit.

## 1. Subsystem Ownership & Current Status Matrix

Start with the subsystem relevant to your task and follow its source links to verify the implementation before changing code:

| Subsystem | Owning Source & Guard Paths | Current Merged Status (`main`) | Target Reference Spec (Created as Phase 1–3 Land) |
| :--- | :--- | :--- | :--- |
| **Core Memory & Wipe (`L0`)** | [`src/core/arena.hpp`](../../src/core/arena.hpp), [`src/core/secure_zero.hpp`](../../src/core/secure_zero.hpp), [`tests/guards/arena_budget_guard_test.cpp`](../../tests/guards/arena_budget_guard_test.cpp) | **Active (Phase 0)**: 16KB `SessionArena` + `SecureTrackingResource` spillover scrub, 32KB `ChunkArena` zero-heap SSE frame reset, `-O2`-safe `secure_zero` | `docs/subsystems/core-memory.md` |
| **Architecture & Budget Guards** | [`tests/guards/arch_guard_test.cpp`](../../tests/guards/arch_guard_test.cpp), [`tests/guards/cpp_source_scanner.hpp`](../../tests/guards/cpp_source_scanner.hpp), [`tests/guards/ablation_verify.sh`](../../tests/guards/ablation_verify.sh) | **Active (Phase 0)**: Lexical comment/literal stripper, L0–L4 DAG check, `<regex>`/Boost/hot-path `mutex`/eager-`RE2` bans, 6-way red-green ablation runner | `docs/verification-gates.md` |
| **Pure Data-Plane Pipeline (`L1A`)** | [`src/pipeline/pipeline_types.hpp`](../../src/pipeline/pipeline_types.hpp) | **Skeleton landed** (Phase 1 implements `log_compactor`, `secret_vault`, `sse_restorer`, `json_inspector`, opt-in `ast_folder`) | `docs/subsystems/secret-vault-sse.md`, `docs/subsystems/context-slimming.md` |
| **Lock-Free RCU Policy (`L1B`)** | [`src/policy/policy_snapshot.hpp`](../../src/policy/policy_snapshot.hpp) | **Skeleton landed** (`RcuPolicyStore` atomic `shared_ptr` holder; Phase 3 adds `ryml` loader & `RE2::Set` path matcher) | `docs/subsystems/policy-routing.md` |
| **Tamper-Evident Audit (`L2`)** | [`src/audit/audit_record.hpp`](../../src/audit/audit_record.hpp) | **Skeleton landed** (`AuditDecisionRecord` fixed-size struct; Phase 3 adds SPSC queue & HMAC-SHA256 JSONL chain) | `docs/subsystems/cli-and-audit.md` |
| **Shared-Nothing Net & CLI (`L3–L4`)** | [`src/net/upstream_tier.hpp`](../../src/net/upstream_tier.hpp), [`src/cli/main.cpp`](../../src/cli/main.cpp) | **Skeleton landed** (CLI usage/`--version` & tier labels; Phase 2–3 adds Asio listener, `wrap` env injector, `nghttp2` pools) | `docs/subsystems/policy-routing.md`, `docs/subsystems/cli-and-audit.md` |

## 2. How to Describe Semantic Changes in a Commit / PR

Every PR or milestone commit touching `src/` or `tests/` must provide a concise **Semantic Change Description** covering:

1. **Affected Subsystem & Runtime Path**: Name the subsystem (`L0`–`L4`) and whether the path runs per-startup, per-reload (`SIGHUP`), per-request, or per-SSE-chunk.
2. **Observable Before / After Behavior**: State the exact trigger and how external behavior changes (or explicitly state when a refactor preserves existing wire & failure semantics).
3. **Failure, Security & Protocol Compatibility**: Document `fail_closed` behavior, memory wipe impact, and compatibility with Anthropic (`text_delta` / `input_json_delta`) and OpenAI SSE streams.
4. **Verification & Break-It-On-Purpose Evidence**: Cite the exact unit/fuzz/guard tests run and describe the temporary mutation used to confirm the new test turns **RED** when the fix is broken.

## 3. How to Review a Change

1. Identify the affected subsystem and trace callers, arena lifetimes, and state transitions **beyond** the diff lines.
2. Merge onto `main`, run `bash tests/guards/ablation_verify.sh` and `ctest`, and perform at least one intentional break on the changed logic to verify test sensitivity.
3. Verify that any modified contract is reflected in its owning `docs/subsystems/*.md` page and that every relative markdown link in `AGENTS.md` and `docs/` resolves on disk.
