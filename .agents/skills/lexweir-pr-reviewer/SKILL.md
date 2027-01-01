---
name: lexweir-pr-reviewer
description: Run nightly read-only automated review on unreviewed open LexWeir PRs using deterministic guard verification, zero-shared-context dual-perspective adversarial audit (Auditor A spec/contract + Auditor B red-team security), 4-state risk triage (p0/p1-defect/p1-manual-qa/p2), and dual-signed SHA-tagged review comments.
---

# LexWeir PR Reviewer (Nightly Read-Only Audit)

Perform read-only nightly review of open, non-draft Pull Requests in LexWeir. Never merge PRs, never push commits to PR branches, and never modify `main` (100% read-only audit boundary; zero auto-merge or branch mutations).

> **Mandatory Language & Dual-Sign Requirement (强制中文与双视角双签门禁)**: Both the **posted GitHub PR review comment** (`--body-file`) AND the **terminal final summary** MUST be written **entirely in Chinese (中文)**—keeping technical identifiers, file paths, shell commands, risk tokens (`p0`, `p1-defect`, `p1-manual-qa`, `p2`), perspective headings (`Auditor A（规格与契约审计）`, `Auditor B（红队安全与跨层断链审计）`), and the 4 canonical `LESSONS.md` conclusion keywords (`Add New Lesson`, `Already Added in This PR`, `Increment Existing Lesson`, `No Lesson Needed`) intact. `scripts/agent/post_review.sh` mechanically rejects (`exit 3`, zero `gh` calls, before `--dry-run`) stale `lexweir-nightly-review` / `lexweir-dual-review` SHA markers, any review body with fewer than 8 Chinese characters in prose outside HTML comments and code blocks/spans, missing `LESSONS.md` 4-choice conclusions, and any `--risk p2` / `p1-manual-qa` body omitting either **Auditor A** or **Auditor B** outside HTML comments and fenced code blocks.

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

- Flags: `--pr <num>` for a single PR; `--force` to re-audit an already-tagged `headRefOid`; `--skip-pending-ci` to skip PRs with overall `ci_status == "pending"` (default OFF; PRs with any failed check remain `"fail"` and are not skipped); `--no-auto-rerun` to disable single-shot CI auto-rerun on zero-failure `CANCELLED`/`TIMED_OUT` checks.
- `review_prep.sh` skips drafts and already-reviewed SHAs (`<!-- lexweir-nightly-review: <sha> -->`), isolates all `gh --json` `stderr` into a `trap`-cleaned temp file, evaluates trusted `scripts/agent/stop_lines.json` path & patch rules (including `apps/studio/CMakeLists.txt` patch rules), runs merged-tree `ablation_verify.sh` + `cmake`/`ctest` (`--min-tests 12`, fail-closed `rc=97` under floor), captures exact conflicting paths into `conflict_files` before `git merge --abort` on merge conflicts (`rc=96`), cleans up temporary worktrees, and writes `/tmp/lexweir-review-reports/pr-<num>-summary.json`.
- **Single-Shot CI Auto-Rerun (`CI=auto-rerun`)**: When `statusCheckRollup` has `failed == 0` and at least one `CANCELLED`/`TIMED_OUT` check, `--no-auto-rerun` is unset, and no `<!-- lexweir-ci-auto-rerun: <headRefOid> -->` comment exists yet for that SHA, `review_prep.sh` runs `gh run rerun <run_id> --failed` once per deduplicated Actions run ID, posts a Chinese marker comment (`<!-- lexweir-ci-auto-rerun: <headRefOid> -->`), and records `"ci_auto_rerun_triggered": true` + `"ci_status": "auto-rerun"` (`CI=auto-rerun`). **When `ci_auto_rerun_triggered == true` (`ci_status == "auto-rerun"`), skip `post_review.sh` for this PR in the current pass** (do not post `<!-- lexweir-nightly-review: <sha> -->` or label `blocked:p0`) and wait for the rerun result on the next pass. If the same SHA is `CANCELLED`/`TIMED_OUT` again after that marker already exists, `review_prep.sh` will NOT rerun a second time and classifies `ci_status: "fail"`.
- Fail-closed preparation codes: `base_fetch_failed` (`rc=95`), `worktree_add_failed` (`rc=94`, per-PR isolated so remaining PRs still run), `merge_conflict` (`rc=96`, with `conflict_files[]`), and `sha_mismatch` (`rc=98`).
- If `PENDING_PRS=0`, summarize that no unreviewed PRs are open and stop.

