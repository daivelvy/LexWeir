#!/usr/bin/env bash
set -euo pipefail

# Controlled serial Merge Train for LexWeir low-risk (`p2`) Pull Requests.
#
# Enforces 5 fail-closed admission gates before serial SHA-locked merging via
# scripts/agent/merge_pr.sh, re-verifies subsequent candidates on a temporary
# detached merged tree against the newly advanced origin/<baseRefName>, and
# automatically demotes conflicting / guard-failing / Stop-Line-hitting PRs
# back to `changes-requested` (or `stop-line-hit` + `needs-human-review`) with
# Chinese diagnostic comments without halting subsequent conflict-free PRs.
#
# Usage:
#   bash scripts/agent/merge_train.sh [--pr <num>] [--max-merges <n>]
#                                     [--method squash|merge|rebase]
#                                     [--lock-dir <path>] [--min-tests <n>]
#                                     [--always-verify-merged-tree] [--dry-run]
#
# Exit codes:
#   0 - Train completed cleanly (including skips and conflict/guard/Stop-Line demotions)
#       or --dry-run completed.
#   1 - Missing required CLI tool/trusted asset or unexpected merge_pr.sh execution failure.
#   2 - Invalid CLI arguments.
#   3 - Fail-closed GitHub API / JSON parsing error.
#   5 - Concurrent Merge Train contention (--lock-dir already held).

TARGET_PR=""
TARGET_PR_SET=0
MAX_MERGES=0
METHOD="squash"
LOCK_DIR="/tmp/lexweir-merge-train.lock"
MIN_TESTS=12
ALWAYS_VERIFY_MERGED_TREE=0
DRY_RUN=0

usage() {
  cat <<'EOF'
Usage: merge_train.sh [options]

Options:
  --pr <num>                    Evaluate/process only a single PR number
  --max-merges <n>              Max PRs to merge in this run (default: 0 = unlimited)
  --method <squash|merge|rebase> Merge strategy passed to merge_pr.sh (default: squash)
  --lock-dir <path>             Atomic mkdir lock directory (default: /tmp/lexweir-merge-train.lock)
  --min-tests <n>               Minimum discovered CTest suites for merged-tree verification (default: 12)
  --always-verify-merged-tree   Always run merged-tree guards/CTest even for the first merged PR
  --dry-run                     Read-only preview: no lock, no git fetch/worktree, no label/comment/merge
  -h, --help                    Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pr)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --pr requires a numeric PR number." >&2
        exit 2
      fi
      TARGET_PR="$2"
      TARGET_PR_SET=1
      shift 2
      ;;
    --max-merges)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --max-merges requires a value." >&2
        exit 2
      fi
      MAX_MERGES="$2"
      shift 2
      ;;
    --method)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --method requires a value." >&2
        exit 2
      fi
      METHOD="$2"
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
    --min-tests)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --min-tests requires a value." >&2
        exit 2
      fi
      MIN_TESTS="$2"
      shift 2
      ;;
    --always-verify-merged-tree)
      ALWAYS_VERIFY_MERGED_TREE=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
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

