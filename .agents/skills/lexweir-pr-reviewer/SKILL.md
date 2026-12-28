---
name: lexweir-pr-reviewer
description: Run nightly read-only automated review on unreviewed open LexWeir PRs using deterministic guard verification, P0/P1/P2 risk triage, and SHA-tagged review comments.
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

- Pass `--pr <num>` to inspect a single PR, or `--force` to re-review even if the latest `headRefOid` was already reviewed.
- `review_prep.sh` lists open non-draft PRs, skips PRs whose latest commit SHA already has a `<!-- lexweir-nightly-review: <sha> -->` comment, checks out each target PR in an isolated detached temporary `git worktree`, evaluates trusted `scripts/agent/stop_lines.json` path & patch rules, runs `ablation_verify.sh` and `cmake -DLEXWEIR_GUARDS_ONLY=ON` + `ctest` (enforcing `--min-tests 12` against silent dependency skips), cleans up the temporary worktree automatically, and writes structured reports under `/tmp/lexweir-review-reports/`.
- If `review_prep.sh` reports 0 pending PRs, summarize that no unreviewed PRs are open and stop.

### 2. Perform Semantic Risk Triage (P0 -> P1 -> P2)
For each prepared PR, inspect its diff (`gh pr diff <num>`), PR body, linked issue, CI rollup, and local guard logs from `review_prep.sh`.

#### P0 — Hard Blocker (any hit -> `p0`, label `needs-human-review`)
- Touches Maintainer Stop-Lines (`scripts/agent/stop_lines.json`): `vcpkg.json`, root `CMakeLists.txt`, compiler/linker/sanitizer flags, compile definitions, or external dependency resolution (`find_package`/`find_library`/`pkg_check_modules`/`FetchContent`) in `tests/<layer>/CMakeLists.txt`, `.github/workflows/`, `tests/guards/`, `docs/rfcs/`, `docs/code-standards.md`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, new outbound network endpoint/telemetry, weakened `web_session_sidecar` or `@confidential` `fail_closed` fences, or reversed `docs/code-standards.md` boundaries.
- Violates local UI / console security red lines: UI/API endpoints listening on non-loopback interfaces (not `127.0.0.1`), missing `Host` DNS-rebinding checks, or exposing plaintext cookies, API keys, or session secrets.
- Violates C++20 architectural red lines: `L0 -> L4` layering breach, I/O/network/thread headers (including `<boost/filesystem...>`, `<boost/process...>`, `<boost/iostreams...>`, `<boost/beast...>`) in `src/pipeline/`, banned Boost components (`<boost/asio...>`, `<boost/regex...>`) / `<regex>` / eager static `RE2`, mutexes/condition variables/Boost thread-sync-fiber (`<boost/thread...>`, `<boost/sync...>`, `<boost/fiber...>`) in `src/core/`, `src/pipeline/`, `src/net/`, steady-state heap allocations outside `ChunkArena`, or secrets not scrubbed via `SessionArena` + `core::secure_zero`.
- Any CI check or local `ablation_verify.sh` / `ctest` gate failed.

#### P1 — Evidence or Quality Risk (any hit -> `p1`, label `needs-human-review`)
- Missing any of the 6 required PR evidences, or Red-Green proof is only a compile error / skipped test instead of a real behavioral `FAIL` -> `PASS`.
- Runtime behavior (including UI routes, states, or API contracts) changed without updating `docs/subsystems/*.md` (e.g., `docs/subsystems/gui-shell.md`), or missing `Closes #<issue>`.
- `Explicit Unverified List` contains core user paths (e.g., browser visual/interactive UI checks, macOS TTY/clipboard, live upstream protocol, cookie/auth flows) requiring human verification.
- Scope creep significantly beyond the linked issue.

#### P2 — Low-Risk Candidate (all satisfied -> `p2`, label `auto-reviewed:low-risk`)
- Zero P0 and P1 hits.
- CI and local `ablation_verify.sh` + `ctest` are all green.
- All 6 PR evidences are complete and consistent with the diff, and `docs/subsystems/*.md` is synchronized.

### 3. Post SHA-Tagged Review Comment and Update Labels
Write your concise Markdown review body to a temporary file (include risk level, guard results, exact `file:line` findings, and for `p2` include the exact `gh pr merge <num> --match-head-commit <sha>` command), then publish via:

```bash
bash scripts/agent/post_review.sh \
  --pr <num> \
  --sha <headRefOid> \
  --risk <p0|p1|p2> \
  --body-file /tmp/lexweir-review-reports/pr-<num>-comment.md
```

`post_review.sh` injects `<!-- lexweir-nightly-review: <sha> -->`, posts the PR comment, and swaps `needs-human-review` vs `auto-reviewed:low-risk` deterministically (failing closed with exit code `3` if `--risk p2` is attempted on a PR carrying `stop-line-hit`).

### 4. Final Summary
Output a concise table/list of reviewed PRs grouped by `P0/P1 (needs human review)` and `P2 (ready for SHA-locked merge)`.
