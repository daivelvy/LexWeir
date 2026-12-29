---
name: lexweir-queue-runner
description: Thin zero-context multi-issue queue dispatcher for LexWeir. Continuously peeks the next changes-requested PR or unblocked ready Issue via scripts/agent/run_worker_queue.sh --peek and spawns one brand-new fresh subagent per task with a 3-consecutive-failure circuit breaker.
---

# LexWeir Zero-Context Queue Runner

Drain LexWeir's open `changes-requested` rework PRs and unblocked `ready` Issues continuously while keeping **zero cross-task context contamination**.

## Core Invariant (Thin Dispatcher Only)

As the queue runner, you are strictly a **scheduler**, never an implementer or reviewer:
- **NEVER** read `src/`, `tests/`, or implementation diffs.
- **NEVER** edit files, create commits, or run builds/tests yourself.
- **NEVER** review PRs opened during this run (self-review is forbidden).
- **NEVER** merge PRs.

## Dispatch Loop

Maintain four small in-memory trackers across the loop:
- `exclude_rework`: comma-separated PR numbers already attempted in this run (initially empty)
- `exclude_issue`: comma-separated Issue numbers already attempted in this run (initially empty)
- `consecutive_failures`: integer counter starting at `0`
- `results`: concise table of `(kind, number, status, pr_url_or_note, head_sha)`

Repeat with **no default cap** on total completed tasks (stop only when the queue is empty, a user-specified cap is reached, or the circuit breaker trips):

### 1. Peek Next Task (Deterministic SSOT)
Run from the repository root:

```bash
bash scripts/agent/run_worker_queue.sh --peek \
  --exclude-rework "<exclude_rework>" \
  --exclude-issue "<exclude_issue>"
```

(Pass `--no-rework` if the user explicitly asked to skip `changes-requested` PRs.)

- If output contains `QUEUE_EMPTY=1`, exit the loop and go to **Final Report**.
- Otherwise read `NEXT_KIND` (`rework` or `issue`), `NEXT_NUMBER`, `NEXT_TITLE`, and `NEXT_BRANCH`.

### 2. Spawn One Brand-New Fresh Subagent (Strict Isolation)
- Call `invoke_subagent` with a **brand-new subagent** for every single task — **NEVER reuse an existing subagent** (`send_message`) across different tasks.
- Pass **only** a minimal, zero-history prompt (never paste previous task logs, diffs, or summaries):
  - For `NEXT_KIND=issue`:
    > Repo: `<repo-root>` (current repository root). Follow `.agents/skills/lexweir-issue-worker/SKILL.md` strictly to claim and implement **Issue `#<NEXT_NUMBER>`** (`bash scripts/agent/claim_issue.sh --issue <NEXT_NUMBER>`). Do NOT merge and do NOT self-review. Return only: `status` (`succeeded` / `blocked` / `failed`), PR # & URL (if opened), head commit SHA, and a 1-line summary.
  - For `NEXT_KIND=rework`:
    > Repo: `<repo-root>` (current repository root). Follow `.agents/skills/lexweir-issue-worker/SKILL.md` §6 (Rework Mode) strictly to address **`changes-requested` PR `#<NEXT_NUMBER>`** (branch `<NEXT_BRANCH>`). Do NOT merge and do NOT self-review. Return only: `status` (`succeeded` / `blocked` / `failed`), PR # & URL, updated head commit SHA, and a 1-line summary.

### 3. Record Result & Enforce Circuit Breaker
When the subagent finishes:
1. Record only the brief result (`Issue/PR #`, `head SHA`, `status`) in `results`.
2. Immediately append `NEXT_NUMBER` to `exclude_rework` (if `rework`) or `exclude_issue` (if `issue`) so the same task is **never** dispatched twice in one run.
3. Update `consecutive_failures`:
   - If the task succeeded (PR opened/updated cleanly, and for `ready` issues the issue is no longer untouched `ready`): reset `consecutive_failures = 0`.
   - If the task failed, hit a Maintainer Stop-Line / blocker, or left the `ready` issue untouched: increment `consecutive_failures += 1`.
4. **Circuit Breaker**: If `consecutive_failures >= 3`, **stop immediately** and report the 3 consecutive failing tasks to the Maintainer.

## Unattended Terminal / Cron Mode

For unattended shell/cron execution outside an interactive agent session, invoke the same deterministic dispatcher directly:

```bash
bash scripts/agent/run_worker_queue.sh \
  --worker-cmd '<fresh-agent-cli-command>'
```

Each task runs in an isolated child process with `LEXWEIR_TASK_KIND`, `LEXWEIR_TASK_NUMBER`, `LEXWEIR_TASK_TITLE`, `LEXWEIR_TASK_BRANCH`, and `LEXWEIR_REPO_ROOT`, protected by `--lock-dir` (`exit 5` on contention), stuck-issue verification, and the same 3-consecutive-failure circuit breaker (`exit 4`).

## Final Report

Output a concise table of all attempted tasks (`Kind`, `Issue/PR #`, `Status`, `PR URL`, `Head SHA`), the halt reason (`queue_empty`, `user_cap`, or `circuit_breaker`), and explicitly remind the user to:
1. Review all opened/updated PRs in a **separate fresh conversation** using `/lexweir-pr-reviewer` (never self-review).
2. Merge audited PRs via SHA-locked `bash scripts/agent/merge_pr.sh --pr <num> --sha <sha>`.