if [[ "$TARGET_PR_SET" -eq 1 && ! "$TARGET_PR" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --pr must be numeric (got: '${TARGET_PR}')" >&2
  exit 2
fi

if [[ ! "$MAX_MERGES" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --max-merges must be a non-negative integer (got: $MAX_MERGES)" >&2
  exit 2
fi

if [[ ! "$MIN_TESTS" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --min-tests must be a non-negative integer (got: $MIN_TESTS)" >&2
  exit 2
fi

case "$METHOD" in
  squash|merge|rebase)
    ;;
  *)
    echo "ERROR: --method must be one of squash, merge, rebase (got: $METHOD)" >&2
    exit 2
    ;;
esac

if [[ -z "$LOCK_DIR" ]]; then
  echo "ERROR: --lock-dir must be non-empty." >&2
  exit 2
fi

for cmd in gh git python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

if [[ "$DRY_RUN" -eq 0 ]]; then
  for cmd in cmake ctest; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
      echo "ERROR: Required command not found: $cmd" >&2
      exit 1
    fi
  done
fi

REPO_ROOT="$(git rev-parse --show-toplevel)"
STOP_LINES_FILE="${REPO_ROOT}/scripts/agent/stop_lines.json"
MERGE_PR_SCRIPT="${REPO_ROOT}/scripts/agent/merge_pr.sh"

if [[ ! -r "$STOP_LINES_FILE" ]]; then
  echo "ERROR: Trusted Stop-Line config not found or unreadable: $STOP_LINES_FILE" >&2
  exit 1
fi

if [[ "$DRY_RUN" -eq 0 && ! -r "$MERGE_PR_SCRIPT" ]]; then
  echo "ERROR: Required merge helper not found or unreadable: $MERGE_PR_SCRIPT" >&2
  exit 1
fi

cd "$REPO_ROOT"

GH_ERR_FILE="$(mktemp /tmp/lexweir-merge-train-gh.err.XXXXXX)"
CANDIDATES_META_JSON="$(mktemp /tmp/lexweir-merge-train-meta.XXXXXX)"
COMMENT_TMP_FILE=""
ACTIVE_WT=""
ACTIVE_WT_PARENT=""
ACTIVE_CHILD_PID=""
LOCK_ACQUIRED=0
CLEANED_UP=0

cleanup_wt() {
  local did_wt=0
  if [[ -n "$ACTIVE_WT" ]]; then
    did_wt=1
    if [[ -d "$ACTIVE_WT" ]]; then
      git -C "$REPO_ROOT" worktree remove --force "$ACTIVE_WT" </dev/null >/dev/null 2>&1 || true
    fi
    ACTIVE_WT=""
  fi
  if [[ -n "$ACTIVE_WT_PARENT" ]]; then
    did_wt=1
    rm -rf "$ACTIVE_WT_PARENT" 2>/dev/null || true
    ACTIVE_WT_PARENT=""
  fi
  if [[ "$did_wt" -eq 1 ]]; then
    git -C "$REPO_ROOT" worktree prune </dev/null >/dev/null 2>&1 || true
  fi
}

cleanup() {
  if [[ "$CLEANED_UP" -eq 1 ]]; then
    return 0
  fi
  CLEANED_UP=1
  cleanup_wt
  rm -f "$GH_ERR_FILE" "$CANDIDATES_META_JSON" 2>/dev/null || true
  if [[ -n "$COMMENT_TMP_FILE" ]]; then
    rm -f "$COMMENT_TMP_FILE" 2>/dev/null || true
    COMMENT_TMP_FILE=""
  fi
  if [[ "$LOCK_ACQUIRED" -eq 1 ]]; then
    rm -f "${LOCK_DIR}/pid" 2>/dev/null || true
    rmdir "$LOCK_DIR" 2>/dev/null || true
    LOCK_ACQUIRED=0
  fi
}

handle_signal() {
  local sig_rc="$1"
  trap '' INT TERM
  if [[ -n "$ACTIVE_CHILD_PID" ]]; then
    kill -TERM "$ACTIVE_CHILD_PID" 2>/dev/null || true
    wait "$ACTIVE_CHILD_PID" 2>/dev/null || true
    ACTIVE_CHILD_PID=""
  fi
  cleanup
  exit "$sig_rc"
}

trap cleanup EXIT
trap 'handle_signal 130' INT
trap 'handle_signal 143' TERM

# Acquire atomic re-entry lock directory ONLY in live mode (--dry-run never touches lock).
if [[ "$DRY_RUN" -eq 0 ]]; then
  mkdir -p "$(dirname "$LOCK_DIR")"
  if ! mkdir "$LOCK_DIR" 2>/dev/null; then
    echo "ERROR: Merge train lock already held at '${LOCK_DIR}' (another merge train is active)." >&2
    exit 5
  fi
  LOCK_ACQUIRED=1
  printf '%s\n' "$$" >"${LOCK_DIR}/pid" 2>/dev/null || true
fi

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

# Run a potentially long-lived command interruptibly so SIGTERM/SIGINT can
# terminate it promptly and release --lock-dir + temporary worktrees cleanly.
run_interruptible() {
  local rc=0
  "$@" </dev/null &
  ACTIVE_CHILD_PID=$!
  if wait "$ACTIVE_CHILD_PID"; then
    rc=0
  else
    rc=$?
  fi
  ACTIVE_CHILD_PID=""
  return "$rc"
}

post_pr_comment() {
  local pr_num="$1"
  local body_file="$2"
  : >"$GH_ERR_FILE"
  if ! gh pr comment "$pr_num" --body-file "$body_file" </dev/null >/dev/null 2>"$GH_ERR_FILE"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "WARNING: Failed to post merge-train diagnostic comment on PR #${pr_num}: ${gh_err}" >&2
    return 1
  fi
  return 0
}

add_pr_label() {
  local pr_num="$1"
  local label="$2"
  : >"$GH_ERR_FILE"
  if ! gh pr edit "$pr_num" --add-label "$label" </dev/null >/dev/null 2>"$GH_ERR_FILE"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "WARNING: Failed to add label '${label}' on PR #${pr_num}: ${gh_err}" >&2
    return 1
  fi
  return 0
}

remove_pr_label() {
  local pr_num="$1"
  local label="$2"
  gh pr edit "$pr_num" --remove-label "$label" </dev/null >/dev/null 2>&1 || true
}

demote_pr_changes_requested() {
  local pr_num="$1"
  local body_file="$2"
  post_pr_comment "$pr_num" "$body_file" || true
  add_pr_label "$pr_num" "changes-requested" || true
  remove_pr_label "$pr_num" "auto-reviewed:low-risk"
}

demote_pr_stop_line() {
  local pr_num="$1"
  local body_file="$2"
  post_pr_comment "$pr_num" "$body_file" || true
  add_pr_label "$pr_num" "stop-line-hit" || true
  add_pr_label "$pr_num" "needs-human-review" || true
  remove_pr_label "$pr_num" "auto-reviewed:low-risk"
}

GH_PR_FIELDS="number,title,state,isDraft,headRefOid,headRefName,baseRefName,labels,comments,files,statusCheckRollup,mergeable,mergeStateStatus"
if [[ -n "$TARGET_PR" ]]; then
  run_gh_json pr view "$TARGET_PR" --json "$GH_PR_FIELDS" || exit $?
  set +e
  PRS_JSON="$(GH_VIEW_RAW="$GH_LAST_OUT" python3 - <<'PY'
import json, os, sys
try:
    obj = json.loads(os.environ["GH_VIEW_RAW"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr view (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)
if not isinstance(obj, dict):
    print("ERROR: Expected JSON object from gh pr view (fail-closed).", file=sys.stderr)
    sys.exit(3)
print(json.dumps([obj]))
PY
  )"
  WRAP_RC=$?
  set -e
  if [[ "$WRAP_RC" -ne 0 ]]; then
    exit "$WRAP_RC"
  fi
else
  run_gh_json pr list --state open --limit 50 --json "$GH_PR_FIELDS" || exit $?
  PRS_JSON="$GH_LAST_OUT"
fi

# Evaluate Gates 1-4 (and read-only Gate 5 in --dry-run) in ascending PR number order.
set +e
EVAL_OUT="$(PRS_JSON="$PRS_JSON" python3 - "$STOP_LINES_FILE" "$CANDIDATES_META_JSON" "$REPO_ROOT" "$DRY_RUN" "$MAX_MERGES" <<'PY'
import json, os, re, subprocess, sys

stop_lines_file = sys.argv[1]
meta_out_path = sys.argv[2]
repo_root = sys.argv[3]
dry_run = sys.argv[4] == "1"
max_merges = int(sys.argv[5])
sep = "\x1f"

try:
    prs = json.loads(os.environ["PRS_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr query (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(prs, list):
    print("ERROR: Expected JSON list of PRs (fail-closed).", file=sys.stderr)
    sys.exit(3)

with open(stop_lines_file, encoding="utf-8") as fh:
    stop_cfg = json.load(fh)

path_rules = [(re.compile(r["pattern"]), r["reason"]) for r in stop_cfg.get("path_rules", [])]
patch_rules = [
    (re.compile(r["file_pattern"]), re.compile(r["changed_line_pattern"]), r["reason"])
    for r in stop_cfg.get("patch_rules", [])
]

FORBIDDEN_LABELS = (
    "stop-line-hit",
    "needs-human-review",
    "blocked:p0",
    "changes-requested",
    "ready-for-manual-qa",
)
SHA_RE = re.compile(r"^[0-9a-fA-F]{7,64}$")


def strip_fenced_code_blocks(text: str) -> str:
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
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
                fence_char = None
                fence_len = 0
    return "\n".join(out)


def summarize_ci(rollup):
    if not isinstance(rollup, list) or not rollup:
        return "none", "no checks"

    passed = 0
    failed = 0
    pending = 0
    cancelled = 0

    for item in rollup:
        if not isinstance(item, dict):
            failed += 1
            continue
        if "status" in item or "conclusion" in item:
            status = (item.get("status") or "").upper()
            conclusion = (item.get("conclusion") or "").upper()
            if status in ("IN_PROGRESS", "QUEUED", "PENDING", "WAITING", "REQUESTED") or (
                status != "COMPLETED" and not conclusion
            ):
                pending += 1
            elif status not in ("", "COMPLETED"):
                pending += 1
            elif conclusion in ("SUCCESS", "NEUTRAL", "SKIPPED"):
                passed += 1
            elif conclusion in ("CANCELLED", "TIMED_OUT"):
                cancelled += 1
            else:
                failed += 1
        else:
            state = (item.get("state") or "").upper()
            if state in ("PENDING", "EXPECTED"):
                pending += 1
            elif state == "SUCCESS":
                passed += 1
            else:
                failed += 1

    if failed > 0 or cancelled > 0:
        ci_status = "fail"
    elif pending > 0:
        ci_status = "pending"
    elif passed > 0:
        ci_status = "pass"
    else:
        ci_status = "none"

    summary = f"pass={passed},fail={failed},pending={pending},cancelled={cancelled}"
    return ci_status, summary


def sanitize_field(val: str) -> str:
    return (
        (val or "")
        .strip()
        .replace("\x1f", " ")
        .replace("\t", " ")
        .replace("\r", " ")
        .replace("\n", " ")
    )


def git_obj_exists(ref_spec: str) -> bool:
    proc = subprocess.run(
        ["git", "-C", repo_root, "rev-parse", "--verify", "--quiet", f"{ref_spec}^{{commit}}"],
        capture_output=True,
        text=True,
        stdin=subprocess.DEVNULL,
    )
    return proc.returncode == 0


def dry_run_stop_line_check(files, base_ref, sha):
    hits = []
    notes = []
    local_diff_ready = git_obj_exists(f"refs/remotes/origin/{base_ref}") and git_obj_exists(sha)
    for path in files:
        matched_path = False
        for pat, _reason in path_rules:
            if pat.search(path):
                hits.append(path)
                matched_path = True
                break
        if matched_path:
            continue
        for file_pat, line_pat, _reason in patch_rules:
            if not file_pat.search(path):
                continue
            if not local_diff_ready:
                notes.append("patch_rules_pending_fetch")
                break
            diff_proc = subprocess.run(
                ["git", "-C", repo_root, "diff", "--no-renames", f"refs/remotes/origin/{base_ref}...{sha}", "--", path],
                capture_output=True,
                text=True,
                stdin=subprocess.DEVNULL,
            )
            if diff_proc.returncode != 0:
                hits.append(path)
                break
            diff_lines = diff_proc.stdout.splitlines()
            if any(l.startswith("Binary files ") or l.startswith("GIT binary patch") for l in diff_lines):
                hits.append(path)
                break
            for line in diff_lines:
                if line.startswith("+++") or line.startswith("---"):
                    continue
                if not (line.startswith("+") or line.startswith("-")):
                    continue
                if line_pat.search(line[1:]):
                    hits.append(path)
                    break
            break
    return hits, sorted(set(notes))


meta_by_pr = {}
planned_count = 0

for pr in sorted(prs, key=lambda x: int(x["number"])):
    if not isinstance(pr, dict) or "number" not in pr:
        print("ERROR: Malformed PR entry in gh output (fail-closed).", file=sys.stderr)
        sys.exit(3)

    num = int(pr["number"])
    title = sanitize_field(pr.get("title") or "")
    sha = sanitize_field(pr.get("headRefOid") or "")
    head_ref = sanitize_field(pr.get("headRefName") or "")
    base_ref = sanitize_field(pr.get("baseRefName") or "main") or "main"

    raw_labels = pr.get("labels")
    raw_comments = pr.get("comments")
    raw_files = pr.get("files")
    if not isinstance(raw_labels, list) or not isinstance(raw_comments, list):
        print(f"ERROR: Missing or malformed labels/comments on PR #{num} (fail-closed).", file=sys.stderr)
        sys.exit(3)
    if raw_files is not None and not isinstance(raw_files, list):
        print(f"ERROR: Malformed files list on PR #{num} (fail-closed).", file=sys.stderr)
        sys.exit(3)

    state = (pr.get("state") or "").upper()
    if state != "OPEN":
        print(f"SKIP{sep}{num}{sep}{sha or 'none'}{sep}state:{state or 'unknown'}{sep}{title}")
        continue

    if pr.get("isDraft") is not False:
        print(f"SKIP{sep}{num}{sep}{sha or 'none'}{sep}draft{sep}{title}")
        continue

    if not SHA_RE.match(sha):
        print(f"SKIP{sep}{num}{sep}{sha or 'none'}{sep}invalid_head_sha{sep}{title}")
        continue

    label_names = {
        (lbl.get("name") if isinstance(lbl, dict) else str(lbl)).strip().lower()
        for lbl in raw_labels
        if (isinstance(lbl, dict) and lbl.get("name")) or isinstance(lbl, str)
    }

    forbidden_present = [lbl for lbl in FORBIDDEN_LABELS if lbl in label_names]
    if forbidden_present:
        print(f"SKIP{sep}{num}{sep}{sha}{sep}forbidden_label:{','.join(forbidden_present)}{sep}{title}")
        continue

    if "auto-reviewed:low-risk" not in label_names:
        print(f"SKIP{sep}{num}{sep}{sha}{sep}missing_low_risk_label{sep}{title}")
        continue

    ci_status, ci_summary = summarize_ci(pr.get("statusCheckRollup"))
    if ci_status != "pass":
        print(f"SKIP{sep}{num}{sep}{sha}{sep}ci_{ci_status}({ci_summary}){sep}{title}")
        continue

    nightly_re = re.compile(rf"<!--\s*lexweir-nightly-review:\s*{re.escape(sha)}\s*-->")
    dual_re = re.compile(rf"<!--\s*lexweir-dual-review:\s*{re.escape(sha)}\s*-->")
    has_nightly = False
    has_dual = False
    for comment in raw_comments:
        if not isinstance(comment, dict):
            continue
        body = strip_fenced_code_blocks(comment.get("body") or "")
        if nightly_re.search(body):
            has_nightly = True
        if dual_re.search(body):
            has_dual = True

    if not has_nightly and not has_dual:
        print(f"SKIP{sep}{num}{sep}{sha}{sep}missing_nightly_and_dual_review_markers{sep}{title}")
        continue
    if not has_nightly:
        print(f"SKIP{sep}{num}{sep}{sha}{sep}missing_nightly_review_marker{sep}{title}")
        continue
    if not has_dual:
        print(f"SKIP{sep}{num}{sep}{sha}{sep}missing_dual_review_marker{sep}{title}")
        continue

    files = [
        f.get("path", "")
        for f in (raw_files or [])
        if isinstance(f, dict) and f.get("path")
    ]
    meta_by_pr[str(num)] = {
        "files": files,
        "head_ref": head_ref,
        "base_ref": base_ref,
        "ci_summary": ci_summary,
    }

    note = "ok"
    if dry_run:
        sl_hits, sl_notes = dry_run_stop_line_check(files, base_ref, sha)
        if sl_hits:
            print(f"SKIP{sep}{num}{sep}{sha}{sep}stop_line_hit:{','.join(sl_hits)}{sep}{title}")
            continue
        if max_merges > 0 and planned_count >= max_merges:
            print(f"SKIP{sep}{num}{sep}{sha}{sep}max_merges_cap{sep}{title}")
            continue
        planned_count += 1
        if sl_notes:
            note = ",".join(sl_notes)

    print(f"CANDIDATE{sep}{num}{sep}{sha}{sep}{base_ref}{sep}{head_ref or 'none'}{sep}{note}{sep}{title}")

with open(meta_out_path, "w", encoding="utf-8") as fh:
    json.dump(meta_by_pr, fh, ensure_ascii=False)
PY
)"
EVAL_RC=$?
set -e

if [[ "$EVAL_RC" -ne 0 ]]; then
  exit "$EVAL_RC"
fi

# Dry-run mode: print evaluation & planned merge sequence with zero local/remote mutations.
if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1"
  PLANNED_PRS=()
  SKIPPED_DRY=0
  while IFS=$'\x1f' read -r -u 3 REC_TYPE F1 F2 F3 F4 F5 F6; do
    [[ -z "$REC_TYPE" ]] && continue
    case "$REC_TYPE" in
      SKIP)
        SKIPPED_DRY=$((SKIPPED_DRY + 1))
        echo "PR=#${F1} SHA=${F2} DECISION=SKIP REASON=${F3}"
        ;;
      CANDIDATE)
        PLANNED_PRS+=("$F1")
        echo "PR=#${F1} SHA=${F2} DECISION=PLAN_MERGE BASE=${F3} METHOD=${METHOD} NOTE=${F5}"
        ;;
    esac
  done 3<<< "$EVAL_OUT"

  if [[ "${#PLANNED_PRS[@]}" -gt 0 ]]; then
    PLANNED_CSV="$(IFS=,; echo "${PLANNED_PRS[*]}")"
    echo "PLANNED_MERGES=${PLANNED_CSV}"
  else
    echo "PLANNED_MERGES=none"
  fi
  echo "PLANNED_COUNT=${#PLANNED_PRS[@]} SKIPPED=${SKIPPED_DRY}"
  exit 0
fi

# Helper: live Gates 1-4 TOCTOU re-check against a fresh `gh pr view` right before processing/merging.
RECHECK_REASON=""
recheck_pr_live_gates() {
  local pr_num="$1"
  local expected_sha="$2"
  RECHECK_REASON=""
  run_gh_json pr view "$pr_num" --json number,state,isDraft,headRefOid,labels,comments,statusCheckRollup || return $?
  local rc=0
  if RECHECK_REASON="$(PR_JSON="$GH_LAST_OUT" python3 - "$pr_num" "$expected_sha" </dev/null <<'PY'
import json, os, re, sys

pr_num = sys.argv[1]
expected_sha = sys.argv[2]

try:
    pr = json.loads(os.environ["PR_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON during live re-check for PR #{pr_num} (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(pr, dict):
    print(f"ERROR: Expected JSON object during live re-check for PR #{pr_num} (fail-closed).", file=sys.stderr)
    sys.exit(3)

state = (pr.get("state") or "").upper()
if state != "OPEN":
    print(f"state:{state or 'unknown'}")
    sys.exit(10)

if pr.get("isDraft") is not False:
    print("draft")
    sys.exit(10)

actual_sha = (pr.get("headRefOid") or "").strip()
if actual_sha != expected_sha:
    print(f"sha_drifted:{actual_sha or 'empty'}")
    sys.exit(10)

raw_labels = pr.get("labels")
raw_comments = pr.get("comments")
if not isinstance(raw_labels, list) or not isinstance(raw_comments, list):
    print(f"ERROR: Malformed labels/comments during live re-check for PR #{pr_num} (fail-closed).", file=sys.stderr)
    sys.exit(3)

labels = {
    (lbl.get("name") if isinstance(lbl, dict) else str(lbl)).strip().lower()
    for lbl in raw_labels
    if (isinstance(lbl, dict) and lbl.get("name")) or isinstance(lbl, str)
}
forbidden = [
    lbl for lbl in (
        "stop-line-hit",
        "needs-human-review",
        "blocked:p0",
        "changes-requested",
        "ready-for-manual-qa",
    )
    if lbl in labels
]
if forbidden:
    print(f"forbidden_label:{','.join(forbidden)}")
    sys.exit(10)

if "auto-reviewed:low-risk" not in labels:
    print("missing_low_risk_label")
    sys.exit(10)

rollup = pr.get("statusCheckRollup")
if not isinstance(rollup, list) or not rollup:
    print("ci_none")
    sys.exit(10)

passed = failed = pending = cancelled = 0
for item in rollup:
    if not isinstance(item, dict):
        failed += 1
        continue
    if "status" in item or "conclusion" in item:
        status = (item.get("status") or "").upper()
        conclusion = (item.get("conclusion") or "").upper()
        if status in ("IN_PROGRESS", "QUEUED", "PENDING", "WAITING", "REQUESTED") or (
            status != "COMPLETED" and not conclusion
        ):
            pending += 1
        elif status not in ("", "COMPLETED"):
            pending += 1
        elif conclusion in ("SUCCESS", "NEUTRAL", "SKIPPED"):
            passed += 1
        elif conclusion in ("CANCELLED", "TIMED_OUT"):
            cancelled += 1
        else:
            failed += 1
    else:
        st = (item.get("state") or "").upper()
        if st in ("PENDING", "EXPECTED"):
            pending += 1
        elif st == "SUCCESS":
            passed += 1
        else:
            failed += 1

if failed > 0 or cancelled > 0:
    print("ci_fail")
    sys.exit(10)
if pending > 0:
    print("ci_pending")
    sys.exit(10)
if passed <= 0:
    print("ci_none")
    sys.exit(10)


def strip_fenced_code_blocks(text: str) -> str:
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
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
                fence_char = None
                fence_len = 0
    return "\n".join(out)


nightly_re = re.compile(rf"<!--\s*lexweir-nightly-review:\s*{re.escape(expected_sha)}\s*-->")
dual_re = re.compile(rf"<!--\s*lexweir-dual-review:\s*{re.escape(expected_sha)}\s*-->")
has_nightly = False
has_dual = False
for c in raw_comments:
    if not isinstance(c, dict):
        continue
    body = strip_fenced_code_blocks(c.get("body") or "")
    if nightly_re.search(body):
        has_nightly = True
    if dual_re.search(body):
        has_dual = True

if not has_nightly or not has_dual:
    print("missing_review_markers")
    sys.exit(10)

sys.exit(0)
PY
  )"; then
    rc=0
  else
    rc=$?
  fi
  return "$rc"
}

MERGED_COUNT=0
DEMOTED_CONFLICT_COUNT=0
DEMOTED_GUARD_COUNT=0
DEMOTED_STOP_LINE_COUNT=0
SKIPPED_COUNT=0
MERGE_FAILED_COUNT=0

while IFS=$'\x1f' read -r -u 3 REC_TYPE F1 F2 F3 F4 F5 F6; do
  [[ -z "$REC_TYPE" ]] && continue

  if [[ "$REC_TYPE" == "SKIP" ]]; then
    SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
    echo "PR=#${F1} SHA=${F2} ACTION=SKIPPED REASON=${F3}"
    continue
  fi

  if [[ "$REC_TYPE" != "CANDIDATE" ]]; then
    continue
  fi

  PR_NUM="$F1"
  HEAD_SHA="$F2"
  BASE_REF="$F3"

  if [[ "$MAX_MERGES" -gt 0 && "$MERGED_COUNT" -ge "$MAX_MERGES" ]]; then
    break
  fi

  # If prior PRs have already merged in this run, re-verify live GitHub gates
  # before spending time fetching/verifying this candidate (closes TOCTOU window).
  if [[ "$MERGED_COUNT" -ge 1 ]]; then
    set +e
    recheck_pr_live_gates "$PR_NUM" "$HEAD_SHA"
    RECHECK_RC=$?
    set -e
    if [[ "$RECHECK_RC" -eq 3 ]]; then
      exit 3
    elif [[ "$RECHECK_RC" -ne 0 ]]; then
      SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
      echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=SKIPPED REASON=live_recheck:${RECHECK_REASON}"
      continue
    fi
  fi

  # Step 1: Refresh origin/<baseRefName> and pull/<num>/head, and enforce strict SHA match.
  set +e
  BASE_FETCH_OUT="$(git -C "$REPO_ROOT" fetch origin "refs/heads/${BASE_REF}:refs/remotes/origin/${BASE_REF}" </dev/null 2>&1)"
  BASE_FETCH_RC=$?
  set -e
  if [[ "$BASE_FETCH_RC" -ne 0 ]]; then
    echo "WARNING: Failed to fetch base ref 'refs/heads/${BASE_REF}' for PR #${PR_NUM} (fail-closed): ${BASE_FETCH_OUT}" >&2
    SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=SKIPPED REASON=base_fetch_failed"
    continue
  fi
  BASE_SHA="$(git -C "$REPO_ROOT" rev-parse "refs/remotes/origin/${BASE_REF}" </dev/null 2>/dev/null || true)"

  set +e
  git -C "$REPO_ROOT" fetch origin "pull/${PR_NUM}/head" </dev/null >/dev/null 2>&1
  PR_FETCH_RC=$?
  FETCHED_SHA=""
  if [[ "$PR_FETCH_RC" -eq 0 ]]; then
    FETCHED_SHA="$(git -C "$REPO_ROOT" rev-parse FETCH_HEAD </dev/null 2>/dev/null || true)"
  fi
  set -e

  if [[ "$PR_FETCH_RC" -ne 0 || -z "$FETCHED_SHA" || "$FETCHED_SHA" != "$HEAD_SHA" ]]; then
    echo "WARNING: Strict SHA verification failed for PR #${PR_NUM} (expected=${HEAD_SHA}, fetched=${FETCHED_SHA:-<fetch failed rc=${PR_FETCH_RC}>}); refusing merge." >&2
    SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=SKIPPED REASON=sha_mismatch"
    continue
  fi

  # Step 2: Mount isolated temporary detached worktree at exact HEAD_SHA.
  ACTIVE_WT_PARENT="$(mktemp -d /tmp/lexweir-merge-train-wt.XXXXXX)"
  WT_DIR="${ACTIVE_WT_PARENT}/pr-${PR_NUM}"
  set +e
  WT_ADD_OUT="$(git -C "$REPO_ROOT" worktree add --detach "$WT_DIR" "$HEAD_SHA" </dev/null 2>&1)"
  WT_ADD_RC=$?
  set -e
  if [[ "$WT_ADD_RC" -ne 0 ]]; then
    echo "WARNING: Failed to create temporary detached worktree for PR #${PR_NUM} (${HEAD_SHA}): ${WT_ADD_OUT}" >&2
    cleanup_wt
    SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=SKIPPED REASON=worktree_add_failed"
    continue
  fi
  ACTIVE_WT="$WT_DIR"

  # Step 3 (Gate 5): Re-evaluate trusted REPO_ROOT/scripts/agent/stop_lines.json
  # against latest refs/remotes/origin/<baseRefName>...<headRefOid> (path_rules + patch_rules).
  STOP_LINE_REPORT="${ACTIVE_WT_PARENT}/stop-line-report.txt"
  set +e
  STOP_HITS_CSV="$(python3 - "$STOP_LINES_FILE" "$CANDIDATES_META_JSON" "$WT_DIR" "$BASE_REF" "$PR_NUM" "$HEAD_SHA" "$STOP_LINE_REPORT" </dev/null <<'PY'
import json, os, re, subprocess, sys

stop_lines_file, meta_path, wt_dir, base_ref, pr_num, sha, report_path = sys.argv[1:8]

with open(stop_lines_file, encoding="utf-8") as fh:
    cfg = json.load(fh)
with open(meta_path, encoding="utf-8") as fh:
    meta_by_pr = json.load(fh)

pr_files_from_gh = meta_by_pr.get(str(pr_num), {}).get("files", [])
path_rules = [(re.compile(r["pattern"]), r["reason"]) for r in cfg.get("path_rules", [])]
patch_rules = [
    (re.compile(r["file_pattern"]), re.compile(r["changed_line_pattern"]), r["reason"])
    for r in cfg.get("patch_rules", [])
]

diff_names_proc = subprocess.run(
    [
        "git", "-C", wt_dir, "-c", "core.quotepath=false",
        "diff", "--no-renames", "--name-only", "-z", f"refs/remotes/origin/{base_ref}...{sha}",
    ],
    capture_output=True,
    stdin=subprocess.DEVNULL,
)

hits = []
reasons = []

if diff_names_proc.returncode != 0:
    hits.append("<git-diff-unavailable>")
    reasons.append(
        (
            "<git-diff-unavailable>",
            f"无法计算 refs/remotes/origin/{base_ref}...{sha} 变更文件集（fail-closed）",
        )
    )
else:
    git_files = [
        item.decode("utf-8", errors="replace")
        for item in diff_names_proc.stdout.split(b"\0")
        if item
    ]
    all_files = list(dict.fromkeys(list(pr_files_from_gh) + git_files))
    for path in all_files:
        matched_path = False
        for pat, reason in path_rules:
            if pat.search(path):
                hits.append(path)
                reasons.append((path, reason))
                matched_path = True
                break
        if matched_path:
            continue

        for file_pat, line_pat, reason in patch_rules:
            if not file_pat.search(path):
                continue
            diff_proc = subprocess.run(
                ["git", "-C", wt_dir, "diff", "--no-renames", f"refs/remotes/origin/{base_ref}...{sha}", "--", path],
                capture_output=True,
                text=True,
                stdin=subprocess.DEVNULL,
            )
            if diff_proc.returncode != 0:
                hits.append(path)
                reasons.append((path, f"{reason} (diff unavailable, fail-closed)"))
                break
            diff_lines = diff_proc.stdout.splitlines()
            if any(l.startswith("Binary files ") or l.startswith("GIT binary patch") for l in diff_lines):
                hits.append(path)
                reasons.append((path, f"{reason} (binary diff uninspectable, fail-closed)"))
                break
            hit_patch = False
            for line in diff_lines:
                if line.startswith("+++") or line.startswith("---"):
                    continue
                if not (line.startswith("+") or line.startswith("-")):
                    continue
                if line_pat.search(line[1:]):
                    hit_patch = True
                    break
            if hit_patch:
                hits.append(path)
                reasons.append((path, reason))
                break

if hits:
    with open(report_path, "w", encoding="utf-8") as fh:
        for file_path, reason in reasons:
            fh.write(f"- `{file_path}`：{reason}\n")
    print(",".join(hits))
    sys.exit(20)

print("none")
sys.exit(0)
PY
  )"
  STOP_RC=$?
  set -e

  if [[ "$STOP_RC" -ne 0 ]]; then
    STOP_LINES_BULLETS=""
    if [[ -r "$STOP_LINE_REPORT" ]]; then
      STOP_LINES_BULLETS="$(cat "$STOP_LINE_REPORT")"
    else
      STOP_LINES_BULLETS="- 受信 Stop-Line 评估异常（fail-closed，rc=${STOP_RC}）"
    fi
    cleanup_wt

    COMMENT_TMP_FILE="$(mktemp /tmp/lexweir-merge-train-comment.XXXXXX)"
    {
      echo "<!-- lexweir-merge-train: stop-line ${HEAD_SHA} -->"
      echo ""
      echo "### 🛑 合入火车（Merge Train）拦截：命中 Maintainer Stop-Line"
      echo ""
      echo "在对提交 \`${HEAD_SHA}\` 与最新 \`origin/${BASE_REF}\`（\`${BASE_SHA}\`）基于受信 \`scripts/agent/stop_lines.json\` 复核时，检测到以下 Maintainer Stop-Line 命中："
      echo ""
      printf '%s\n' "$STOP_LINES_BULLETS"
      echo ""
      echo "按仓库安全红线，本 PR 已严禁自动合入：已自动补挂 \`stop-line-hit\` 与 \`needs-human-review\` 标签，并移除 \`auto-reviewed:low-risk\`，请 Maintainer 人工复核后执行 SHA 锁定合并。"
    } >"$COMMENT_TMP_FILE"
    demote_pr_stop_line "$PR_NUM" "$COMMENT_TMP_FILE"
    rm -f "$COMMENT_TMP_FILE"
    COMMENT_TMP_FILE=""

    DEMOTED_STOP_LINE_COUNT=$((DEMOTED_STOP_LINE_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=DEMOTED_STOP_LINE HITS=${STOP_HITS_CSV:-unknown}"
    continue
  fi

  # Step 4: Test-merge latest origin/<baseRefName> inside the isolated detached worktree.
  set +e
  MERGE_OUT="$(
    git -C "$WT_DIR" \
      -c user.name="LexWeir Merge Train" \
      -c user.email="merge-train@lexweir.local" \
      merge --no-commit --no-ff "refs/remotes/origin/${BASE_REF}" </dev/null 2>&1
  )"
  MERGE_RC=$?
  set -e

  if [[ "$MERGE_RC" -ne 0 ]]; then
    CONFLICT_FILES_RAW="$(git -C "$WT_DIR" -c core.quotepath=false diff --name-only --diff-filter=U </dev/null 2>/dev/null || true)"
    git -C "$WT_DIR" merge --abort </dev/null >/dev/null 2>&1 || true
    cleanup_wt

    CONFLICT_CSV="$(CONFLICT_FILES_RAW="$CONFLICT_FILES_RAW" python3 - </dev/null <<'PY'
import os
files = sorted({line.strip() for line in os.environ.get("CONFLICT_FILES_RAW", "").splitlines() if line.strip()})
print(",".join(files) if files else "unknown")
PY
    )"

    COMMENT_TMP_FILE="$(mktemp /tmp/lexweir-merge-train-comment.XXXXXX)"
    {
      echo "<!-- lexweir-merge-train: conflict ${HEAD_SHA} -->"
      echo ""
      echo "### 🚧 合入火车（Merge Train）检测到主干合并冲突，已自动退回返工"
      echo ""
      echo "前序合入推进 \`origin/${BASE_REF}\`（当前 \`${BASE_SHA}\`）后，本 PR（提交 \`${HEAD_SHA}\`）在隔离合并树中与最新主干产生合并冲突，无法自动合入："
      echo ""
      echo "**冲突文件列表**："
      if [[ -n "$CONFLICT_FILES_RAW" ]]; then
        CONFLICT_FILES_RAW="$CONFLICT_FILES_RAW" python3 - </dev/null <<'PY'
import os
for f in sorted({line.strip() for line in os.environ.get("CONFLICT_FILES_RAW", "").splitlines() if line.strip()}):
    print(f"- `{f}`")
PY
      else
        echo "- （未枚举到未合并路径，原始 \`git merge\` 输出如下）"
        echo '```text'
        printf '%s\n' "$MERGE_OUT" | tail -n 20
        echo '```'
      fi
      echo ""
      echo "已自动移除 \`auto-reviewed:low-risk\` 并打上 \`changes-requested\`，交由 \`run_worker_queue.sh\` 自动拉起返工。请基于最新 \`origin/${BASE_REF}\` 执行 \`git rebase origin/${BASE_REF}\`，解决上述冲突并重跑全量守卫与单测后强推（\`git push --force-with-lease\`）等待重新双审。"
    } >"$COMMENT_TMP_FILE"
    demote_pr_changes_requested "$PR_NUM" "$COMMENT_TMP_FILE"
    rm -f "$COMMENT_TMP_FILE"
    COMMENT_TMP_FILE=""

    DEMOTED_CONFLICT_COUNT=$((DEMOTED_CONFLICT_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=DEMOTED_CONFLICT FILES=${CONFLICT_CSV}"
    continue
  fi

  # Step 5: Secondary merged-tree guard & CTest verification when prior PRs merged
  # in this run (MERGED_COUNT >= 1) or when --always-verify-merged-tree is set.
  if [[ "$MERGED_COUNT" -ge 1 || "$ALWAYS_VERIFY_MERGED_TREE" -eq 1 ]]; then
    ABLATION_LOG="${ACTIVE_WT_PARENT}/ablation.log"
    CTEST_LOG="${ACTIVE_WT_PARENT}/ctest.log"
    ABLATION_RC=0
    CTEST_RC=0
    CTEST_DISCOVERED=0

    set +e
    run_interruptible bash -c 'cd "$1" && exec bash tests/guards/ablation_verify.sh' _ "$WT_DIR" >"$ABLATION_LOG" 2>&1
    ABLATION_RC=$?
    set -e

    if [[ "$ABLATION_RC" -eq 0 ]]; then
      set +e
      run_interruptible bash -c 'cd "$1" && exec cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON' _ "$WT_DIR" >"$CTEST_LOG" 2>&1
      CTEST_RC=$?
      if [[ "$CTEST_RC" -eq 0 ]]; then
        run_interruptible bash -c 'cd "$1" && exec cmake --build build-guards' _ "$WT_DIR" >>"$CTEST_LOG" 2>&1
        CTEST_RC=$?
      fi
      set -e

      if [[ "$CTEST_RC" -eq 0 ]]; then
        set +e
        CTEST_LIST_OUT="$(cd "$WT_DIR" && ctest --test-dir build-guards -N </dev/null 2>&1)"
        CTEST_LIST_RC=$?
        set -e
        printf '%s\n' "$CTEST_LIST_OUT" >>"$CTEST_LOG"
        if [[ "$CTEST_LIST_RC" -ne 0 ]]; then
          CTEST_RC=$CTEST_LIST_RC
        else
          PARSED_COUNT="$(printf '%s\n' "$CTEST_LIST_OUT" | awk '/Total Tests:/ {print $3}' | tail -n 1)"
          if [[ "$PARSED_COUNT" =~ ^[0-9]+$ ]]; then
            CTEST_DISCOVERED="$PARSED_COUNT"
          fi
          if [[ "$MIN_TESTS" -gt 0 && "$CTEST_DISCOVERED" -lt "$MIN_TESTS" ]]; then
            echo "ERROR: Expected at least ${MIN_TESTS} discovered CTest suites (fail-closed against silent dep-skip), got ${CTEST_DISCOVERED}." >>"$CTEST_LOG"
            CTEST_RC=97
          else
            set +e
            run_interruptible bash -c 'cd "$1" && exec ctest --test-dir build-guards --output-on-failure' _ "$WT_DIR" >>"$CTEST_LOG" 2>&1
            CTEST_RC=$?
            set -e
          fi
        fi
      fi
    fi

    if [[ "$ABLATION_RC" -ne 0 || "$CTEST_RC" -ne 0 ]]; then
      FAIL_STAGE="ablation_verify.sh"
      FAIL_SNIPPET=""
      if [[ "$ABLATION_RC" -ne 0 ]]; then
        FAIL_STAGE="tests/guards/ablation_verify.sh (rc=${ABLATION_RC})"
        FAIL_SNIPPET="$(tail -n 30 "$ABLATION_LOG" 2>/dev/null || true)"
      else
        FAIL_STAGE="cmake/ctest (rc=${CTEST_RC}, discovered=${CTEST_DISCOVERED}, min_required=${MIN_TESTS})"
        FAIL_SNIPPET="$(tail -n 30 "$CTEST_LOG" 2>/dev/null || true)"
      fi
      cleanup_wt

      COMMENT_TMP_FILE="$(mktemp /tmp/lexweir-merge-train-comment.XXXXXX)"
      {
        echo "<!-- lexweir-merge-train: guard-fail ${HEAD_SHA} -->"
        echo ""
        echo "### ❌ 合入火车（Merge Train）合并树二次快检失败，已自动退回返工"
        echo ""
        echo "本 PR（提交 \`${HEAD_SHA}\`）与最新 \`origin/${BASE_REF}\`（\`${BASE_SHA}\`）虽无文本冲突，但在隔离合并树上执行二次守卫/单测快检时失败，已拒绝自动合入："
        echo ""
        echo "- 失败阶段：\`${FAIL_STAGE}\`"
        echo "- \`ablation_verify.sh\` 退出码：\`${ABLATION_RC}\`"
        echo "- \`cmake/ctest\` 退出码：\`${CTEST_RC}\`（发现用例数：\`${CTEST_DISCOVERED}\`，最低要求：\`${MIN_TESTS}\`）"
        echo ""
        echo "**失败日志摘要（末尾 30 行）**："
        echo '~~~~text'
        printf '%s\n' "${FAIL_SNIPPET:-<no log output>}"
        echo '~~~~'
        echo ""
        echo "已自动移除 \`auto-reviewed:low-risk\` 并打上 \`changes-requested\`，交由 \`run_worker_queue.sh\` 自动返工。请基于最新 \`origin/${BASE_REF}\` 执行 Rebase、修复与新主干的语义回归并重跑全量守卫与单测后重新推送等待双审。"
      } >"$COMMENT_TMP_FILE"
      demote_pr_changes_requested "$PR_NUM" "$COMMENT_TMP_FILE"
      rm -f "$COMMENT_TMP_FILE"
      COMMENT_TMP_FILE=""

      DEMOTED_GUARD_COUNT=$((DEMOTED_GUARD_COUNT + 1))
      echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=DEMOTED_GUARD ABLATION_RC=${ABLATION_RC} CTEST_RC=${CTEST_RC} CTESTS=${CTEST_DISCOVERED}"
      continue
    fi
  fi

  # Step 6: ALWAYS unmount temporary verification worktree BEFORE calling merge_pr.sh.
  cleanup_wt

  # Step 7: Final live pre-merge TOCTOU re-check (ensures no stop-line-hit,
  # needs-human-review, draft conversion, CI regression, or SHA push occurred mid-flight).
  set +e
  recheck_pr_live_gates "$PR_NUM" "$HEAD_SHA"
  FINAL_RECHECK_RC=$?
  set -e
  if [[ "$FINAL_RECHECK_RC" -eq 3 ]]; then
    exit 3
  elif [[ "$FINAL_RECHECK_RC" -ne 0 ]]; then
    SKIPPED_COUNT=$((SKIPPED_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=SKIPPED REASON=pre_merge_recheck:${RECHECK_REASON}"
    continue
  fi

  # Step 8: Execute SHA-locked merge & sibling worktree/branch closure via merge_pr.sh.
  set +e
  run_interruptible bash "$MERGE_PR_SCRIPT" --pr "$PR_NUM" --sha "$HEAD_SHA" --method "$METHOD"
  MERGE_PR_RC=$?
  set -e

  if [[ "$MERGE_PR_RC" -eq 0 ]]; then
    MERGED_COUNT=$((MERGED_COUNT + 1))
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=MERGED METHOD=${METHOD}"
  else
    MERGE_FAILED_COUNT=$((MERGE_FAILED_COUNT + 1))
    echo "WARNING: merge_pr.sh failed for PR #${PR_NUM} (${HEAD_SHA}) with exit code ${MERGE_PR_RC}." >&2
    echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ACTION=MERGE_FAILED RC=${MERGE_PR_RC}"
  fi
done 3<<< "$EVAL_OUT"

echo "MERGED=${MERGED_COUNT} DEMOTED_CONFLICT=${DEMOTED_CONFLICT_COUNT} DEMOTED_GUARD=${DEMOTED_GUARD_COUNT} DEMOTED_STOP_LINE=${DEMOTED_STOP_LINE_COUNT} SKIPPED=${SKIPPED_COUNT} MERGE_FAILED=${MERGE_FAILED_COUNT}"

if [[ "$MERGE_FAILED_COUNT" -gt 0 ]]; then
  exit 1
fi
exit 0
