#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test suite for scripts/agent/run_worker_queue.sh:
# 1. Priority order + blocker filtering + gh stderr noise isolation:
#    - Drains non-draft `changes-requested` PRs first (ascending PR number, skipping drafts),
#      then lowest-numbered unblocked `ready` Issue, skipping open blockers & `in-progress`,
#      while NOT being falsely blocked by fenced code block refs (``` / ~~~).
#    - Stub `gh` emits multi-line `hint:` noise on stderr alongside JSON on stdout (exit 0),
#      and fail-closed stderr diagnostics on non-zero `gh` exit.
# 2. Unlimited default (--max-issues 0):
#    - Drains all 4 eligible queued items in exact sequence, passing fresh LEXWEIR_TASK_* env
#      vars in isolated child processes, exiting 0 with HALT_REASON=queue_empty.
# 3. Consecutive failure circuit breaker (default 3):
#    - Fails 2 times -> 1 success resets counter to 0 -> fails 3 consecutive times ->
#      halts immediately with exit 4 and HALT_REASON=circuit_breaker WITHOUT running a 4th item.
# 4. Anti-infinite-loop / stuck-issue guard:
#    - Worker exiting 0 without mutating a `ready` issue is counted as failed, NEVER retried in
#      the same run, and counts toward the consecutive failure circuit breaker.
# 5. CLI modes, lock contention & signal cleanup:
#    - --peek, --exclude-rework, --exclude-issue, --no-rework, --dry-run, --max-issues N,
#      --lock-dir re-entry lock contention (exit 5 without deleting existing lock),
#      and SIGTERM signal cleanup (removes --lock-dir and exits 143).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
QUEUE_SRC="${SCRIPT_DIR}/run_worker_queue.sh"

TMP_ROOT="$(mktemp -d /tmp/lexweir-worker-queue-test.XXXXXX)"
trap 'if [[ -f "${TMP_ROOT}/sigterm-worker.pid" ]]; then kill -TERM "$(cat "${TMP_ROOT}/sigterm-worker.pid")" 2>/dev/null || true; fi; rm -rf "$TMP_ROOT"' EXIT

WORK_REPO="${TMP_ROOT}/lexweir"
STUB_BIN="${TMP_ROOT}/bin"
STATE_DIR="${TMP_ROOT}/state"
mkdir -p "$WORK_REPO" "$STUB_BIN" "$STATE_DIR"

git init "$WORK_REPO" >/dev/null 2>&1
(
  cd "$WORK_REPO"
  git config user.email "test@lexweir.local"
  git config user.name "LexWeir Test"
  mkdir -p scripts/agent
  cp "$QUEUE_SRC" scripts/agent/run_worker_queue.sh
  chmod +x scripts/agent/run_worker_queue.sh
  echo "seed" >README.md
  git add .
  git commit -m "seed" >/dev/null 2>&1
)

# Stub `gh` reads dynamic JSON state from $STUB_STATE_FILE and ALWAYS emits multi-line
# `hint:` noise to stderr on exit 0 (and simulates fail-closed error when STUB_GH_FAIL=1).
cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

if [[ "${STUB_GH_FAIL:-0}" == "1" ]]; then
  echo "HTTP 503: simulated GitHub API outage" >&2
  exit 1
fi

printf 'hint: informational stderr line 1 from gh wrapper\nhint: do not merge stderr into --json stdout\n' >&2

STATE_FILE="${STUB_STATE_FILE:?}"

python3 - "$STATE_FILE" "$@" <<'PY'
import json, sys

state_file = sys.argv[1]
args = sys.argv[2:]

with open(state_file, "r", encoding="utf-8") as fh:
    state = json.load(fh)

if len(args) >= 2 and args[0] == "pr" and args[1] == "list":
    prs = [
        pr for pr in state.get("prs", [])
        if (pr.get("state", "OPEN").upper() == "OPEN")
        and ("changes-requested" in [l.lower() for l in pr.get("labels", [])])
    ]
    out = [
        {
            "number": pr["number"],
            "title": pr["title"],
            "isDraft": bool(pr.get("isDraft", False)),
            "headRefName": pr.get("headRefName", ""),
            "baseRefName": pr.get("baseRefName", "main"),
        }
        for pr in prs
    ]
    print(json.dumps(out))
    sys.exit(0)

