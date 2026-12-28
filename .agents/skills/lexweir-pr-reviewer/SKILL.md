---
name: lexweir-pr-reviewer
description: Run nightly read-only automated review on unreviewed open LexWeir PRs using deterministic guard verification, 4-state risk triage (p0/p1-defect/p1-manual-qa/p2), and SHA-tagged review comments.
---

# LexWeir PR Reviewer (Nightly Read-Only Audit)

Perform read-only nightly review of open, non-draft Pull Requests in LexWeir. Never merge PRs, never push commits to PR branches, and never modify `main`.

## Mandatory Baseline
Read `AGENTS.md` and `docs/contributors.md` to anchor architecture red lines, Maintainer Stop-Lines, and the 6 required PR evidences.

## Workflow

### 1. Run Deterministic Preparation & Local Guard Verification
From the repository root, run:

```bash
bash scripts/agent/review_prep.sh
```

- Pass `--pr <num>` to inspect a single PR, `--force` to re-review even if the latest `headRefOid` was already reviewed, or `--skip-pending-ci` to skip PRs whose overall `ci_status` is `"pending"` (default OFF so manual audits are not blocked by slow macOS GitHub runners; PRs with any already-failed check stay `ci_status: "fail"` and are not skipped).
- `review_prep.sh` lists open non-draft PRs (including `mergeable`, `mergeStateStatus`, and `statusCheckRollup`), skips PRs whose latest commit SHA already has a `<!-- lexweir-nightly-review: <sha> -->` comment, fails closed if fetching `origin/<baseRefName>` fails (`base_fetch_failed: true`, rc `95`), enforces strict `FETCH_HEAD == headRefOid` verification (failing closed with `sha_mismatch: true` and rc `98` on drift), checks out the exact `headRefOid` in an isolated temporary `git worktree`, runs a merge-conflict probe against `refs/remotes/origin/<baseRefName>` (failing closed with `merge_conflict: true` and rc `96` on conflict), evaluates trusted `scripts/agent/stop_lines.json` path & patch rules (against `refs/remotes/origin/<baseRefName>...<headRefOid>`), executes `ablation_verify.sh` and `cmake -DLEXWEIR_GUARDS_ONLY=ON` + `ctest` (enforcing `--min-tests 12`) on the **merged tree**, cleans up the temporary worktree automatically, and writes structured reports under `/tmp/lexweir-review-reports/pr-<num>-summary.json`.
- If `review_prep.sh` reports 0 pending PRs, summarize that no unreviewed PRs are open and stop.

### 2. Perform 4-State Semantic Risk Triage (`p0` -> `p1-defect` -> `p1-manual-qa` -> `p2`)
For each prepared PR, inspect its diff (`gh pr diff <num>`), PR body, linked issue, CI rollup (`ci_status` / `ci_summary`), merge state (`merge_conflict` / `sha_mismatch`), and local guard logs from `review_prep.sh`.

#### `p0` — Hard Blocker (any hit -> labels `needs-human-review`, `blocked:p0`)
- Touches Maintainer Stop-Lines (`scripts/agent/stop_lines.json`): `vcpkg.json`, root `CMakeLists.txt`, compiler/linker/sanitizer flags, compile definitions, or external dependency resolution (`find_package`/`find_library`/`pkg_check_modules`/`FetchContent`) in `tests/<layer>/CMakeLists.txt`, `.github/workflows/`, `tests/guards/`, `docs/rfcs/`, `docs/code-standards.md`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, new outbound network endpoint/telemetry, weakened `web_session_sidecar` or `@confidential` `fail_closed` fences, or reversed `docs/code-standards.md` boundaries.
- Violates local UI / console security red lines: UI/API endpoints listening on non-loopback interfaces (not `127.0.0.1`), missing `Host` DNS-rebinding checks, or exposing plaintext cookies, API keys, or session secrets.
- Violates C++20 architectural red lines: `L0 -> L4` layering breach, I/O/network/thread headers (including `<boost/filesystem...>`, `<boost/process...>`, `<boost/iostreams...>`, `<boost/beast...>`) in `src/pipeline/`, banned Boost components (`<boost/asio...>`, `<boost/regex...>`) / `<regex>` / eager static `RE2`, mutexes/condition variables/Boost thread-sync-fiber (`<boost/thread...>`, `<boost/sync...>`, `<boost/fiber...>`) in `src/core/`, `src/pipeline/`, `src/net/`, steady-state heap allocations outside `ChunkArena`, or secrets not scrubbed via `SessionArena` + `core::secure_zero`.
- Base ref fetch failure (`base_fetch_failed: true`, rc `95`), merge conflict against `origin/<baseRefName>` (`merge_conflict: true`, rc `96`), or strict SHA mismatch (`sha_mismatch: true`, rc `98`).
- Any CI check (`ci_status: "fail"`) or local `ablation_verify.sh` / `ctest` gate failed.

