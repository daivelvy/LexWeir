# Contributors & Parallel Multi-Agent Workflow Guide

LexWeir follows a **pure Magpie multi-contributor / parallel-agent engineering cadence** combined with **John Lakos physical C++20 levelization**. Read this guide before claiming a task card, opening a parallel worktree, or reviewing a Pull Request.

## 0. Non-Negotiable Workflow Discipline (No Ad-Hoc / Free-Form Coding)

Every contributor and Coding Agent MUST strictly follow this end-to-end workflow—bypassing steps or improvising outside the contract is forbidden:

1. **No Issue, No Coding (Dual-Track Issue Funnel & Mandatory Chinese Task Cards / PR Reviews)**: Do not start implementing from an ad-hoc prompt without a tracked **Chinese (中文)** Agent task card authored from [`.github/ISSUE_TEMPLATE/agent-task.md`](../.github/ISSUE_TEMPLATE/agent-task.md) via [`scripts/agent/create_issue.sh`](../scripts/agent/create_issue.sh) (backed on `ready` / `agent-task` Issues by [`.github/workflows/issue-language-guard.yml`](../.github/workflows/issue-language-guard.yml)), and write all PR review comments and audit summaries in **Chinese (中文)** (enforced mechanically by [`scripts/agent/post_review.sh`](../scripts/agent/post_review.sh)). External users and testers report bugs or feature ideas without architectural boilerplate via [`.github/ISSUE_TEMPLATE/bug-report.md`](../.github/ISSUE_TEMPLATE/bug-report.md) and [`.github/ISSUE_TEMPLATE/feature-request.md`](../.github/ISSUE_TEMPLATE/feature-request.md) (`triage` track; templates never auto-attach `ready` so untrusted external submissions cannot self-inject into the Agent queue). Maintainers triage/upgrade accepted items and explicitly apply `ready` to arm execution.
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

1. **Dual-Track Triage Funnel & Chinese Task Cards**: External bug reports ([`.github/ISSUE_TEMPLATE/bug-report.md`](../.github/ISSUE_TEMPLATE/bug-report.md)) and feature ideas ([`.github/ISSUE_TEMPLATE/feature-request.md`](../.github/ISSUE_TEMPLATE/feature-request.md)) enter via `triage` without architectural boilerplate or auto-`ready` labels. Executable Agent task cards ([`.github/ISSUE_TEMPLATE/agent-task.md`](../.github/ISSUE_TEMPLATE/agent-task.md)) live in GitHub Issues in **Chinese (中文)** (never under `docs/rfcs/` in Git), separate true hard blockers (`前置依赖` / `Depends on` / `Blocked by`) from parallel Mock/header references so `claim_issue.sh` never false-blocks parallel work, state explicit data/round-trip invariants and `Maintainer Stop-Line 施工预授权`, and enter the pickup queue only after a Maintainer applies `ready` (or creates via `bash scripts/agent/create_issue.sh --label ready`, mirrored on `ready` / `agent-task` cards by `.github/workflows/issue-language-guard.yml`).
2. **`docs/subsystems/*.md` is the ONLY source of current runtime truth on `main`**: Agents debugging or modifying existing code rely exclusively on `docs/subsystems/` and linked `src/` files.
3. **Same-PR Runtime Promotion**: Every PR implementing an Issue **must** link `Closes #<num>` and create/update its target `docs/subsystems/*.md` contract in the **same PR**.
4. [`tests/guards/doc_contract_guard.py`](../tests/guards/doc_contract_guard.py) enforces this automatically in CI: reintroducing `docs/rfcs/` inside the repository fails the build **RED**.
5. **UI / Interface Incremental Workflow & Independent GitHub Pages Prototype Repo**:
   - Interactive HTML prototypes are published to an **independent GitHub Pages repository** (`<owner>/lexweir-prototypes`, keeping `LexWeir` free of `docs/rfcs/` and avoiding ephemeral `/tmp/...` local paths). Each UI task card in **GitHub Issues** links **both** the live human preview URL (`https://<owner>.github.io/lexweir-prototypes/issue-<num>-<slug>.html`) and a Commit-SHA-locked Raw HTML source URL (`https://raw.githubusercontent.com/<owner>/lexweir-prototypes/<commit-sha>/issue-<num>-<slug>.html` or inline `<details>` source) alongside inline four-state (`normal`, `loading`, `empty`, `error`/disconnected) & data-invariant specs.
   - Merged UI routes, ViewModel invariants, state transitions, and IPC/JSON API contracts are maintained as normal subsystems under `docs/subsystems/` (for example, [`docs/subsystems/studio-desktop-ui.md`](subsystems/studio-desktop-ui.md) or `docs/subsystems/gui-shell.md`) recording **only** current merged runtime truth.
   - Split non-trivial UI work into small incremental Issues (read-only API contract -> minimal UI MVP -> interactive write actions). Every local UI endpoint must bind strictly to `127.0.0.1` (statically enforced by `LOOPBACK_ONLY_BIND` in `tests/guards/arch_guard_test.cpp`), enforce `Host` DNS-rebinding checks, and never expose plaintext cookies or session secrets. For UI PRs, perform headless browser screenshot verification across **normal, empty, and error states** whenever a headless browser tool is available (recording verification evidence in the PR); if unavailable in the current environment, disclose the gap explicitly in the PR's `Explicit Unverified List`. Close code, automated tests, subsystem doc updates, and visual checks in the **same PR**.

