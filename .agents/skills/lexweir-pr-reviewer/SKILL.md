---
name: lexweir-pr-reviewer
description: Run nightly read-only automated review on unreviewed open LexWeir PRs using deterministic guard verification, 4-state risk triage (p0/p1-defect/p1-manual-qa/p2), and SHA-tagged review comments.
---

# LexWeir PR Reviewer (Nightly Read-Only Audit)

Perform read-only nightly review of open, non-draft Pull Requests in LexWeir. Never merge PRs, never push commits to PR branches, and never modify `main`.

> **Mandatory Language Requirement (强制中文)**: Both the **posted GitHub PR review comment** (`--body-file`) AND the **terminal final summary** MUST be written **entirely in Chinese (中文)**—keeping technical identifiers, file paths, shell commands, risk tokens (`p0`, `p1-defect`, `p1-manual-qa`, `p2`), and the 4 canonical `LESSONS.md` conclusion keywords (`Add New Lesson`, `Already Added in This PR`, `Increment Existing Lesson`, `No Lesson Needed`) intact. `scripts/agent/post_review.sh` mechanically rejects (`exit 3`, zero `gh` calls) any review body with fewer than 8 Chinese characters in prose outside HTML comments and code blocks/spans.

## Canonical Rules (Single Source of Truth)

Anchor every triage decision against the canonical rule files (do not invent or duplicate ad-hoc criteria):
- `AGENTS.md` & `docs/code-standards.md` (C++20 physical layering, banned primitives, zero-heap/scrubbing, loopback UI security)
- `docs/contributors.md` & `scripts/agent/stop_lines.json` (Maintainer Stop-Line path/patch rules & 6 required PR evidences)
- `LESSONS.md` (active recurring failure patterns tracked toward `Seen 3×` promotion)

## Workflow

### 1. Run Deterministic Preparation & Local Guard Verification
From the repository root, run:

```bash
bash scripts/agent/review_prep.sh
```

- Flags: `--pr <num>` for a single PR; `--force` to re-audit an already-tagged `headRefOid`; `--skip-pending-ci` to skip PRs with overall `ci_status == "pending"` (default OFF; PRs with any failed check remain `"fail"` and are not skipped).
- `review_prep.sh` skips drafts and already-reviewed SHAs (`<!-- lexweir-nightly-review: <sha> -->`), evaluates trusted `scripts/agent/stop_lines.json` rules, runs merged-tree `ablation_verify.sh` + `cmake`/`ctest` (`--min-tests 12`, fail-closed `rc=97` under floor), cleans up temporary worktrees, and writes `/tmp/lexweir-review-reports/pr-<num>-summary.json`.
- Fail-closed preparation codes: `base_fetch_failed` (`rc=95`), `worktree_add_failed` (`rc=94`, per-PR isolated so remaining PRs still run), `merge_conflict` (`rc=96`), and `sha_mismatch` (`rc=98`).
- If `PENDING_PRS=0`, summarize that no unreviewed PRs are open and stop.

### 2. Perform 4-State Semantic Risk Triage (`p0` -> `p1-defect` -> `p1-manual-qa` -> `p2`)
For each prepared PR, inspect `gh pr diff <num>`, PR body, linked Issue, CI rollup (`ci_status` / `ci_summary`), preparation flags, and guard logs from `review_prep.sh`.

#### `p0` — Hard Blocker (labels: `needs-human-review`, `blocked:p0`)
- Hits any Maintainer Stop-Line in `scripts/agent/stop_lines.json` or `docs/contributors.md` §3 (including outbound network/telemetry or weakened `web_session_sidecar` / `@confidential` `fail_closed` fences).
- Violates any C++20 architectural or local UI security red line in `AGENTS.md` §2 / `docs/code-standards.md` (non-loopback bind, missing `Host` DNS-rebinding check, plaintext secret exposure, layering/banned-primitive/mutex/zero-heap/wipe breach).
- Preparation fail-closed trigger: `base_fetch_failed` (`rc=95`), `worktree_add_failed` (`rc=94`), `merge_conflict` (`rc=96`), or `sha_mismatch` (`rc=98`).
- Any CI check (`ci_status == "fail"`) or local `ablation_verify.sh` / `ctest` gate failed.

#### `p1-defect` — Agent-Fixable Defect (zero P0 hits -> label: `changes-requested`)
- Missing any of the 6 required PR evidences (`docs/contributors.md` §4), or Red-Green proof is only a compile error / skipped test rather than a real behavioral `FAIL` -> `PASS`.
- Runtime/UI behavior changed without updating `docs/subsystems/*.md`, missing `Closes #<issue>`, scope creep beyond the linked Issue, or non-blocking code/test defects fixable in Rework Mode.
- Note: PRs carrying `stop-line-hit` MUST be triaged as `p0` (`post_review.sh` fails closed with `exit 3` if `p1-defect`, `p1-manual-qa`, or `p2` is attempted on a `stop-line-hit` PR).

