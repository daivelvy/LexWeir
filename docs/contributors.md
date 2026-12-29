# Contributors & Parallel Multi-Agent Workflow Guide

LexWeir follows a **pure Magpie multi-contributor / parallel-agent engineering cadence** combined with **John Lakos physical C++20 levelization**. Read this guide before claiming a task card, opening a parallel worktree, or reviewing a Pull Request.

## 0. Non-Negotiable Workflow Discipline (No Ad-Hoc / Free-Form Coding)

Every contributor and Coding Agent MUST strictly follow this end-to-end workflow—bypassing steps or improvising outside the contract is forbidden:

1. **No Issue, No Coding (Mandatory Chinese Issues & PR Reviews)**: Do not start implementing from an ad-hoc prompt without a tracked GitHub Issue authored in **Chinese (中文)** from [`.github/ISSUE_TEMPLATE/agent-task.md`](../.github/ISSUE_TEMPLATE/agent-task.md) via [`scripts/agent/create_issue.sh`](../scripts/agent/create_issue.sh) (backed by [`.github/workflows/issue-language-guard.yml`](../.github/workflows/issue-language-guard.yml)), and write all PR review comments and audit summaries in **Chinese (中文)** (enforced mechanically by [`scripts/agent/post_review.sh`](../scripts/agent/post_review.sh)).
2. **Standardized Claim & Worktree**: Always claim an Issue and create its isolated worktree via `bash scripts/agent/claim_issue.sh [--issue <num>]` (`../lexweir-issue-<num>`, branch `feat/issue-<num>-<slug>`). Never edit directly on `main` or invent ad-hoc worktree paths/branch names.
3. **Strict Scope Discipline**: Implement only what the claimed Issue specifies; never refactor unrelated files, expand scope, or weaken guard rules.
4. **Hard Stop on Maintainer Stop-Lines**: If a task hits any Maintainer Stop-Line in Section 3 without explicit Maintainer authorization, stop immediately, comment the blocker on the Issue, add `needs-human-review`, and wait.
5. **Full PR & Review Closure**: Do not leave finished work as uncommitted local diffs. Commit, run the full verification loop, push, and open a PR with all 6 required evidences (`Closes #<num>` + synchronized `docs/subsystems/*.md`). Never push directly to `main` or self-merge; merge only after CI + `/lexweir-pr-reviewer` audit via SHA-locked `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>` (or `gh pr merge --match-head-commit <sha>`).

## 1. Parallel Worktree Isolation (Never Share One Working Tree)

When multiple developers—or multiple Coding Agents (`ZCode`, `Claude Code`, `Codex`, `Gemini CLI`) on one workstation—work concurrently:

