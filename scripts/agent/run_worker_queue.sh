#!/usr/bin/env bash
set -euo pipefail

# Deterministic zero-context-per-task worker queue dispatcher for LexWeir.
# Supports interactive Skill orchestration (--peek) and unattended terminal/cron
# draining (--worker-cmd / LEXWEIR_WORKER_CMD).
#
# Priority order:
#   1. Open non-draft PRs labeled `changes-requested` (ascending PR number), unless --no-rework.
#   2. Lowest-numbered unblocked open `ready` Issue (matching claim_issue.sh blocker rules).
#
# Exit codes:
#   0  - Queue drained cleanly, --max-issues cap reached, --peek, or --dry-run completed.
#   1  - Missing required CLI tool or unexpected runtime error.
#   2  - Invalid CLI arguments or missing --worker-cmd in drain mode.
#   3  - Fail-closed GitHub API / JSON parsing error during queue inspection.
#   4  - Consecutive failure circuit breaker tripped.
#   5  - Another drain run is already active (--lock-dir contention).

PEEK=0
DRY_RUN=0
NO_REWORK=0
MAX_ISSUES=0
MAX_CONSECUTIVE_FAILURES=3
WORKER_CMD="${LEXWEIR_WORKER_CMD:-}"
LOCK_DIR="/tmp/lexweir-worker-queue.lock"
EXCLUDE_REWORK_CSV=""
EXCLUDE_ISSUE_CSV=""

usage() {
  cat <<'EOF'
Usage: run_worker_queue.sh [options]

Options:
  --peek                          Read-only single-step inspection (no lock, zero mutations)
  --dry-run                       Print next task to dispatch without invoking --worker-cmd
  --exclude-rework <csv>          Comma-separated PR numbers to skip
  --exclude-issue <csv>           Comma-separated Issue numbers to skip
  --no-rework                     Skip changes-requested PRs; only consider ready Issues
  --max-issues <n>                Max succeeded tasks to process (default: 0 = unlimited)
  --max-consecutive-failures <n>  Consecutive failure circuit breaker threshold (default: 3)
  --worker-cmd <cmd>              Command executed via `bash -c "$cmd"` per task (or env LEXWEIR_WORKER_CMD)
  --lock-dir <path>               Atomic mkdir lock directory (default: /tmp/lexweir-worker-queue.lock)
  -h, --help                      Show this help message
EOF
}

append_csv() {
  local current="$1"
  local addition="$2"
  if [[ -z "$addition" ]]; then
    printf '%s' "$current"
  elif [[ -z "$current" ]]; then
    printf '%s' "$addition"
  else
    printf '%s,%s' "$current" "$addition"
  fi
}

validate_csv_numbers() {
  local flag="$1"
  local csv="$2"
  [[ -z "$csv" ]] && return 0
  local IFS=','
  local token=""
  for token in $csv; do
    token="${token//[[:space:]]/}"
    [[ -z "$token" ]] && continue
    if [[ ! "$token" =~ ^[0-9]+$ ]]; then
      echo "ERROR: ${flag} must contain comma-separated numeric IDs (got invalid token: '${token}')" >&2
      exit 2
    fi
  done
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --peek)
      PEEK=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --no-rework)
      NO_REWORK=1
      shift
      ;;
    --exclude-rework)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --exclude-rework requires a value." >&2
        exit 2
      fi
      EXCLUDE_REWORK_CSV="$(append_csv "$EXCLUDE_REWORK_CSV" "$2")"
      shift 2
      ;;
    --exclude-issue)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --exclude-issue requires a value." >&2
        exit 2
      fi
      EXCLUDE_ISSUE_CSV="$(append_csv "$EXCLUDE_ISSUE_CSV" "$2")"
      shift 2
      ;;
    --max-issues)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --max-issues requires a value." >&2
        exit 2
      fi
      MAX_ISSUES="$2"
      shift 2
      ;;
    --max-consecutive-failures)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --max-consecutive-failures requires a value." >&2
        exit 2
      fi
      MAX_CONSECUTIVE_FAILURES="$2"
      shift 2
      ;;
    --worker-cmd)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --worker-cmd requires a value." >&2
        exit 2
      fi
      WORKER_CMD="$2"
      shift 2
      ;;
    --lock-dir)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --lock-dir requires a value." >&2
        exit 2
      fi
      LOCK_DIR="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