#### `p1-manual-qa` — Ready for Human Interactive / Visual QA (zero P0 & zero `p1-defect` -> label: `ready-for-manual-qa`)
- Code, CI (`ci_status == "pass"`), local merged-tree guards, all 6 evidences, and `docs/subsystems/*.md` are green.
- Only human interactive/visual QA remains in `Explicit Unverified List` (e.g., browser UI checks when headless screenshots were unavailable, macOS TTY/clipboard, live upstream protocol, cookie/auth flows).
- Include the exact post-QA closure command: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

#### `p2` — Low-Risk Merge Candidate (all satisfied -> label: `auto-reviewed:low-risk`)
- Zero `p0`, `p1-defect`, and `p1-manual-qa` hits; CI (`ci_status == "pass"`) and local merged-tree guards are green (do not mark `p2` while `ci_status == "pending"`).
- All 6 PR evidences are complete and consistent with the diff, and `docs/subsystems/*.md` is synchronized.
- Include the exact SHA-locked closure command: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

### 3. Post SHA-Tagged Review Comment and Update Labels (Mandatory Chinese / 必须全程中文)
Write a concise Markdown review body **in Chinese (中文)** to a temporary file containing:
1. **风险分级与门禁状态 (Risk Triage & Gate Status)**: risk state (`p0`/`p1-defect`/`p1-manual-qa`/`p2`), `ci_status`/`ci_summary`, `merge_conflict`/`worktree_add_failed`/`sha_mismatch`, and `ablation_verify.sh` + `ctest` results explained in Chinese.
2. **发现问题 (Findings)**: exact `file:line` references with Chinese explanations (or `无`).
3. **`LESSONS.md` 评估与结论 (`LESSONS.md` Assessment & Conclusion — Mandatory)**: every PR review MUST analyze whether the PR or review findings warrant landing or updating a lesson in `LESSONS.md`, and state **one** canonical conclusion keyword accompanied by a 1-line **Chinese** rationale (`post_review.sh` fails closed with `exit 3` if omitted):
   - `Add New Lesson`: The PR fixes or the review uncovered a non-trivial cross-platform, real-device, lifecycle, or thin-verification trap not yet recorded in `LESSONS.md` (propose the concise rule title and Chinese rationale; if a bugfix PR omitted a clearly warranted lesson, flag as `p1-defect` or note for Maintainer).
   - `Already Added in This PR`: The PR diff itself already adds/updates the appropriate `LESSONS.md` entry cleanly.
   - `Increment Existing Lesson (Seen N× -> (N+1)×)`: Matches an existing `LESSONS.md` entry (quote the exact `LESSONS.md` section heading; remind Maintainers in Chinese to promote into `docs/code-standards.md` + `tests/guards/` upon reaching `Seen 3×`).
   - `No Lesson Needed`: Routine feature/doc/refactor with no reusable trap (state brief 1-line Chinese reason).
4. **收口命令 (Closure Command, for `p1-manual-qa` / `p2`)**: exact `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

Publish via:

```bash
bash scripts/agent/post_review.sh \
  --pr <num> \
  --sha <headRefOid> \
  --risk <p0|p1-defect|p1-manual-qa|p2> \
  --body-file /tmp/lexweir-review-reports/pr-<num>-<short-sha>-comment.md
```

`post_review.sh` mechanically rejects (`exit 3`, zero `gh` calls) stale SHA markers, non-Chinese review bodies (< 8 Chinese characters in prose outside HTML comments and code blocks/spans), and review bodies missing the mandatory `LESSONS.md` assessment/conclusion; injects `<!-- lexweir-nightly-review: <sha> -->`; posts the comment; and applies 4-state labels (failing closed with `exit 3` if `stop-line-hit` is present or PR labels cannot be verified when removing `needs-human-review`).

### 4. Final Summary (Mandatory Chinese / 终端最终汇总必须使用中文)
Output a concise **Chinese (中文)** table/list of reviewed PRs grouped by:
1. `P0 (needs-human-review + blocked:p0)`
2. `P1-Defect (changes-requested — 待开发 Agent 返工修复)`
3. `P1-Manual-QA (ready-for-manual-qa — 待人工交互验收后执行 merge_pr.sh)`
4. `P2 (auto-reviewed:low-risk — 可执行 SHA 锁定的 merge_pr.sh)`
(For every reviewed PR, write all descriptions and findings in Chinese, and state its `LESSONS.md` 评估与结论 — `Add New Lesson`, `Already Added in This PR`, `Increment Existing Lesson (Seen N× -> (N+1)×)`, or `No Lesson Needed` with its 1-line Chinese rationale, quoting any proposed or matched `LESSONS.md` headings.)