if len(args) >= 2 and args[0] == "issue" and args[1] == "list":
    if "--label" in args and "ready" in args:
        issues = [
            iss for iss in state.get("issues", [])
            if (iss.get("state", "OPEN").upper() == "OPEN")
            and ("ready" in [l.lower() for l in iss.get("labels", [])])
        ]
        out = [
            {
                "number": iss["number"],
                "title": iss["title"],
                "state": iss.get("state", "OPEN"),
                "labels": [{"name": l} for l in iss.get("labels", [])],
                "body": iss.get("body", ""),
            }
            for iss in issues
        ]
        print(json.dumps(out))
        sys.exit(0)
    else:
        open_nums = [
            {"number": iss["number"]}
            for iss in state.get("issues", [])
            if iss.get("state", "OPEN").upper() == "OPEN"
        ]
        for extra in state.get("extra_open_issue_numbers", []):
            open_nums.append({"number": extra})
        print(json.dumps(open_nums))
        sys.exit(0)

if len(args) >= 3 and args[0] == "issue" and args[1] == "view":
    target = int(args[2])
    for iss in state.get("issues", []):
        if int(iss["number"]) == target:
            out = {
                "number": iss["number"],
                "state": iss.get("state", "OPEN"),
                "labels": [{"name": l} for l in iss.get("labels", [])],
            }
            print(json.dumps(out))
            sys.exit(0)
    print(f"issue #{target} not found", file=sys.stderr)
    sys.exit(1)

print(f"unexpected gh invocation: {args}", file=sys.stderr)
sys.exit(1)
PY
EOF
chmod +x "${STUB_BIN}/gh"

# Helper to mark a PR or Issue completed inside $STUB_STATE_FILE
cat >"${STUB_BIN}/mutate-state" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
STATE_FILE="$1"
KIND="$2"
NUM="$3"
python3 - "$STATE_FILE" "$KIND" "$NUM" <<'PY'
import json, sys

path, kind, num = sys.argv[1], sys.argv[2], int(sys.argv[3])
with open(path, "r", encoding="utf-8") as fh:
    state = json.load(fh)

if kind == "rework":
    for pr in state.get("prs", []):
        if int(pr["number"]) == num:
            pr["labels"] = [l for l in pr.get("labels", []) if l.lower() != "changes-requested"]
else:
    for iss in state.get("issues", []):
        if int(iss["number"]) == num:
            labels = [l for l in iss.get("labels", []) if l.lower() != "ready"]
            if "in-progress" not in [l.lower() for l in labels]:
                labels.append("in-progress")
            iss["labels"] = labels

with open(path, "w", encoding="utf-8") as fh:
    json.dump(state, fh)
PY
EOF
chmod +x "${STUB_BIN}/mutate-state"

write_priority_state() {
  local target_file="$1"
  cat >"$target_file" <<'JSON'
{
  "prs": [
    {
      "number": 15,
      "title": "Draft Rework PR (Must Skip)",
      "isDraft": true,
      "headRefName": "feat/issue-15-draft",
      "baseRefName": "main",
      "labels": ["changes-requested"]
    },
    {
      "number": 20,
      "title": "Second Rework PR, With Comma",
      "isDraft": false,
      "headRefName": "feat/issue-20-second",
      "baseRefName": "main",
      "labels": ["changes-requested"]
    },
    {
      "number": 18,
      "title": "First Rework PR",
      "isDraft": false,
      "headRefName": "feat/issue-18-first",
      "baseRefName": "release",
      "labels": ["changes-requested"]
    }
  ],
  "issues": [
    {
      "number": 59,
      "title": "Open Blocker Dependency",
      "state": "OPEN",
      "labels": ["in-progress"],
      "body": "Blocker issue"
    },
    {
      "number": 60,
      "title": "Blocked Ready Issue",
      "state": "OPEN",
      "labels": ["ready"],
      "body": "Depends on #59"
    },
    {
      "number": 61,
      "title": "Already In-Progress Issue",
      "state": "OPEN",
      "labels": ["ready", "in-progress"],
      "body": "Should be skipped"
    },
    {
      "number": 62,
      "title": "Fenced Code Block Only Refs",
      "state": "OPEN",
      "labels": ["ready"],
      "body": "Example only:\n```markdown\nDepends on #999\nBlocked by #59\n```\n~~~text\n前置依赖 #59\n~~~\nNo real blockers."
    },
    {
      "number": 63,
      "title": "Closed Dependency Issue",
      "state": "OPEN",
      "labels": ["ready"],
      "body": "Depends on #10 and self #63"
    }
  ],
  "extra_open_issue_numbers": [999]
}
JSON
}