## 3. Maintainer Stop-Lines (What Halts Autonomous Merge)

Machine-enforced Stop-Line path and patch rules live in [`scripts/agent/stop_lines.json`](../scripts/agent/stop_lines.json) (loaded from trusted `base`/`main` by `.github/workflows/pr-stop-lines.yml` and `scripts/agent/review_prep.sh`). Contributors and automated Review Agents must **stop and wait for explicit Maintainer approval** whenever a PR:

- Adds, upgrades, or removes any third-party dependency in [`vcpkg.json`](../vcpkg.json);
- Modifies root [`CMakeLists.txt`](../CMakeLists.txt) or any non-exempt `CMakeLists.txt` (both `tests/<layer>/CMakeLists.txt` and `apps/studio/CMakeLists.txt` are governed by `patch_rules`: normal source/QML/unit-test target additions are permitted, while any compiler/linker/Sanitizer/optimization/warning-suppression flags, compile definitions, or external dependency resolution such as `find_package`/`find_library`/`find_path`/`pkg_check_modules`/`FetchContent_Declare`/`ExternalProject_Add` fail closed; `apps/studio/CMakeLists.txt` additionally blocks commercial/GPL Qt modules and direct DB libraries: `Charts`, `DataVisualization`, `Quick3D`, `WebEngine`, `WebView`, `Sql`, `rocksdb`/`RocksDB`, `mongocxx`, `bsoncxx`), `.github/workflows/`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, or weakens any budget/rule in [`tests/guards/`](../tests/guards/);
- Introduces any new outbound network endpoint, background telemetry, or weakens `web_session_sidecar` / `@confidential` `fail_closed` security fences;
- Reverses an established product/architecture boundary documented in [`docs/code-standards.md`](code-standards.md) (such as zero-invasion `wrap` defaults or opt-in AST folding).

## 4. Six Required Evidences in Every PR

Every PR must fill out [`.github/pull_request_template.md`](../.github/pull_request_template.md) with verifiable evidence:

1. **Semantic Change Description**: Affected subsystem (`L0`–`L4`), linked Issue (`Closes #<num>`), trigger, and observable before/after behavior (including failure & compatibility paths).
2. **Break-It-On-Purpose (Red-Green Ablation) Proof**: Exact temporary mutation applied to the guarded C++ logic and the real behavioral `FAIL` output captured before restoring `PASS` (a compile error or skipped test does not count).
3. **Full Guard & Test Output**: Exact commands run (`bash tests/guards/ablation_verify.sh` and `ctest`) and what they printed.
4. **Explicit Unverified Paths (`4a` / `4b`) & Daily Integrated Smoke Recipe (`## 6`)**: Split Section 4 explicitly into **`4a` (Blocking Human Interactive / Visual QA Required Before Merge)**—enter `无` for pure backend / deterministically verified PRs so they can pass `p2`—and **`4b` (Non-Blocking Platform / Long-Duration Boundary Disclosures)**—honestly list untested platforms/soak tests such as Windows MSVC without blocking `p2`. Every PR also completes **`## 6. Daily Integrated Smoke Recipe`** with a machine-readable `SMOKE_SURFACE: headless-only` or `SMOKE_SURFACE: interactive` tag and minimal runnable smoke steps.
5. **Synchronized Subsystem Doc**: Updated `docs/subsystems/*.md` contract reflecting the newly merged runtime behavior.
6. **4-State Review Triage, Auto-Recovery & SHA-Locked Closure**: Automated nightly audits run `scripts/agent/review_prep.sh` (capturing exact `conflict_files` on merge conflict `rc=96`, performing single-shot SHA-marked `<!-- lexweir-ci-auto-rerun: <sha> -->` `gh run rerun <id> --failed` on zero-failure `CANCELLED`/`TIMED_OUT` CI runs, and escalating repeat cancellations on the same SHA to `ci_status: "fail"`) and triage PRs in **Chinese (中文)** via `scripts/agent/post_review.sh`: `p0` -> `needs-human-review` + `blocked:p0`; `p1-defect` -> `changes-requested` (including zero-Stop-Line `merge_conflict` PRs routed back to `run_worker_queue.sh` for automatic `git rebase origin/main`, whereas conflicts carrying `stop-line-hit` or non-empty `stop_line_hits` remain `p0`); `p1-manual-qa` -> `ready-for-manual-qa` (only when `4a` blocking interactive/visual QA remains); `p2` -> `auto-reviewed:low-risk` (when `4a` is `无`, CI and merged-tree guards pass, and all evidences including `## 6` are complete). `post_review.sh` fails closed (`exit 3`) on non-Chinese review prose, missing 4-choice `LESSONS.md` assessment conclusions, or any `stop-line-hit` PR. After audit (and manual QA when applicable), Maintainers close via `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>` (SHA-locked `gh pr merge --match-head-commit <sha>`, linked-issue `in-progress` cleanup, sibling worktree removal, and clean `main` fast-forward).
