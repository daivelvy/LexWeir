---
name: lexweir-issue-worker
description: Claim one open 'ready' GitHub Issue in LexWeir, implement it in an isolated git worktree with Red-Green ablation and full guard verification, update docs/subsystems, and open a PR.
---

# LexWeir Issue Worker

Execute one asynchronous daytime development task for LexWeir in an isolated `git worktree`.

## Mandatory Pre-Read

Before editing any file, read:
1. `AGENTS.md`
2. `LESSONS.md`
3. `docs/subsystems/README.md` (and the owning subsystem doc for the claimed issue)
4. `docs/code-standards.md` and `docs/contributors.md`

## Workflow

### 1. Claim an Issue and Create an Isolated Worktree
Run the deterministic claim script from the repository root:

```bash
bash scripts/agent/claim_issue.sh
```

- Pass `--issue <num>` to claim a specific issue, `--force` (only together with `--issue <num>`) to re-claim an issue already labeled `in-progress`, or `--dry-run` to preview without mutating labels or worktrees.
- Auto-pickup is **dependency-aware**: it scans `ready` issue bodies for open blockers (`Depends on #N`, `Blocked by #N`, `前置依赖...#N`), skips blocked issues (`SKIPPED_BLOCKED=#<num>`), and claims the lowest-numbered unblocked `ready` issue. If no unblocked `ready` issue exists (`QUEUE_EMPTY=1`), report and stop.
- Claiming is **transactional**: pre-flight checks validate `OPEN` state, absence of `in-progress` (unless `--force`), and availability of both `WORKTREE_PATH` and local branch before mutating GitHub labels; if `git worktree add` fails, labels roll back automatically (`in-progress` -> `ready`).
- All subsequent reads, edits, builds, tests, and commits MUST happen inside the printed `WORKTREE_PATH`. Never edit files in the main checkout.

### 2. Inspect Scope and Stop-Lines
Read the claimed issue card (`gh issue view <num>`) and verify:
- Does implementing this issue require touching a Maintainer Stop-Line (`scripts/agent/stop_lines.json`: `vcpkg.json`, root `CMakeLists.txt`, compiler/linker/sanitizer flags, compile definitions, or external dependency resolution such as `find_package`/`find_library`/`pkg_check_modules`/`FetchContent` in `tests/<layer>/CMakeLists.txt`, `.github/workflows/`, `tests/guards/`, `docs/code-standards.md`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, new outbound network endpoints/telemetry, weakening `web_session_sidecar` / `@confidential` `fail_closed` fences, or reversing `docs/code-standards.md` boundaries)? Normal test target additions in `tests/<layer>/CMakeLists.txt` without flag, definition, or dependency-resolution changes are allowed.
- Does cross-layer work depend on an unlocked shared `.hpp` header that is not yet merged on `main`?

If either blocker applies, do **not** bypass it: comment on the issue explaining the blocker, add `needs-human-review`, and stop.

### 3. Implement and Keep Runtime Docs Synchronized
- Follow `L0 -> L4` acyclic physical layering (`src/core/` -> `src/pipeline/` & `src/policy/` -> `src/audit/` -> `src/net/` -> `src/cli/`).
- Every component `.cpp` (except `src/cli/main.cpp`) must `#include` its own `.hpp` first.
- No banned Boost components (`<boost/asio...>`, `<boost/regex...>` globally; `<boost/thread...>`, `<boost/sync...>`, `<boost/fiber...>` on hot paths; `<boost/filesystem...>`, `<boost/process...>`, `<boost/iostreams...>`, `<boost/beast...>` in `src/pipeline/`; `vcpkg.json`-approved modular Boost headers are allowed), no `<regex>`, no namespace-scope/static eager `RE2`, no mutexes/condition variables in `src/core/`, `src/pipeline/`, `src/net/`, and no I/O headers in `src/pipeline/`.
- Update the target runtime contract under `docs/subsystems/*.md` in the same PR (never create `docs/rfcs/`).
- **UI / Local Console Issues (Magpie Style)**: Keep proposals, wireframes, and screenshots in the GitHub Issue; update the owning UI runtime contract (e.g., `docs/subsystems/gui-shell.md`) in the same PR with merged routes/states/API contracts only. Enforce loopback-only (`127.0.0.1`) binding, `Host` DNS-rebinding checks, and zero plaintext cookie/secret exposure. Record browser visual/interactive checks in the PR's `Explicit Unverified List` unless verified via automated browser checks.