# ---------------------------------------------------------------------------
# Case 1 & Case 5a: --peek, --exclude-rework, --exclude-issue, --no-rework,
#                   --dry-run, and fail-closed gh stderr diagnostics
# ---------------------------------------------------------------------------
STATE1="${STATE_DIR}/state1.json"
write_priority_state "$STATE1"

# Pre-create a lock dir to prove --peek and --dry-run do NOT contend on the lock
PEEK_LOCK="${TMP_ROOT}/peek-existing.lock"
mkdir -p "$PEEK_LOCK"

PEEK1="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --peek --exclude-rework "" --exclude-issue "" --lock-dir "$PEEK_LOCK"
)"
for expected in \
  "QUEUE_EMPTY=0" \
  "NEXT_KIND=rework" \
  "NEXT_NUMBER=18" \
  "NEXT_TITLE=First Rework PR" \
  "NEXT_BRANCH=feat/issue-18-first" \
  "NEXT_BASE=release"; do
  if ! grep -Fqx "$expected" <<<"$PEEK1"; then
    echo "[FAIL] Case 1a --peek missing '${expected}'. Got:" >&2
    echo "$PEEK1" >&2
    exit 1
  fi
done
if [[ ! -d "$PEEK_LOCK" ]]; then
  echo "[FAIL] Case 1a --peek unexpectedly removed pre-existing lock dir." >&2
  exit 1
fi

PEEK2="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --peek --exclude-rework 18
)"
if ! grep -Fqx "NEXT_KIND=rework" <<<"$PEEK2" || ! grep -Fqx "NEXT_NUMBER=20" <<<"$PEEK2"; then
  echo "[FAIL] Case 1b --exclude-rework 18 did not advance to PR #20. Got:" >&2
  echo "$PEEK2" >&2
  exit 1
fi

PEEK3="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --peek --no-rework
)"
for expected in \
  "QUEUE_EMPTY=0" \
  "NEXT_KIND=issue" \
  "NEXT_NUMBER=62" \
  "NEXT_TITLE=Fenced Code Block Only Refs" \
  "NEXT_BRANCH=" \
  "NEXT_BASE="; do
  if ! grep -Fqx "$expected" <<<"$PEEK3"; then
    echo "[FAIL] Case 1c --no-rework missing '${expected}' (must skip blocked #60, in-progress #61, and not be falsely blocked by fenced #999/#59). Got:" >&2
    echo "$PEEK3" >&2
    exit 1
  fi
done

PEEK4="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --peek --no-rework --exclude-issue 62
)"
if ! grep -Fqx "NEXT_KIND=issue" <<<"$PEEK4" || ! grep -Fqx "NEXT_NUMBER=63" <<<"$PEEK4"; then
  echo "[FAIL] Case 1d --exclude-issue 62 did not pick #63. Got:" >&2
  echo "$PEEK4" >&2
  exit 1
fi

PEEK5="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --peek --no-rework --exclude-issue 62,63
)"
if ! grep -Fqx "QUEUE_EMPTY=1" <<<"$PEEK5" || ! grep -Fqx "ALL_BLOCKED=1" <<<"$PEEK5"; then
  echo "[FAIL] Case 1e expected QUEUE_EMPTY=1 + ALL_BLOCKED=1 when only blocked #60 remains. Got:" >&2
  echo "$PEEK5" >&2
  exit 1
fi

# Dry-run must NOT invoke --worker-cmd
DRY_LOG="${TMP_ROOT}/dry-worker.log"
: >"$DRY_LOG"
DRY_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --dry-run --lock-dir "$PEEK_LOCK" --worker-cmd "echo RAN >> '${DRY_LOG}'"
)"
if ! grep -Fqx "DRY_RUN=1" <<<"$DRY_OUT" || ! grep -Fqx "NEXT_NUMBER=18" <<<"$DRY_OUT"; then
  echo "[FAIL] Case 1f --dry-run unexpected output:" >&2
  echo "$DRY_OUT" >&2
  exit 1