1. **One GitHub Issue = One Git Worktree + One Feature Branch**:
   - Never run two concurrent coding sessions inside the same checkout directory (prevents one session from staging or overwriting another session's files).
   - Use `scripts/agent/claim_issue.sh` to atomically pick the lowest-numbered unblocked `ready` Issue (stripping fenced code blocks before scanning `Depends on #N` / `Blocked by #N` / `前置依赖 #N` blockers), pre-flight validate state & branch/worktree availability before touching labels, swap `ready` -> `in-progress` (with automatic rollback on `git worktree add` failure), and spawn an isolated worktree from `origin/main` (pass `--issue <num> --force` to explicitly re-claim an already `in-progress` issue):

     ```bash
     bash scripts/agent/claim_issue.sh [--issue <num>] [--force] [--dry-run]
     # Equivalent manual steps:
     # gh issue edit <num> --remove-label ready --add-label in-progress
     # git worktree add ../lexweir-issue-<num> -b feat/issue-<num>-short-name origin/main
     ```
   - For continuous multi-issue draining with **zero cross-task context pollution**, use [`scripts/agent/run_worker_queue.sh`](../scripts/agent/run_worker_queue.sh) (or the thin interactive [`lexweir-queue-runner`](../.agents/skills/lexweir-queue-runner/SKILL.md) skill, which peeks one task at a time via `--peek` and spawns a brand-new fresh subagent per task). It drains open non-draft `changes-requested` PRs before unblocked `ready` Issues (reusing `claim_issue.sh`'s blocker rules), enforces atomic `--lock-dir` re-entry protection (`exit 5`), guards against stuck untouched `ready` Issues, and halts automatically after 3 consecutive failures (`exit 4`, `HALT_REASON=circuit_breaker`):

     ```bash
     bash scripts/agent/run_worker_queue.sh --peek [--exclude-rework <csv>] [--exclude-issue <csv>] [--no-rework]
     bash scripts/agent/run_worker_queue.sh --worker-cmd '<fresh-worker-cmd>' [--max-issues 0] [--max-consecutive-failures 3]
     ```

2. **Header-First Interface Locking (`L0`–`L4` Decoupling)**:
   - Cross-layer parallel work locks the shared C++20 header contract on `main` **first** (for example, [`src/pipeline/pipeline_hook.hpp`](../src/pipeline/pipeline_hook.hpp) decouples `L3 src/net/` from `L1A src/pipeline/`).
   - Once the interface header is merged, `L3` and `L1A` contributors build and unit-test against mocks in complete isolation with zero merge conflicts.

## 2. GitHub Issues vs. Runtime Truth (`docs/subsystems/`)

To keep the repository strictly free of stale design proposals that poison Coding Agent grep context:

1. **All task cards & proposals live in GitHub Issues in Chinese (中文)** (never under `docs/rfcs/` in Git). Create Issues via `bash scripts/agent/create_issue.sh` (which fails closed with `exit 3` on non-Chinese titles/bodies, mirrored in CI by `.github/workflows/issue-language-guard.yml`) or use `bash scripts/seed_github_issues.sh` to seed/inspect the board.
2. **`docs/subsystems/*.md` is the ONLY source of current runtime truth on `main`**: Agents debugging or modifying existing code rely exclusively on `docs/subsystems/` and linked `src/` files.
3. **Same-PR Runtime Promotion**: Every PR implementing an Issue **must** link `Closes #<num>` and create/update its target `docs/subsystems/*.md` contract in the **same PR**.
4. [`tests/guards/doc_contract_guard.py`](../tests/guards/doc_contract_guard.py) enforces this automatically in CI: reintroducing `docs/rfcs/` inside the repository fails the build **RED**.
5. **UI / Interface Incremental Workflow (Magpie Style)**:
   - UI proposals, wireframes, screenshots, and interaction state specs live directly in **GitHub Issues** (no `docs/rfcs/` and no separate spec repo).
   - Merged UI routes, state transitions, and JSON API contracts are maintained as a normal subsystem under `docs/subsystems/` (for example, `docs/subsystems/gui-shell.md`) recording **only** current merged runtime truth.
   - Split non-trivial UI work into small incremental Issues (read-only API contract -> minimal UI MVP -> interactive write actions). Every local UI endpoint must bind strictly to `127.0.0.1` (statically enforced by `LOOPBACK_ONLY_BIND` in `tests/guards/arch_guard_test.cpp`), enforce `Host` DNS-rebinding checks, and never expose plaintext cookies or session secrets. For UI PRs, perform headless browser screenshot verification across **normal, empty, and error states** whenever a headless browser tool is available (recording verification evidence in the PR); if unavailable in the current environment, disclose the gap explicitly in the PR's `Explicit Unverified List`. Close code, automated tests, subsystem doc updates, and visual checks in the **same PR**.

## 3. Maintainer Stop-Lines (What Halts Autonomous Merge)

Machine-enforced Stop-Line path and patch rules live in [`scripts/agent/stop_lines.json`](../scripts/agent/stop_lines.json) (loaded from trusted `base`/`main` by `.github/workflows/pr-stop-lines.yml` and `scripts/agent/review_prep.sh`). Contributors and automated Review Agents must **stop and wait for explicit Maintainer approval** whenever a PR:

- Adds, upgrades, or removes any third-party dependency in [`vcpkg.json`](../vcpkg.json);
- Modifies root [`CMakeLists.txt`](../CMakeLists.txt) (or alters compiler/linker/sanitizer flags, compile definitions, or external dependency resolution such as `find_package`/`find_library`/`pkg_check_modules`/`FetchContent` inside `tests/<layer>/CMakeLists.txt`; normal unit-test target additions in `tests/<layer>/CMakeLists.txt` are allowed), `.github/workflows/`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, or weakens any budget/rule in [`tests/guards/`](../tests/guards/);
- Introduces any new outbound network endpoint, background telemetry, or weakens `web_session_sidecar` / `@confidential` `fail_closed` security fences;
- Reverses an established product/architecture boundary documented in [`docs/code-standards.md`](code-standards.md) (such as zero-invasion `wrap` defaults or opt-in AST folding).

## 4. Six Required Evidences in Every PR

Every PR must fill out [`.github/pull_request_template.md`](../.github/pull_request_template.md) with verifiable evidence:

1. **Semantic Change Description**: Affected subsystem (`L0`–`L4`), linked Issue (`Closes #<num>`), trigger, and observable before/after behavior (including failure & compatibility paths).
2. **Break-It-On-Purpose (Red-Green Ablation) Proof**: Exact temporary mutation applied to the guarded C++ logic and the real behavioral `FAIL` output captured before restoring `PASS` (a compile error or skipped test does not count).
3. **Full Guard & Test Output**: Exact commands run (`bash tests/guards/ablation_verify.sh` and `ctest`) and what they printed.
4. **Explicit Unverified List**: Any platform, compiler, or upstream protocol path **not** tested in this PR must be listed explicitly as *Not Run*—never silently omitted.
5. **Synchronized Subsystem Doc**: Updated `docs/subsystems/*.md` contract reflecting the newly merged runtime behavior.
6. **4-State Review Triage & SHA-Locked Closure**: Automated nightly audits triage PRs in **Chinese (中文)** into 4 states via `scripts/agent/post_review.sh` (`p0` -> `needs-human-review` + `blocked:p0`; `p1-defect` -> `changes-requested`; `p1-manual-qa` -> `ready-for-manual-qa`; `p2` -> `auto-reviewed:low-risk`), failing closed (`exit 3`) on non-Chinese review prose, missing 4-choice `LESSONS.md` assessment conclusions, or any `stop-line-hit` PR. After audit (and manual QA when applicable), Maintainers close via `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>` (SHA-locked `gh pr merge --match-head-commit <sha>`, linked-issue `in-progress` cleanup, sibling worktree removal, and clean `main` fast-forward).