### 2. Zero-Shared-Context Dual-Perspective Adversarial Audit (`Auditor A` + `Auditor B`)
For each prepared PR (excluding PRs deferred in this pass with `ci_auto_rerun_triggered == true` / `ci_status == "auto-rerun"`):

- **Fast-Fail Single-Perspective Shortcut (`p0` / `p1-defect` only)**: If `review_prep.sh` already hit a deterministic hard blocker (`base_fetch_failed`, `worktree_add_failed`, `sha_mismatch`, `stop_line_hits` non-empty or `stop-line-hit` label present, `ci_status == "fail"`, merged-tree `ablation_verify.sh`/`ctest` failure, or `merge_conflict` routed to `p0` / `p1-defect`), you may issue a direct `p0` or `p1-defect` report without spawning dual subagents (`post_review.sh` permits single-perspective fast blocking/rework for `p0` and `p1-defect`, and also accepts dual-reviewed `p0`/`p1-defect` reports).
- **Mandatory Dual-Blind Read-Only Subagents for Precheck-Passing PRs**: For EVERY PR that passes merged-tree precheck (and whenever final triage could be `p2` or `p1-manual-qa`), you **MUST** spawn **two independent, zero-shared-context read-only subagents in parallel** (for example two separate `research` subagents or isolated read-only reviewer invocations):
  - **Strict Isolation & Read-Only Contract**: Provide both subagents only the identical static audit inputs (`PR #<num>`, exact `headRefOid`, `gh pr diff <num>`, PR body, linked GitHub Issue, `/tmp/lexweir-review-reports/pr-<num>-summary.json`, and read-only access to the touched files & canonical rule docs). Neither subagent sees the other's reasoning or verdict, neither shares an author/implementer session history, and **both stay 100% read-only** (no file edits, no commits/pushes, no merge commands).
  - **Auditor A（规格与契约审计）**:
    - Verifies every invariant and acceptance criterion of the linked GitHub Issue (`Closes #<num>`).
    - Audits all 6 required PR evidences (`docs/contributors.md` §4), including explicit `4a` / `4b` Manual QA boundary separation and `## 6. Daily Integrated Smoke Recipe` (`SMOKE_SURFACE: headless-only` or `interactive`).
    - Verifies that Red-Green ablation proof demonstrates a real behavioral `FAIL` -> `PASS` (not a compile error or skipped test).
    - Verifies that owning `docs/subsystems/*.md` runtime truth is updated synchronously in the same PR and flags any out-of-scope edits (`scope creep`) or `docs/rfcs/` drift.
    - Returns an independent Chinese verdict: risk level (`p0` / `p1-defect` / `p1-manual-qa` / `p2`), exact `file:line` findings (or `无`), and `LESSONS.md` assessment recommendation.
  - **Auditor B（红队安全与跨层断链审计）**:
    - Assumes the implementation contains hidden bugs until disproven, actively hunting **5 targeted failure classes**:
      1. **跨层序列化与状态投影缺字段 / 全量覆盖丢数据**：检查 IPC/JSON/YAML/ViewModel 投影是否漏字段导致写回覆盖既有配置（参见 `LESSONS.md` `status_query` -> `policy.yaml` 整包覆盖陷阱）。
      2. **Arena 大块连续预分配导致隐式溢出或堆逃逸**：检查 `ChunkArena`（32KB）与 `SessionArena`（16KB）中容器 `reserve()` / 池块分配在 `libstdc++` 与 `libc++` 下的真实内联命中与零堆逃逸。
      3. **FD / 线程 `join` / Socket 关闭竞态与 `SIGPIPE`**：检查 `FD_CLOEXEC`、`shutdown -> join -> close` 顺序、非阻塞超时解耦以及 OpenSSL TLS `attach_nosigpipe_socket_bio` 防 `SIGPIPE`。
      4. **明文凭据残留与安全围栏松动**：检查日志、IPC、`argv`/临时文件（`O_CREAT | O_EXCL | O_NOFOLLOW`）、`SessionArena` 尾部字节 `secure_zero` 擦除，以及 `@confidential`、`web_session_sidecar` `fail_closed` 和回环 `127.0.0.1` + `Host`/`Origin` DNS-rebinding 围栏。
      5. **假绿单测与未覆盖真实闭环**：检查单测是否仅断言 Mock 对象而绕过了真实解析器、真实状态机、真实进程边界或跨层端到端往返路径。
    - Returns an independent Chinese verdict: risk level (`p0` / `p1-defect` / `p1-manual-qa` / `p2`), exact `file:line` findings (or `无`), and `LESSONS.md` assessment recommendation.