fi
if [[ -s "$DRY_LOG" ]]; then
  echo "[FAIL] Case 1f --dry-run invoked worker command!" >&2
  exit 1
fi

# Fail-closed stderr propagation when gh exits non-zero
set +e
GH_FAIL_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" STUB_GH_FAIL=1 \
    bash scripts/agent/run_worker_queue.sh --peek 2>&1
)"
GH_FAIL_RC=$?
set -e
if [[ "$GH_FAIL_RC" -eq 0 ]] || ! grep -Fq "simulated GitHub API outage" <<<"$GH_FAIL_OUT"; then
  echo "[FAIL] Case 1g expected fail-closed non-zero exit with stderr diagnostic on gh failure. rc=${GH_FAIL_RC} out=${GH_FAIL_OUT}" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 2: Unlimited default (--max-issues 0) drains all 4 eligible items in
#         exact priority order with fresh child processes & LEXWEIR_TASK_* env
# ---------------------------------------------------------------------------
STATE2="${STATE_DIR}/state2.json"
write_priority_state "$STATE2"
DRAIN_LOG="${TMP_ROOT}/drain2.log"
: >"$DRAIN_LOG"
LOCK2="${TMP_ROOT}/queue2.lock"

WORKER2="${TMP_ROOT}/worker2.sh"
cat >"$WORKER2" <<EOF
#!/usr/bin/env bash
set -euo pipefail
printf '%s|%s|%s|%s|%s|%s\n' \
  "\$\$" \
  "\${LEXWEIR_TASK_KIND}" \
  "\${LEXWEIR_TASK_NUMBER}" \
  "\${LEXWEIR_TASK_BRANCH}" \
  "\${LEXWEIR_REPO_ROOT}" \
  "\${LEXWEIR_TASK_TITLE}" >>"${DRAIN_LOG}"
# Rework PR #18 intentionally keeps its 'changes-requested' label (as in real life
# before /lexweir-pr-reviewer re-audits it) to verify per-run attempted-PR deduplication.
if [[ "\${LEXWEIR_TASK_KIND}" != "rework" || "\${LEXWEIR_TASK_NUMBER}" != "18" ]]; then
  "${STUB_BIN}/mutate-state" "${STATE2}" "\${LEXWEIR_TASK_KIND}" "\${LEXWEIR_TASK_NUMBER}"
fi
EOF
chmod +x "$WORKER2"

OUT2="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE2" \
    bash scripts/agent/run_worker_queue.sh --lock-dir "$LOCK2" --worker-cmd "$WORKER2"
)"
if ! grep -Fq "COMPLETED=4 FAILED=0 HALT_REASON=queue_empty" <<<"$OUT2"; then
  echo "[FAIL] Case 2 expected COMPLETED=4 FAILED=0 HALT_REASON=queue_empty, got:" >&2
  echo "$OUT2" >&2
  exit 1
fi
if [[ -e "$LOCK2" ]]; then
  echo "[FAIL] Case 2 left lock directory behind after clean exit: $LOCK2" >&2
  exit 1
fi

EXPECTED_REPO="$(cd "$WORK_REPO" && git rev-parse --show-toplevel)"
python3 - "$DRAIN_LOG" "$EXPECTED_REPO" <<'PY'
import sys

log_path, expected_repo = sys.argv[1], sys.argv[2]
with open(log_path, "r", encoding="utf-8") as fh:
    rows = [line.rstrip("\n").split("|", 5) for line in fh if line.strip()]

expected = [
    ("rework", "18", "feat/issue-18-first", expected_repo, "First Rework PR"),
    ("rework", "20", "feat/issue-20-second", expected_repo, "Second Rework PR, With Comma"),
    ("issue", "62", "", expected_repo, "Fenced Code Block Only Refs"),
    ("issue", "63", "", expected_repo, "Closed Dependency Issue"),
]
actual = [tuple(r[1:]) for r in rows]
if actual != expected:
    print(f"[FAIL] Case 2 dispatch mismatch.\nExpected: {expected}\nActual:   {actual}", file=sys.stderr)
    sys.exit(1)