### 4. Red-Green Ablation and Mandatory Verification
1. Temporarily break the guarded logic on purpose, run the new/relevant test, and capture the real behavioral `FAIL` output (a compile error or skipped test does not count).
2. Restore the fix and confirm `PASS`.
3. Run the full verification loop inside `WORKTREE_PATH`:

```bash
bash tests/guards/ablation_verify.sh
cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON
cmake --build build-guards
ctest --test-dir build-guards --output-on-failure
```

### 5. Push and Open Pull Request
- Commit cleanly on the feature branch and push to `origin`.
- Open a PR using `.github/pull_request_template.md` with all 6 required evidences:
  1. Semantic change description + `Closes #<num>`
  2. Exact Break-It-On-Purpose (Red-Green) mutation and captured `FAIL` -> `PASS` output
  3. Full `ablation_verify.sh` and `ctest` output
  4. Explicit Unverified List (never silently omit untested macOS/TTY/upstream paths)
  5. Synchronized `docs/subsystems/*.md` path
  6. Note that final merge awaits SHA-locked review (`bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>`)

### 6. Rework Mode (`changes-requested` / Conflicting PRs)
When picking up an open PR labeled `changes-requested` (or flagged with a merge conflict against `origin/main` in nightly review):
1. Inspect the PR and latest review comments (`gh pr view <pr> --json number,headRefName,comments,body`) and check out its feature branch in an isolated sibling worktree (never in the `main` checkout):
   ```bash
   git fetch origin main <headRefName>
   git worktree add ../lexweir-issue-<issue_num> -B <headRefName> origin/<headRefName>
   ```
   (If `../lexweir-issue-<issue_num>` already exists, reuse it cleanly after verifying `git status`.)
2. Rebase onto latest `origin/main` (`git rebase origin/main`) and resolve any conflicts without expanding scope or touching unauthorized Stop-Line files.
3. Address every review finding (missing evidences, `docs/subsystems/*.md` drift, test/code defects), re-run Red-Green ablation + the full verification loop (`ablation_verify.sh` + `cmake`/`ctest`), update the PR body if evidences changed, and push with `git push --force-with-lease origin <headRefName>`.
4. Leave a brief reply comment noting the new head SHA so the next `/lexweir-pr-reviewer` pass audits the updated commit.

## Hard Prohibitions (No Ad-Hoc / No Free-Form Coding)
- **No Issue, No Coding**: Never start modifying code, config, or workflow files from an ad-hoc prompt without a tracked GitHub Issue created from `.github/ISSUE_TEMPLATE/agent-task.md`.
- **No Bypassing Worktree Isolation**: Never skip `scripts/agent/claim_issue.sh`, never edit files directly in the `main` checkout, never work on two issues in the same working tree, and never invent ad-hoc worktree paths or branch names.
- **No Going Rogue (Strict Scope Discipline)**: Never refactor unrelated files, expand scope beyond the claimed Issue, or deviate from documented `L0 -> L4` architectural boundaries.
- **No Bypassing Maintainer Stop-Lines**: Never touch `vcpkg.json`, root `CMakeLists.txt` (or compiler/linker/sanitizer flags, compile definitions, or external dependency resolution such as `find_package`/`find_library`/`pkg_check_modules`/`FetchContent` in `tests/<layer>/CMakeLists.txt`), `.github/workflows/`, `tests/guards/`, `docs/code-standards.md`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, outbound network/telemetry, or `web_session_sidecar` / `@confidential` `fail_closed` fences without explicit Maintainer authorization—stop immediately, comment on the Issue, and add `needs-human-review`.
- **No Stranded Local Diffs**: Never stop with uncommitted changes; always complete verification, commit, push, and open a PR with all 6 required evidences (`Closes #<num>` + synchronized `docs/subsystems/*.md`).
- Never merge your own PR or push directly to `main`.
- Never weaken guard budgets or silence failing tests to get green CI.