- **Strictest-Severity Aggregation Invariant (`max_severity`)**:
  - Compute the final PR risk strictly as `max_severity(Auditor A, Auditor B)` under the total order **`p0 > p1-defect > p1-manual-qa > p2`** (never downgrade either auditor's severity):
    - Either auditor returns `p0` -> final **`p0`**;
    - Else if either auditor returns `p1-defect` -> final **`p1-defect`**;
    - Else if either auditor returns `p1-manual-qa` -> final **`p1-manual-qa`**;
    - Else (both auditors independently clear `p2` and all prechecks/CI pass) -> final **`p2`**.

### 3. Perform 4-State Semantic Risk Triage (`p0` -> `p1-defect` -> `p1-manual-qa` -> `p2`)
Apply the rubric below within both independent auditors and when aggregating the final verdict from `gh pr diff <num>`, PR body, linked Issue, CI rollup (`ci_status` / `ci_summary`), preparation flags (`conflict_files`, `stop_line_hits`), and guard logs from `review_prep.sh`.

#### `p0` — Hard Blocker (labels: `needs-human-review`, `blocked:p0`)
- Hits any Maintainer Stop-Line in `scripts/agent/stop_lines.json` or `docs/contributors.md` §3 (including restricted compiler/linker/Sanitizer/dependency flags in `tests/<layer>/CMakeLists.txt` or `apps/studio/CMakeLists.txt`, commercial/GPL Qt or direct DB modules in `apps/studio/CMakeLists.txt`, outbound network/telemetry, or weakened `web_session_sidecar` / `@confidential` `fail_closed` fences), or the PR carries the `stop-line-hit` label.
- Violates any C++20 architectural or local UI security red line in `AGENTS.md` §2 / `docs/code-standards.md` (non-loopback bind, missing `Host` DNS-rebinding check, plaintext secret exposure, layering/banned-primitive/mutex/zero-heap/wipe breach).
- Preparation fail-closed trigger: `base_fetch_failed` (`rc=95`), `worktree_add_failed` (`rc=94`), `sha_mismatch` (`rc=98`), OR `merge_conflict` (`rc=96`) **when `stop_line_hits` is non-empty OR the PR has the `stop-line-hit` label**.
- Any CI check failed (`ci_status == "fail"`, including a repeat `CANCELLED`/`TIMED_OUT` after an existing `<!-- lexweir-ci-auto-rerun: <sha> -->` marker) or local `ablation_verify.sh` / `ctest` gate failed (excluding zero-Stop-Line `merge_conflict` `rc=96` routed to `p1-defect` below).

#### `p1-defect` — Agent-Fixable Defect (zero P0 hits -> label: `changes-requested`)
- **Zero-Stop-Line Merge Conflict Auto-Rebase Routing**: When and ONLY when `merge_conflict == true` (`rc=96`) **AND** `stop_line_hits` is empty (`[]`) **AND** the PR does NOT carry the `stop-line-hit` label (and has no other `p0` hits such as `ci_status == "fail"` or architectural/security red-line breaches), triage as `p1-defect` (`changes-requested`) and list every path from `summary.json`'s `conflict_files` in Findings so `run_worker_queue.sh` automatically dispatches a Rework Agent to `git rebase origin/main` and resolve the conflict; otherwise (`stop_line_hits` non-empty or `stop-line-hit` present) keep `p0`.
- Missing any of the 6 required PR evidences (`docs/contributors.md` §4, including missing `4a`/`4b` split or missing `## 6. Daily Integrated Smoke Recipe` / `SMOKE_SURFACE: headless-only|interactive`), or Red-Green proof is only a compile error / skipped test rather than a real behavioral `FAIL` -> `PASS`.
- Runtime/UI behavior changed without updating `docs/subsystems/*.md`, missing `Closes #<issue>`, scope creep beyond the linked Issue, or non-blocking code/test defects fixable in Rework Mode.
- Note: PRs carrying `stop-line-hit` MUST be triaged as `p0` (`post_review.sh` fails closed with `exit 3` if `p1-defect`, `p1-manual-qa`, or `p2` is attempted on a `stop-line-hit` PR).

#### `p1-manual-qa` — Ready for Human Interactive / Visual QA (zero P0 & zero `p1-defect` -> label: `ready-for-manual-qa`)
- Code, CI (`ci_status == "pass"`), local merged-tree guards, all 6 evidences (including `## 6. Daily Integrated Smoke Recipe`), and `docs/subsystems/*.md` are green.
- **Section `4a` (`Blocking Human Interactive / Visual QA Required Before Merge`) is non-empty (not `无`)** — or the diff introduces interactive GUI/QML, macOS real TTY/clipboard, live external cookie/auth/upstream protocol flows lacking automated/headless visual verification — requiring human interactive/visual QA before merge.
- Non-blocking platform or long-duration boundary disclosures recorded only in **Section `4b`** (e.g., Windows MSVC not run locally, 24h soak test not run) do **NOT** trigger `p1-manual-qa`.
- Include the exact post-QA closure command: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

#### `p2` — Low-Risk Merge Candidate (all satisfied -> label: `auto-reviewed:low-risk`)
- Zero `p0` and zero `p1-defect` hits, and **Section `4a` is explicitly `无`** (no blocking human interactive/visual QA required before merge; transparent non-blocking platform/long-duration disclosures in Section `4b` such as Windows MSVC are permitted without blocking `p2`).
- CI (`ci_status == "pass"`) and local merged-tree guards are green (do not mark `p2` while `ci_status` is `"pending"` or `"auto-rerun"`).
- All 6 PR evidences (including `## 6. Daily Integrated Smoke Recipe` with `SMOKE_SURFACE: headless-only` or `interactive`) are complete and consistent with the diff, and `docs/subsystems/*.md` is synchronized.
- Include the exact SHA-locked closure command: `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

### 4. Post Dual-Signed SHA-Tagged Review Comment and Update Labels (Mandatory Chinese / 必须全程中文)
Write a concise Markdown review body **in Chinese (中文)** to a temporary file containing:
1. **风险分级与门禁状态 (Risk Triage & Gate Status)**: final risk state (`p0`/`p1-defect`/`p1-manual-qa`/`p2` = `max_severity(Auditor A, Auditor B)` when dual-audited), `ci_status`/`ci_summary`, `merge_conflict` (and `conflict_files` when non-empty) / `worktree_add_failed` / `sha_mismatch`, and `ablation_verify.sh` + `ctest` results explained in Chinese.
2. **双视角独立审计结论 (Mandatory for `p2` & `p1-manual-qa`; optional for fast-fail `p0`/`p1-defect`)**:
   - **Auditor A（规格与契约审计）**: independent risk level + Chinese verification summary of linked Issue invariants, 6 evidences (`4a`/`4b` + `Smoke Recipe`), behavioral Red-Green proof, `docs/subsystems/*.md` sync, and scope discipline.
   - **Auditor B（红队安全与跨层断链审计）**: independent risk level + Chinese verification summary across the 5 red-team failure classes (cross-layer serialization/field-loss, Arena spillover/heap escape, FD/join/socket/`SIGPIPE` races, plaintext/fence leaks, and mock-only false-green tests).
3. **发现问题汇总 (Findings)**: exact `file:line` references merged from both auditors (and every path from `conflict_files` when routing a zero-Stop-Line conflict to `p1-defect`) with Chinese explanations (or `无`).
4. **`LESSONS.md` 评估与结论 (`LESSONS.md` Assessment & Conclusion — Mandatory)**: every PR review MUST analyze whether the PR or review findings warrant landing or updating a lesson in `LESSONS.md`, and state **one** canonical conclusion keyword accompanied by a 1-line **Chinese** rationale (`post_review.sh` fails closed with `exit 3` if omitted):
   - `Add New Lesson`: The PR fixes or the review uncovered a non-trivial cross-platform, real-device, lifecycle, or thin-verification trap not yet recorded in `LESSONS.md` (propose the concise rule title and Chinese rationale; if a bugfix PR omitted a clearly warranted lesson, flag as `p1-defect` or note for Maintainer).
   - `Already Added in This PR`: The PR diff itself already adds/updates the appropriate `LESSONS.md` entry cleanly.
   - `Increment Existing Lesson (Seen N× -> (N+1)×)`: Matches an existing `LESSONS.md` entry (quote the exact `LESSONS.md` section heading; remind Maintainers in Chinese to promote into `docs/code-standards.md` + `tests/guards/` upon reaching `Seen 3×`).
   - `No Lesson Needed`: Routine feature/doc/refactor with no reusable trap (state brief 1-line Chinese reason).
5. **收口命令 (Closure Command, for `p1-manual-qa` / `p2`)**: exact `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>`.

Publish via:

```bash
bash scripts/agent/post_review.sh \
  --pr <num> \
  --sha <headRefOid> \
  --risk <p0|p1-defect|p1-manual-qa|p2> \
  --body-file /tmp/lexweir-review-reports/pr-<num>-<short-sha>-comment.md
```

`post_review.sh` mechanically enforces fail-closed gates (`exit 3`, zero `gh` calls, before `--dry-run`):
- Rejects stale `<!-- lexweir-nightly-review: <other_sha> -->` OR `<!-- lexweir-dual-review: <other_sha> -->` markers (`<other_sha> != --sha`) across **all** `--risk` levels, and rejects forged matching `lexweir-dual-review` markers when either perspective section is missing.
- Rejects non-Chinese review bodies (< 8 Chinese characters in prose outside HTML comments and code blocks/spans) and bodies missing the mandatory `LESSONS.md` 4-choice assessment/conclusion.
- For `--risk p2` and `--risk p1-manual-qa` (unless emergency compatibility flag `--allow-single-review` is explicitly passed), requires both **Auditor A** (`Auditor A` or `规格与契约审计`) and **Auditor B** (`Auditor B` or `红队安全与跨层审计` / `红队安全与跨层断链审计`) outside HTML comments and fenced code blocks.
- Idempotently injects `<!-- lexweir-nightly-review: <sha> -->` and (whenever both perspective markers are present) `<!-- lexweir-dual-review: <sha> -->` for downstream merge-train verification; posts the comment; and applies 4-state labels (failing closed with `exit 3` if `stop-line-hit` is present or PR labels cannot be verified when removing `needs-human-review`).

### 5. Final Summary (Mandatory Chinese / 终端最终汇总必须使用中文)
Output a concise **Chinese (中文)** table/list of reviewed PRs grouped by:
1. `P0 (needs-human-review + blocked:p0)`
2. `P1-Defect (changes-requested — 待开发 Agent 返工修复 / 无止损冲突自动 Rebase)`
3. `P1-Manual-QA (ready-for-manual-qa — 待人工交互验收后执行 merge_pr.sh)`
4. `P2 (auto-reviewed:low-risk — 可执行 SHA 锁定的 merge_pr.sh)`
5. `CI Auto-Rerun Deferred (CI=auto-rerun — 已触发单次自动重跑，本轮跳过打标等待下一轮复核)` (when applicable)
(For every reviewed PR, write all descriptions and findings in Chinese, and state its `LESSONS.md` 评估与结论 — `Add New Lesson`, `Already Added in This PR`, `Increment Existing Lesson (Seen N× -> (N+1)×)`, or `No Lesson Needed` with its 1-line Chinese rationale, quoting any proposed or matched `LESSONS.md` headings.)