pids = [r[0] for r in rows]
if len(set(pids)) != len(pids):
    print(f"[FAIL] Case 2 expected fresh child PID per task, got: {pids}", file=sys.stderr)
    sys.exit(1)
PY

# ---------------------------------------------------------------------------
# Case 3: Consecutive failure circuit breaker (default 3)
#         fail #101, fail #102 -> succeed #103 (resets counter to 0) ->
#         fail #104, fail #105, fail #106 -> halt immediately with exit 4
#         and HALT_REASON=circuit_breaker WITHOUT running #107!
# ---------------------------------------------------------------------------
STATE3="${STATE_DIR}/state3.json"
cat >"$STATE3" <<'JSON'
{
  "prs": [],
  "issues": [
    {"number": 101, "title": "Fail 1", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 102, "title": "Fail 2", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 103, "title": "Succeed Reset", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 104, "title": "Fail After Reset 1", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 105, "title": "Fail After Reset 2", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 106, "title": "Fail After Reset 3", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 107, "title": "Must Not Run", "state": "OPEN", "labels": ["ready"], "body": ""}
  ]
}
JSON

CB_LOG="${TMP_ROOT}/cb3.log"
: >"$CB_LOG"
WORKER3="${TMP_ROOT}/worker3.sh"
cat >"$WORKER3" <<EOF
#!/usr/bin/env bash
set -euo pipefail
echo "\${LEXWEIR_TASK_NUMBER}" >>"${CB_LOG}"
if [[ "\${LEXWEIR_TASK_NUMBER}" == "103" ]]; then
  "${STUB_BIN}/mutate-state" "${STATE3}" "issue" "103"
  exit 0
fi
exit 1
EOF
chmod +x "$WORKER3"

set +e
OUT3="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE3" LEXWEIR_WORKER_CMD="$WORKER3" \
    bash scripts/agent/run_worker_queue.sh --lock-dir "${TMP_ROOT}/queue3.lock" 2>&1
)"
RC3=$?
set -e

if [[ "$RC3" -ne 4 ]]; then
  echo "[FAIL] Case 3 expected exit 4 on circuit breaker, got rc=${RC3}. Output:" >&2
  echo "$OUT3" >&2
  exit 1
fi
if ! grep -Fq "COMPLETED=1 FAILED=5 HALT_REASON=circuit_breaker" <<<"$OUT3"; then
  echo "[FAIL] Case 3 expected COMPLETED=1 FAILED=5 HALT_REASON=circuit_breaker, got:" >&2
  echo "$OUT3" >&2
  exit 1
fi
ACTUAL_CB_SEQ="$(tr '\n' ',' <"$CB_LOG")"
if [[ "$ACTUAL_CB_SEQ" != "101,102,103,104,105,106," ]]; then
  echo "[FAIL] Case 3 expected dispatch sequence 101,102,103,104,105,106, (and never 107), got: '${ACTUAL_CB_SEQ}'" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 4: Anti-infinite-loop & stuck-issue guard
#         4a: #201 worker exits 0 without mutating issue -> counted as FAILED,
#             never retried, #202 runs and succeeds.
#         4b: 3 stuck issues in a row (#301..#303) trip circuit breaker (exit 4)
#             and #304 never runs.
# ---------------------------------------------------------------------------
STATE4A="${STATE_DIR}/state4a.json"
cat >"$STATE4A" <<'JSON'
{
  "prs": [],
  "issues": [
    {"number": 201, "title": "Stuck Zero-Exit Issue", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 202, "title": "Normal Issue", "state": "OPEN", "labels": ["ready"], "body": ""}
  ]
}
JSON

STUCK_LOG="${TMP_ROOT}/stuck4a.log"
: >"$STUCK_LOG"
WORKER4A="${TMP_ROOT}/worker4a.sh"
cat >"$WORKER4A" <<EOF
#!/usr/bin/env bash
set -euo pipefail
echo "\${LEXWEIR_TASK_NUMBER}" >>"${STUCK_LOG}"
if [[ "\${LEXWEIR_TASK_NUMBER}" == "202" ]]; then
  "${STUB_BIN}/mutate-state" "${STATE4A}" "issue" "202"
fi
exit 0
EOF
chmod +x "$WORKER4A"

