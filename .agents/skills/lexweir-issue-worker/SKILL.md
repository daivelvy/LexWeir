---
name: lexweir-issue-worker
description: Claim one open 'ready' GitHub Issue in LexWeir, implement it in an isolated git worktree with Red-Green ablation and full guard verification, update docs/subsystems, and open a PR.
---

# LexWeir Issue Worker

Execute one asynchronous daytime development task for LexWeir in an isolated `git worktree`. For continuous multi-issue queue draining with one fresh zero-context subagent per task, use `lexweir-queue-runner` (`.agents/skills/lexweir-queue-runner/SKILL.md`) or `scripts/agent/run_worker_queue.sh`.

## Canonical Rules (Single Source of Truth)

Read before editing any file—this skill defines **procedure**, while rules live solely in:
1. `AGENTS.md` (mandatory workflow red lines & C++20 architectural red lines)
2. `LESSONS.md` (known traps & `Seen N×` rules)
3. `docs/subsystems/README.md` (and the owning `docs/subsystems/*.md` contract for the claimed issue)
4. `docs/code-standards.md`, `docs/contributors.md`, and `scripts/agent/stop_lines.json` (Maintainer Stop-Lines & 6 required PR evidences)

## Workflow

### 1. Claim an Issue and Create an Isolated Worktree
Run the deterministic claim script from the repository root:

```bash
bash scripts/agent/claim_issue.sh
```

- Flags: `--issue <num>` to claim a specific issue; `--force` (only with `--issue <num>`) to re-claim an issue already labeled `in-progress`; `--dry-run` to preview without mutating labels or worktrees.
- Auto-pickup strips fenced code blocks (```` ``` ```` / `~~~`) before scanning `ready` issue bodies for open blockers (`Depends on #N`, `Blocked by #N`, `前置依赖...#N`), skips blocked issues (`SKIPPED_BLOCKED=#<num>`), and claims the lowest-numbered unblocked `ready` issue. If `QUEUE_EMPTY=1`, report and stop.
- Pre-flight validates `OPEN` state, absence of `in-progress` (unless `--force`), and branch/worktree availability before editing labels, rolling labels back automatically if `git worktree add` fails.
- Perform **all** subsequent reads, edits, builds, tests, and commits strictly inside the printed `WORKTREE_PATH` (never edit the main checkout).

### 2. Inspect Scope, Prototype Baselines, and Stop-Lines
Read the claimed issue card (`gh issue view <num>`) and check against `scripts/agent/stop_lines.json` and `docs/contributors.md` §3:
- Does the task touch any Maintainer Stop-Line path/patch rule or security/product boundary **without** explicit Maintainer pre-authorization in the Issue's `Maintainer Stop-Line 施工预授权` field (or an explicit Maintainer comment on the Issue)? (Note: pre-authorization permits implementation and PR creation within the named paths, while the PR still retains `stop-line-hit` for human SHA-locked merge.)
- Does cross-layer work have an open hard blocker on the `前置依赖` / `Depends on` / `Blocked by` line or depend on an unlocked shared `.hpp` header not yet merged on `main`?
- For UI / interactive tasks, does the Issue rely solely on a missing transient local path (such as `/tmp/...`) instead of an inline state contract / `<details>` HTML source or a Commit-SHA-pinned prototype in the independent `lexweir-prototypes` GitHub Pages repository?

If any blocker applies, stop immediately: comment the blocker on the Issue **in Chinese (中文)**, add `needs-human-review`, and wait (likewise, whenever creating a tracked task card, write the title and body in **Chinese (中文)** and submit via `bash scripts/agent/create_issue.sh`).

### 3. Implement and Keep Runtime Docs Synchronized
- Follow the C++20 layering, self-contained header, banned-primitive, loopback-bind (`LOOPBACK_ONLY_BIND`), and two-tier arena rules in `AGENTS.md` §2 and `docs/code-standards.md`, plus every data/round-trip invariant listed in the Issue's `核心数据与状态不变量`.
- Update the owning runtime contract under `docs/subsystems/*.md` in the same PR (never create `docs/rfcs/`).
- **UI / Desktop Studio & Local Console PRs (see `docs/contributors.md` §2)**: Interactive HTML prototypes live in the independent `lexweir-prototypes` GitHub Pages repository (linked in the Issue via both the live `github.io` preview URL and a Commit-SHA-locked `raw.githubusercontent.com` source URL or `<details>` block, paired with inline state specs in the Issue) while merged routes/states/API contracts live in `docs/subsystems/*.md` (e.g., `docs/subsystems/studio-desktop-ui.md`). When a headless browser or visual test harness is available, verify across **normal, empty, and error states** before opening the PR; if unavailable, explicitly disclose the missing visual check in `Explicit Unverified List`.

### 4. Red-Green Ablation and Mandatory Verification
1. Temporarily break the guarded logic on purpose, run the new/relevant test, and capture a real behavioral `FAIL` output (a compile error or skipped test does not count).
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
- Open a PR using `.github/pull_request_template.md` with all 6 required evidences defined in `docs/contributors.md` §4 (`Closes #<num>`, Red-Green `FAIL` -> `PASS` evidence, full `ablation_verify.sh` + `ctest` output, `Explicit Unverified List`, synchronized `docs/subsystems/*.md`, and note that closure awaits SHA-locked `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>`).

### 6. Rework Mode (`changes-requested` / Conflicting PRs)
When addressing an open PR labeled `changes-requested` or flagged with a merge conflict against `origin/main`:
1. Inspect review comments (`gh pr view <pr> --json number,headRefName,comments,body`) and check out its branch in an isolated sibling worktree (never in the `main` checkout):
   ```bash
   git fetch origin main <headRefName>
   git worktree add ../lexweir-issue-<issue_num> -B <headRefName> origin/<headRefName>
   ```
   (Reuse `../lexweir-issue-<issue_num>` cleanly if it already exists and `git status` is clean.)
2. Rebase onto `origin/main` (`git rebase origin/main`), resolve conflicts within scope, address every review finding, re-run Red-Green ablation + the Step 4 verification loop, update PR evidences if changed, and push via `git push --force-with-lease origin <headRefName>`.
3. Comment the updated head SHA on the PR for the next `/lexweir-pr-reviewer` pass.

## Hard Prohibitions
Enforce all mandatory workflow red lines in `AGENTS.md` §0 and `docs/contributors.md` §0 without exception: no coding without a tracked Issue, no bypassing `claim_issue.sh` / worktree isolation, no scope creep or weakening guards, no unauthorized Stop-Line edits, no stranded local diffs, and never push directly to `main` or self-merge.