#### `p1-defect` — Agent-Fixable Defect (zero P0 hits, any defect hit -> label `changes-requested`)
- Missing any of the 6 required PR evidences, or Red-Green proof is only a compile error / skipped test instead of a real behavioral `FAIL` -> `PASS`.
- Runtime behavior (including UI routes, states, or API contracts) changed without updating `docs/subsystems/*.md` (e.g., `docs/subsystems/gui-shell.md`), or missing `Closes #<issue>`.
- Scope creep significantly beyond the linked issue, or non-blocking code/test defects that a coding agent can fix autonomously in Rework Mode.
- Note: If the PR also carries `stop-line-hit`, it MUST be triaged as `p0` (`post_review.sh` fails closed with exit code `3` if `p1-defect` is attempted on a `stop-line-hit` PR).

#### `p1-manual-qa` — Ready for Human Interactive / Visual QA (zero P0 & zero `p1-defect` hits -> label `ready-for-manual-qa`)
- Code, CI (`ci_status: "pass"`), local merged-tree `ablation_verify.sh` + `ctest`, all 6 evidences, and `docs/subsystems/*.md` are all green.
- ONLY human interactive/visual QA remains in `Explicit Unverified List` (e.g., browser visual/interactive UI checks, macOS TTY/clipboard, live upstream protocol, cookie/auth flows).
- Include the exact post-QA closure command in the review comment: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

#### `p2` — Low-Risk Merge Candidate (all satisfied -> label `auto-reviewed:low-risk`)
- Zero `p0`, `p1-defect`, and `p1-manual-qa` hits.
- CI (`ci_status: "pass"`) and local merged-tree `ablation_verify.sh` + `ctest` are all green (if `ci_status` is `"pending"`, do not mark `p2` until CI passes).
- All 6 PR evidences are complete and consistent with the diff, and `docs/subsystems/*.md` is synchronized.
- Include the exact SHA-locked closure command in the review comment: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

### 3. Post SHA-Tagged Review Comment and Update Labels
Write your concise Markdown review body to a temporary file (include risk level, merge-conflict/CI/guard results, exact `file:line` findings, and for `p1-manual-qa` / `p2` include the exact `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>` command), then publish via:

```bash
bash scripts/agent/post_review.sh \
  --pr <num> \
  --sha <headRefOid> \
  --risk <p0|p1-defect|p1-manual-qa|p2> \
  --body-file /tmp/lexweir-review-reports/pr-<num>-<short-sha>-comment.md
```

`post_review.sh` validates that `--body-file` does not contain a stale `<!-- lexweir-nightly-review: <other_sha> -->` marker (failing closed with exit code `3` and zero mutations on SHA mismatch), injects `<!-- lexweir-nightly-review: <sha> -->`, posts the PR comment, and deterministically applies the 4-state labels (failing closed with exit code `3` and zero mutations if `p1-defect`, `p1-manual-qa`, or `p2` is attempted on a PR carrying `stop-line-hit` or when PR labels cannot be verified).

### 4. Final Summary
Output a concise table/list of reviewed PRs grouped by:
1. `P0 (needs-human-review + blocked:p0)`
2. `P1-Defect (changes-requested — ready for coding agent rework)`
3. `P1-Manual-QA (ready-for-manual-qa — ready for human interactive check + merge_pr.sh)`
4. `P2 (auto-reviewed:low-risk — ready for SHA-locked merge_pr.sh)`