OUT4A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE4A" \
    bash scripts/agent/run_worker_queue.sh --lock-dir "${TMP_ROOT}/queue4a.lock" --worker-cmd "$WORKER4A" 2>&1
)"
if ! grep -Fq "COMPLETED=1 FAILED=1 HALT_REASON=queue_empty" <<<"$OUT4A"; then
  echo "[FAIL] Case 4a expected COMPLETED=1 FAILED=1 HALT_REASON=queue_empty for stuck issue #201, got:" >&2
  echo "$OUT4A" >&2
  exit 1
fi
ACTUAL_4A_SEQ="$(tr '\n' ',' <"$STUCK_LOG")"
if [[ "$ACTUAL_4A_SEQ" != "201,202," ]]; then
  echo "[FAIL] Case 4a expected each issue attempted once (201,202,), got: '${ACTUAL_4A_SEQ}'" >&2
  exit 1
fi

STATE4B="${STATE_DIR}/state4b.json"
cat >"$STATE4B" <<'JSON'
{
  "prs": [],
  "issues": [
    {"number": 301, "title": "Stuck 1", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 302, "title": "Stuck 2", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 303, "title": "Stuck 3", "state": "OPEN", "labels": ["ready"], "body": ""},
    {"number": 304, "title": "Must Not Run", "state": "OPEN", "labels": ["ready"], "body": ""}
  ]
}
JSON
STUCK_LOG_B="${TMP_ROOT}/stuck4b.log"
: >"$STUCK_LOG_B"

set +e
OUT4B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE4B" \
    bash scripts/agent/run_worker_queue.sh --lock-dir "${TMP_ROOT}/queue4b.lock" \
      --worker-cmd "echo \"\$LEXWEIR_TASK_NUMBER\" >> '${STUCK_LOG_B}'; exit 0" 2>&1
)"
RC4B=$?
set -e
if [[ "$RC4B" -ne 4 ]] || ! grep -Fq "COMPLETED=0 FAILED=3 HALT_REASON=circuit_breaker" <<<"$OUT4B"; then
  echo "[FAIL] Case 4b expected exit 4 + circuit_breaker on 3 consecutive stuck issues. rc=${RC4B} out=${OUT4B}" >&2
  exit 1
fi
if grep -Fqx "304" "$STUCK_LOG_B"; then
  echo "[FAIL] Case 4b dispatched #304 after 3 stuck issues tripped circuit breaker!" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 5b: --max-issues N cap stops cleanly at N completed tasks
# ---------------------------------------------------------------------------
STATE5="${STATE_DIR}/state5.json"
write_priority_state "$STATE5"
MAX_LOG="${TMP_ROOT}/max5.log"
: >"$MAX_LOG"
WORKER5="${TMP_ROOT}/worker5.sh"
cat >"$WORKER5" <<EOF
#!/usr/bin/env bash
set -euo pipefail
echo "\${LEXWEIR_TASK_KIND}:\${LEXWEIR_TASK_NUMBER}" >>"${MAX_LOG}"
"${STUB_BIN}/mutate-state" "${STATE5}" "\${LEXWEIR_TASK_KIND}" "\${LEXWEIR_TASK_NUMBER}"
EOF
chmod +x "$WORKER5"

OUT5="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE5" \
    bash scripts/agent/run_worker_queue.sh --max-issues 2 --lock-dir "${TMP_ROOT}/queue5.lock" --worker-cmd "$WORKER5"
)"
if ! grep -Fq "COMPLETED=2 FAILED=0 HALT_REASON=max_issues" <<<"$OUT5"; then
  echo "[FAIL] Case 5b expected COMPLETED=2 FAILED=0 HALT_REASON=max_issues, got:" >&2
  echo "$OUT5" >&2
  exit 1
fi
ACTUAL_5_SEQ="$(tr '\n' ',' <"$MAX_LOG")"
if [[ "$ACTUAL_5_SEQ" != "rework:18,rework:20," ]]; then
  echo "[FAIL] Case 5b expected rework:18,rework:20, got: '${ACTUAL_5_SEQ}'" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 5c: --lock-dir re-entry lock contention exits 5 cleanly without
#          invoking worker or removing existing lock dir
# ---------------------------------------------------------------------------
ACTIVE_LOCK="${TMP_ROOT}/active-run.lock"
mkdir -p "$ACTIVE_LOCK"
LOCK_WORKER_LOG="${TMP_ROOT}/lock-worker.log"
: >"$LOCK_WORKER_LOG"