validate_csv_numbers "--exclude-rework" "$EXCLUDE_REWORK_CSV"
validate_csv_numbers "--exclude-issue" "$EXCLUDE_ISSUE_CSV"

if [[ ! "$MAX_ISSUES" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --max-issues must be a non-negative integer (got: $MAX_ISSUES)" >&2
  exit 2
fi

if [[ ! "$MAX_CONSECUTIVE_FAILURES" =~ ^[0-9]+$ || "$MAX_CONSECUTIVE_FAILURES" -lt 1 ]]; then
  echo "ERROR: --max-consecutive-failures must be a positive integer >= 1 (got: $MAX_CONSECUTIVE_FAILURES)" >&2
  exit 2
fi

if [[ -z "$LOCK_DIR" ]]; then
  echo "ERROR: --lock-dir must be non-empty." >&2
  exit 2
fi

if [[ "$PEEK" -eq 0 && "$DRY_RUN" -eq 0 && -z "$WORKER_CMD" ]]; then
  echo "ERROR: --worker-cmd (or LEXWEIR_WORKER_CMD) is required unless --peek or --dry-run is set." >&2
  exit 2
fi

for cmd in gh git python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

REPO_ROOT="$(git rev-parse --show-toplevel)"
cd "$REPO_ROOT"

GH_ERR_FILE="$(mktemp /tmp/lexweir-worker-queue-gh.err.XXXXXX)"
LOCK_ACQUIRED=0
CLEANED_UP=0
ACTIVE_WORKER_PID=""

cleanup() {
  if [[ "$CLEANED_UP" -eq 1 ]]; then
    return 0
  fi
  CLEANED_UP=1
  rm -f "$GH_ERR_FILE" 2>/dev/null || true
  if [[ "$LOCK_ACQUIRED" -eq 1 ]]; then
    rm -f "${LOCK_DIR}/pid" 2>/dev/null || true
    rmdir "$LOCK_DIR" 2>/dev/null || true
    LOCK_ACQUIRED=0
  fi
}

handle_signal() {
  local sig_rc="$1"
  trap '' INT TERM
  if [[ -n "$ACTIVE_WORKER_PID" ]]; then
    kill -TERM "$ACTIVE_WORKER_PID" 2>/dev/null || true
    wait "$ACTIVE_WORKER_PID" 2>/dev/null || true
    ACTIVE_WORKER_PID=""
  fi
  cleanup
  exit "$sig_rc"
}

trap cleanup EXIT
trap 'handle_signal 130' INT
trap 'handle_signal 143' TERM

# Strictly isolate gh stderr into $GH_ERR_FILE (never merge 2>&1 into JSON stdout).
GH_LAST_OUT=""
run_gh_json() {
  : >"$GH_ERR_FILE"
  if ! GH_LAST_OUT="$(gh "$@" </dev/null 2>"$GH_ERR_FILE")"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "ERROR: gh $* failed (fail-closed): ${gh_err:-$GH_LAST_OUT}" >&2
    return 3
  fi
  return 0
}

# Populates NEXT_* and QUEUE_EMPTY / ALL_BLOCKED globals for the next eligible task.
QUEUE_EMPTY=1
ALL_BLOCKED=0
NEXT_KIND=""
NEXT_NUMBER=""
NEXT_TITLE=""
NEXT_BRANCH=""
NEXT_BASE=""

select_next_task() {
  local excl_rework="$1"
  local excl_issue="$2"

  QUEUE_EMPTY=1
  ALL_BLOCKED=0
  NEXT_KIND=""
  NEXT_NUMBER=""
  NEXT_TITLE=""
  NEXT_BRANCH=""
  NEXT_BASE=""

  local prs_json="[]"
  local issues_json="[]"
  local open_issues_json="[]"

  if [[ "$NO_REWORK" -eq 0 ]]; then
    run_gh_json pr list --state open --label changes-requested --limit 50 --json number,title,isDraft,headRefName,baseRefName || return $?
    prs_json="$GH_LAST_OUT"
  fi

  # Evaluate rework PRs first; only fetch issues if no eligible rework PR exists.
  local parsed=""
  local parse_rc=0
  if [[ "$NO_REWORK" -eq 0 ]]; then
    set +e
    parsed="$(PRS_JSON="$prs_json" python3 - "$excl_rework" <<'PY'
import json, os, sys

sep = "\x1f"
excl = {int(x.strip()) for x in sys.argv[1].split(",") if x.strip()}
try:
    prs = json.loads(os.environ["PRS_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr list (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(prs, list):
    print("ERROR: Expected JSON list from gh pr list (fail-closed).", file=sys.stderr)
    sys.exit(3)

candidates = []
for pr in prs:
    if not isinstance(pr, dict) or "number" not in pr:
        continue
    if pr.get("isDraft"):
        continue
    num = int(pr["number"])
    if num in excl:
        continue
    candidates.append(pr)

candidates.sort(key=lambda item: int(item["number"]))
if not candidates:
    print("NO_REWORK")
    sys.exit(0)

picked = candidates[0]
num = int(picked["number"])
title = (
    (picked.get("title") or "")
    .strip()
    .replace("\x1f", " ")
    .replace("\t", " ")
    .replace("\r", " ")
    .replace("\n", " ")
)
branch = (picked.get("headRefName") or "").strip().replace("\x1f", "")
base = (picked.get("baseRefName") or "").strip().replace("\x1f", "")
print(f"NEXT{sep}rework{sep}{num}{sep}{branch}{sep}{base}{sep}{title}")
PY
    )"
    parse_rc=$?
    set -e
    if [[ "$parse_rc" -ne 0 ]]; then
      return "$parse_rc"
    fi

    local rec_type="" f1="" f2="" f3="" f4="" f5=""
    while IFS=$'\x1f' read -r -u 3 rec_type f1 f2 f3 f4 f5; do
      if [[ "$rec_type" == "NEXT" ]]; then
        QUEUE_EMPTY=0
        NEXT_KIND="$f1"
        NEXT_NUMBER="$f2"
        NEXT_BRANCH="$f3"
        NEXT_BASE="$f4"
        NEXT_TITLE="$f5"
        return 0
      fi
    done 3<<< "$parsed"
  fi

  run_gh_json issue list --label ready --state open --limit 50 --json number,title,state,labels,body || return $?
  issues_json="$GH_LAST_OUT"

  run_gh_json issue list --state open --limit 200 --json number || return $?
  open_issues_json="$GH_LAST_OUT"

  set +e
  parsed="$(ISSUES_JSON="$issues_json" OPEN_ISSUES_JSON="$open_issues_json" python3 - "$excl_issue" <<'PY'
import json, os, re, subprocess, sys

sep = "\x1f"
excl = {int(x.strip()) for x in sys.argv[1].split(",") if x.strip()}

try:
    issues = json.loads(os.environ["ISSUES_JSON"])
    open_list = json.loads(os.environ["OPEN_ISSUES_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh issue list (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(issues, list) or not isinstance(open_list, list):
    print("ERROR: Expected JSON lists from gh issue list (fail-closed).", file=sys.stderr)
    sys.exit(3)

blocker_keyword_re = re.compile(r"(?:depends\s+on|blocked\s+by|前置依赖)", re.IGNORECASE)
issue_ref_re = re.compile(r"#(\d+)")


def get_label_names(issue):
    return {
        (lbl.get("name") or "").strip().lower()
        for lbl in (issue.get("labels") or [])
        if isinstance(lbl, dict)
    }


def strip_fenced_code_blocks(text):
    out = []
    fence_char = None
    fence_len = 0
    for line in text.splitlines():
        stripped = line.lstrip(" \t")
        if fence_char is None:
            m = re.match(r"^(\x60{3,}|~{3,})", stripped)
            if m:
                fence_char = m.group(1)[0]
                fence_len = len(m.group(1))
                continue
            out.append(line)
        else:
            if re.match(rf"^{re.escape(fence_char)}{{{fence_len},}}[ \t]*$", stripped):
                fence_char = None
                fence_len = 0
    return "\n".join(out)


def extract_blocker_nums(issue):
    self_num = int(issue["number"])
    body = strip_fenced_code_blocks(issue.get("body") or "")
    deps = []
    seen = set()
    for line in body.splitlines():
        m = blocker_keyword_re.search(line)
        if not m:
            continue
        suffix = line[m.end():]
        for ref_m in issue_ref_re.finditer(suffix):
            dep = int(ref_m.group(1))
            if dep != self_num and dep not in seen:
                seen.add(dep)
                deps.append(dep)
    return deps


open_nums = {int(item["number"]) for item in open_list if isinstance(item, dict) and "number" in item}
open_list_truncated = len(open_list) >= 200
view_cache = {}


def is_issue_open(dep_num):
    if dep_num in open_nums:
        return True
    if not open_list_truncated:
        return False
    if dep_num not in view_cache:
        proc = subprocess.run(
            ["gh", "issue", "view", str(dep_num), "--json", "state"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        )
        if proc.returncode != 0:
            # Fail closed if dependency status cannot be verified
            view_cache[dep_num] = True
        else:
            try:
                st = (json.loads(proc.stdout).get("state") or "").upper()
                view_cache[dep_num] = st == "OPEN"
            except Exception:
                view_cache[dep_num] = True
    return view_cache[dep_num]


issues.sort(key=lambda item: int(item["number"]))
selected = None
skipped_notes = []

for candidate in issues:
    if not isinstance(candidate, dict) or "number" not in candidate:
        continue
    cand_num = int(candidate["number"])
    if cand_num in excl:
        continue
    labels = get_label_names(candidate)
    if "in-progress" in labels:
        continue
    deps = extract_blocker_nums(candidate)
    open_deps = [d for d in deps if is_issue_open(d)]
    if open_deps:
        dep_str = ",".join(f"#{d}" for d in open_deps)
        skipped_notes.append(f"SKIPPED_BLOCKED=#{cand_num} (waiting on {dep_str})")
        continue
    selected = candidate
    break

for note in skipped_notes:
    print(f"NOTE{sep}{note}")

if selected is None:
    if skipped_notes:
        print("ALL_BLOCKED")
    else:
        print("EMPTY")
    sys.exit(0)

num = int(selected["number"])
title = (
    (selected.get("title") or "")
    .strip()
    .replace("\x1f", " ")
    .replace("\t", " ")
    .replace("\r", " ")
    .replace("\n", " ")
)
print(f"NEXT{sep}issue{sep}{num}{sep}{sep}{sep}{title}")
PY
  )"
  parse_rc=$?
  set -e
  if [[ "$parse_rc" -ne 0 ]]; then
    return "$parse_rc"
  fi

  local rec_type="" f1="" f2="" f3="" f4="" f5=""
  while IFS=$'\x1f' read -r -u 3 rec_type f1 f2 f3 f4 f5; do
    case "$rec_type" in
      NOTE)
        if [[ "$PEEK" -eq 0 ]]; then
          echo "$f1"
        fi
        ;;
      EMPTY)
        QUEUE_EMPTY=1
        ;;
      ALL_BLOCKED)
        QUEUE_EMPTY=1
        ALL_BLOCKED=1
        ;;
      NEXT)
        QUEUE_EMPTY=0
        NEXT_KIND="$f1"
        NEXT_NUMBER="$f2"
        NEXT_BRANCH="$f3"
        NEXT_BASE="$f4"
        NEXT_TITLE="$f5"
        ;;
    esac
  done 3<<< "$parsed"
  return 0
}

# Verify that a ready issue did NOT remain untouched (OPEN + ready + not in-progress)
# after a worker exited 0. Returns 0 if healthy, 1 if stuck/unverifiable.
verify_issue_progressed() {
  local issue_num="$1"
  local view_rc=0
  set +e
  run_gh_json issue view "$issue_num" --json state,labels
  view_rc=$?
  set -e
  if [[ "$view_rc" -ne 0 ]]; then
    echo "WARNING: Post-worker check failed to query issue #${issue_num}; treating as stuck/failed." >&2
    return 1
  fi

  local check_rc=0
  set +e
  ISSUE_JSON="$GH_LAST_OUT" python3 - "$issue_num" <<'PY'
import json, os, sys

num = sys.argv[1]
try:
    issue = json.loads(os.environ["ISSUE_JSON"])
except Exception as exc:
    print(f"WARNING: Invalid JSON from post-worker gh issue view #{num}: {exc}", file=sys.stderr)
    sys.exit(1)

state = (issue.get("state") or "").upper()
labels = {
    (lbl.get("name") or "").strip().lower()
    for lbl in (issue.get("labels") or [])
    if isinstance(lbl, dict)
}

if state == "OPEN" and "ready" in labels and "in-progress" not in labels:
    print(
        f"WARNING: Issue #{num} is still OPEN with label 'ready' (and without 'in-progress') after worker exited 0; treating as stuck failure.",
        file=sys.stderr,
    )
    sys.exit(1)
sys.exit(0)
PY
  check_rc=$?
  set -e
  return "$check_rc"
}

print_peek_result() {
  if [[ "$QUEUE_EMPTY" -eq 1 ]]; then
    echo "QUEUE_EMPTY=1"
    if [[ "$ALL_BLOCKED" -eq 1 ]]; then
      echo "ALL_BLOCKED=1"
    fi
  else
    echo "QUEUE_EMPTY=0"
    echo "NEXT_KIND=${NEXT_KIND}"
    echo "NEXT_NUMBER=${NEXT_NUMBER}"
    echo "NEXT_TITLE=${NEXT_TITLE}"
    echo "NEXT_BRANCH=${NEXT_BRANCH}"
    echo "NEXT_BASE=${NEXT_BASE}"
  fi
}

# Read-only --peek mode: no lock, zero mutations.
if [[ "$PEEK" -eq 1 ]]; then
  select_next_task "$EXCLUDE_REWORK_CSV" "$EXCLUDE_ISSUE_CSV"
  print_peek_result
  exit 0
fi

# Read-only --dry-run mode: no lock, zero mutations, never invokes --worker-cmd.
if [[ "$DRY_RUN" -eq 1 ]]; then
  select_next_task "$EXCLUDE_REWORK_CSV" "$EXCLUDE_ISSUE_CSV"
  echo "DRY_RUN=1"
  print_peek_result
  exit 0
fi

# Acquire atomic re-entry lock directory for drain mode.
mkdir -p "$(dirname "$LOCK_DIR")"
if ! mkdir "$LOCK_DIR" 2>/dev/null; then
  echo "ERROR: Worker queue lock already held at '${LOCK_DIR}' (another drain run is active)." >&2
  exit 5
fi
LOCK_ACQUIRED=1
printf '%s\n' "$$" >"${LOCK_DIR}/pid" 2>/dev/null || true

COMPLETED_COUNT=0
FAILED_COUNT=0
CONSECUTIVE_FAILURES=0
HALT_REASON="queue_empty"

ATTEMPTED_REWORK_CSV="$EXCLUDE_REWORK_CSV"
ATTEMPTED_ISSUE_CSV="$EXCLUDE_ISSUE_CSV"

while true; do
  if [[ "$MAX_ISSUES" -gt 0 && "$COMPLETED_COUNT" -ge "$MAX_ISSUES" ]]; then
    HALT_REASON="max_issues"
    break
  fi

  select_next_task "$ATTEMPTED_REWORK_CSV" "$ATTEMPTED_ISSUE_CSV"
  if [[ "$QUEUE_EMPTY" -eq 1 ]]; then
    HALT_REASON="queue_empty"
    break
  fi

  # Anti-infinite-loop: record this task as attempted before executing worker so it
  # can never be dispatched twice in the same run.
  if [[ "$NEXT_KIND" == "rework" ]]; then
    ATTEMPTED_REWORK_CSV="$(append_csv "$ATTEMPTED_REWORK_CSV" "$NEXT_NUMBER")"
  else
    ATTEMPTED_ISSUE_CSV="$(append_csv "$ATTEMPTED_ISSUE_CSV" "$NEXT_NUMBER")"
  fi

  echo "DISPATCH kind=${NEXT_KIND} number=${NEXT_NUMBER} title=${NEXT_TITLE}"

  set +e
  LEXWEIR_TASK_KIND="$NEXT_KIND" \
  LEXWEIR_TASK_NUMBER="$NEXT_NUMBER" \
  LEXWEIR_TASK_TITLE="$NEXT_TITLE" \
  LEXWEIR_TASK_BRANCH="$NEXT_BRANCH" \
  LEXWEIR_REPO_ROOT="$REPO_ROOT" \
    bash -c "$WORKER_CMD" </dev/null &
  ACTIVE_WORKER_PID=$!
  wait "$ACTIVE_WORKER_PID"
  WORKER_RC=$?
  ACTIVE_WORKER_PID=""
  set -e

  TASK_OK=1
  if [[ "$WORKER_RC" -ne 0 ]]; then
    TASK_OK=0
    echo "TASK_FAILED kind=${NEXT_KIND} number=${NEXT_NUMBER} reason=worker_exit_${WORKER_RC}" >&2
  elif [[ "$NEXT_KIND" == "issue" ]]; then
    if ! verify_issue_progressed "$NEXT_NUMBER"; then
      TASK_OK=0
      echo "TASK_FAILED kind=${NEXT_KIND} number=${NEXT_NUMBER} reason=stuck_issue" >&2
    fi
  fi

  if [[ "$TASK_OK" -eq 1 ]]; then
    CONSECUTIVE_FAILURES=0
    COMPLETED_COUNT=$((COMPLETED_COUNT + 1))
    echo "TASK_SUCCEEDED kind=${NEXT_KIND} number=${NEXT_NUMBER} completed=${COMPLETED_COUNT}"
    if [[ "$MAX_ISSUES" -gt 0 && "$COMPLETED_COUNT" -ge "$MAX_ISSUES" ]]; then
      HALT_REASON="max_issues"
      break
    fi
  else
    FAILED_COUNT=$((FAILED_COUNT + 1))
    CONSECUTIVE_FAILURES=$((CONSECUTIVE_FAILURES + 1))
    if [[ "$CONSECUTIVE_FAILURES" -ge "$MAX_CONSECUTIVE_FAILURES" ]]; then
      HALT_REASON="circuit_breaker"
      echo "CIRCUIT_BREAKER: Halting queue drain after ${CONSECUTIVE_FAILURES} consecutive failures (threshold=${MAX_CONSECUTIVE_FAILURES})." >&2
      break
    fi
  fi
done

echo "COMPLETED=${COMPLETED_COUNT} FAILED=${FAILED_COUNT} HALT_REASON=${HALT_REASON}"
if [[ "$HALT_REASON" == "circuit_breaker" ]]; then
  exit 4
fi
exit 0
