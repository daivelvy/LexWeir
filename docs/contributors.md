# Contributors & Parallel Multi-Agent Workflow Guide

LexWeir follows a **pure Magpie multi-contributor / parallel-agent engineering cadence** combined with **John Lakos physical C++20 levelization**. Read this guide before claiming a task card, opening a parallel worktree, or reviewing a Pull Request.

## 1. Parallel Worktree Isolation (Never Share One Working Tree)

When multiple developers—or multiple Coding Agents (`ZCode`, `Claude Code`, `Codex`, `Gemini CLI`) on one workstation—work concurrently:

1. **One GitHub Issue = One Git Worktree + One Feature Branch**:
   - Never run two concurrent coding sessions inside the same checkout directory (prevents one session from staging or overwriting another session's files).
   - Pick an Issue labeled `ready`, swap label to `in-progress`, and spawn an isolated worktree from `main`:

     ```bash
     gh issue edit <num> --remove-label ready --add-label in-progress
     git worktree add ../lexweir-issue-<num> -b feat/issue-<num>-short-name main
     ```

2. **Header-First Interface Locking (`L0`–`L4` Decoupling)**:
   - Cross-layer parallel work locks the shared C++20 header contract on `main` **first** (for example, [`src/pipeline/pipeline_hook.hpp`](../src/pipeline/pipeline_hook.hpp) decouples `L3 src/net/` from `L1A src/pipeline/`).
   - Once the interface header is merged, `L3` and `L1A` contributors build and unit-test against mocks in complete isolation with zero merge conflicts.

## 2. GitHub Issues vs. Runtime Truth (`docs/subsystems/`)

To keep the repository strictly free of stale design proposals that poison Coding Agent grep context:

1. **All task cards & proposals live in GitHub Issues** (never under `docs/rfcs/` in Git). Use `bash scripts/seed_github_issues.sh` to seed or inspect the board.
2. **`docs/subsystems/*.md` is the ONLY source of current runtime truth on `main`**: Agents debugging or modifying existing code rely exclusively on `docs/subsystems/` and linked `src/` files.
3. **Same-PR Runtime Promotion**: Every PR implementing an Issue **must** link `Closes #<num>` and create/update its target `docs/subsystems/*.md` contract in the **same PR**.
4. [`tests/guards/doc_contract_guard.py`](../tests/guards/doc_contract_guard.py) enforces this automatically in CI: reintroducing `docs/rfcs/` inside the repository fails the build **RED**.

## 3. Maintainer Stop-Lines (What Halts Autonomous Merge)

Contributors and automated Review Agents must **stop and wait for explicit Maintainer approval** whenever a PR:

- Adds, upgrades, or removes any third-party dependency in [`vcpkg.json`](../vcpkg.json);
- Modifies [`CMakeLists.txt`](../CMakeLists.txt) compiler/sanitizer flags, `.github/workflows/`, or weakens any budget/rule in [`tests/guards/`](../tests/guards/);
- Introduces any new outbound network endpoint, background telemetry, or weakens `web_session_sidecar` / `@confidential` `fail_closed` security fences;
- Reverses an established product/architecture boundary documented in [`docs/code-standards.md`](code-standards.md) (such as zero-invasion `wrap` defaults or opt-in AST folding).

## 4. Six Required Evidences in Every PR

Every PR must fill out [`.github/pull_request_template.md`](../.github/pull_request_template.md) with verifiable evidence:

1. **Semantic Change Description**: Affected subsystem (`L0`–`L4`), linked Issue (`Closes #<num>`), trigger, and observable before/after behavior (including failure & compatibility paths).
2. **Break-It-On-Purpose (Red-Green Ablation) Proof**: Exact temporary mutation applied to the guarded C++ logic and the real behavioral `FAIL` output captured before restoring `PASS` (a compile error or skipped test does not count).
3. **Full Guard & Test Output**: Exact commands run (`bash tests/guards/ablation_verify.sh` and `ctest`) and what they printed.
4. **Explicit Unverified List**: Any platform, compiler, or upstream protocol path **not** tested in this PR must be listed explicitly as *Not Run*—never silently omitted.
5. **Synchronized Subsystem Doc**: Updated `docs/subsystems/*.md` contract reflecting the newly merged runtime behavior.
6. **SHA-Locked Merge**: Reviewers merge onto latest `main`, re-run gates, and merge locking the reviewed commit (`gh pr merge --match-head-commit <sha>`).