set +e
OUT_LOCK="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" \
    bash scripts/agent/run_worker_queue.sh --lock-dir "$ACTIVE_LOCK" --worker-cmd "echo RAN >> '${LOCK_WORKER_LOG}'" 2>&1
)"
RC_LOCK=$?
set -e

if [[ "$RC_LOCK" -ne 5 ]]; then
  echo "[FAIL] Case 5c expected exit 5 on lock contention, got rc=${RC_LOCK} out=${OUT_LOCK}" >&2
  exit 1
fi
if [[ -s "$LOCK_WORKER_LOG" ]]; then
  echo "[FAIL] Case 5c invoked worker despite lock contention!" >&2
  exit 1
fi
if [[ ! -d "$ACTIVE_LOCK" ]]; then
  echo "[FAIL] Case 5c deleted pre-existing active lock directory!" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 5d: SIGTERM during active drain removes --lock-dir cleanly & exits 143
# ---------------------------------------------------------------------------
STATE_TERM="${STATE_DIR}/state_term.json"
write_priority_state "$STATE_TERM"
TERM_LOCK="${TMP_ROOT}/sigterm-run.lock"
TERM_READY="${TMP_ROOT}/sigterm-worker.ready"
TERM_WORKER_PID_FILE="${TMP_ROOT}/sigterm-worker.pid"
TERM_WORKER="${TMP_ROOT}/worker_term.sh"
cat >"$TERM_WORKER" <<EOF
#!/usr/bin/env bash
set -euo pipefail
printf '%s\n' "\$\$" >"${TERM_WORKER_PID_FILE}"
touch "${TERM_READY}"
exec sleep 30
EOF
chmod +x "$TERM_WORKER"

(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE_TERM" \
    exec bash scripts/agent/run_worker_queue.sh --lock-dir "$TERM_LOCK" --worker-cmd "$TERM_WORKER"
) >"${TMP_ROOT}/sigterm.out" 2>&1 &
QUEUE_TERM_PID=$!

TERM_WAITED=0
while [[ ! -f "$TERM_READY" || ! -d "$TERM_LOCK" ]]; do
  if ! kill -0 "$QUEUE_TERM_PID" 2>/dev/null; then
    echo "[FAIL] Case 5d queue process exited prematurely before worker became ready. Output:" >&2
    cat "${TMP_ROOT}/sigterm.out" >&2
    exit 1
  fi
  if [[ "$TERM_WAITED" -ge 100 ]]; then
    kill -KILL "$QUEUE_TERM_PID" 2>/dev/null || true
    echo "[FAIL] Case 5d timed out waiting for worker startup & lock creation." >&2
    exit 1
  fi
  sleep 0.05
  TERM_WAITED=$((TERM_WAITED + 1))
done

kill -TERM "$QUEUE_TERM_PID"
set +e
wait "$QUEUE_TERM_PID"
RC_TERM=$?
set -e

if [[ "$RC_TERM" -ne 143 ]]; then
  echo "[FAIL] Case 5d expected exit 143 on SIGTERM, got rc=${RC_TERM}. Output:" >&2
  cat "${TMP_ROOT}/sigterm.out" >&2
  exit 1
fi
if [[ -e "$TERM_LOCK" ]]; then
  echo "[FAIL] Case 5d left lock directory behind after SIGTERM: ${TERM_LOCK}" >&2
  exit 1
fi
TERM_WORKER_PID="$(cat "$TERM_WORKER_PID_FILE" 2>/dev/null || true)"
if [[ -z "$TERM_WORKER_PID" ]]; then
  echo "[FAIL] Case 5d missing recorded worker PID." >&2
  exit 1
fi
if kill -0 "$TERM_WORKER_PID" 2>/dev/null; then
  echo "[FAIL] Case 5d left active worker process ${TERM_WORKER_PID} running after SIGTERM lock release!" >&2
  exit 1
fi

echo "[PASS] run_worker_queue_test.sh verified priority ordering, fenced-blocker filtering, gh stderr isolation, unlimited drain, 3-failure circuit breaker reset/trip, stuck-issue anti-loop guard, --peek/--exclude/--no-rework/--dry-run/--max-issues, --lock-dir contention, and SIGTERM lock cleanup."
