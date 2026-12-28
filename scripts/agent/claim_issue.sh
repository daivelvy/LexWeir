#!/usr/bin/env bash
set -euo pipefail

# Claim one open 'ready' GitHub Issue and spawn an isolated git worktree.
# Pre-flight validates issue state, local branch/worktree availability, and open blockers
# BEFORE mutating GitHub labels, and rolls back labels if worktree creation fails.
# Usage:
#   bash scripts/agent/claim_issue.sh [--issue <num>] [--force] [--dry-run]

ISSUE_NUM=""
FORCE=0
DRY_RUN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --issue)
      ISSUE_NUM="${2:-}"
      shift 2
      ;;
    --force)
      FORCE=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      echo "Usage: $0 [--issue <num>] [--force] [--dry-run]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [[ -n "$ISSUE_NUM" && ! "$ISSUE_NUM" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --issue must be a numeric issue number (got: $ISSUE_NUM)" >&2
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

OPEN_ISSUES_JSON="[]"
if [[ -n "$ISSUE_NUM" ]]; then
  ISSUE_JSON="$(gh issue view "$ISSUE_NUM" --json number,title,state,labels,body)"
else
  ISSUE_JSON="$(gh issue list --label ready --state open --limit 50 --json number,title,state,labels,body)"
  OPEN_ISSUES_JSON="$(gh issue list --state open --limit 200 --json number)"
fi

set +e
PARSED="$(ISSUE_JSON="$ISSUE_JSON" OPEN_ISSUES_JSON="$OPEN_ISSUES_JSON" python3 - "$ISSUE_NUM" "$FORCE" <<'PY'
import json, os, re, subprocess, sys

explicit_num = sys.argv[1]
force = sys.argv[2] == "1"
data = json.loads(os.environ["ISSUE_JSON"])
open_list = json.loads(os.environ["OPEN_ISSUES_JSON"])
sep = "\x1f"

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


if explicit_num:
    issue = data
    if (issue.get("state") or "").upper() != "OPEN":
        print(f"ERROR: Issue #{explicit_num} is not OPEN (state={issue.get('state')}).", file=sys.stderr)
        sys.exit(3)
    labels = get_label_names(issue)
    was_in_progress = "in-progress" in labels
    if was_in_progress and not force:
        print(
            f"ERROR: Issue #{explicit_num} already has label 'in-progress'. "
            "Pass --force with --issue to re-claim explicitly.",
            file=sys.stderr,
        )
        sys.exit(4)
    selected = issue
    skipped_notes = []
    was_in_progress_flag = 1 if was_in_progress else 0
    was_ready_flag = 1 if "ready" in labels else 0
else:
    if not data:
        print("EMPTY")
        sys.exit(0)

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

    data.sort(key=lambda item: int(item["number"]))
    selected = None
    skipped_notes = []
    for candidate in data:
        cand_num = int(candidate["number"])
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

    if selected is None:
        for note in skipped_notes:
            print(f"NOTE{sep}{note}")
        if skipped_notes:
            print("ALL_BLOCKED")
        else:
            print("EMPTY")
        sys.exit(0)
    was_in_progress_flag = 0
    was_ready_flag = 1 if "ready" in get_label_names(selected) else 0

for note in skipped_notes:
    print(f"NOTE{sep}{note}")

num = int(selected["number"])
title = (
    (selected.get("title") or "")
    .strip()
    .replace("\x1f", " ")
    .replace("\t", " ")
    .replace("\r", " ")
    .replace("\n", " ")
)
slug = re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")[:36].strip("-") or "task"
print(f"CLAIM{sep}{num}{sep}{slug}{sep}{was_in_progress_flag}{sep}{was_ready_flag}{sep}{title}")
PY
)"
PARSE_RC=$?
set -e

if [[ "$PARSE_RC" -ne 0 ]]; then
  exit "$PARSE_RC"
fi

NUM=""
SLUG=""
WAS_IN_PROGRESS="0"
WAS_READY="0"
TITLE=""
QUEUE_STATE=""

while IFS=$'\x1f' read -r -u 3 REC_TYPE F1 F2 F3 F4 F5; do
  case "$REC_TYPE" in
    NOTE)
      echo "$F1"
      ;;
    EMPTY)
      QUEUE_STATE="EMPTY"
      ;;
    ALL_BLOCKED)
      QUEUE_STATE="ALL_BLOCKED"
      ;;
    CLAIM)
      NUM="$F1"
      SLUG="$F2"
      WAS_IN_PROGRESS="$F3"
      WAS_READY="$F4"
      TITLE="$F5"
      ;;
  esac
done 3<<< "$PARSED"

if [[ "$QUEUE_STATE" == "EMPTY" ]]; then
  echo "QUEUE_EMPTY=1"
  echo "No open issues with label 'ready' found."
  exit 0
fi

if [[ "$QUEUE_STATE" == "ALL_BLOCKED" ]]; then
  echo "QUEUE_EMPTY=1"
  echo "ALL_BLOCKED=1"
  echo "No unblocked open issues with label 'ready' found."
  exit 0
fi

BRANCH="feat/issue-${NUM}-${SLUG}"
PARENT_DIR="$(dirname "$REPO_ROOT")"
WORKTREE_PATH="${PARENT_DIR}/lexweir-issue-${NUM}"

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1"
  echo "ISSUE_NUMBER=${NUM}"
  echo "ISSUE_TITLE=${TITLE}"
  echo "BRANCH_NAME=${BRANCH}"
  echo "WORKTREE_PATH=${WORKTREE_PATH}"
  exit 0
fi

# Pre-flight checks BEFORE mutating any GitHub labels
if [[ -e "$WORKTREE_PATH" ]]; then
  echo "ERROR: Worktree path already exists: $WORKTREE_PATH" >&2
  exit 1
fi

if git show-ref --verify --quiet "refs/heads/${BRANCH}"; then
  echo "ERROR: Local branch already exists: $BRANCH" >&2
  exit 1
fi

git fetch origin main

if [[ "$WAS_IN_PROGRESS" -eq 0 ]]; then
  if [[ "$WAS_READY" -eq 1 ]]; then
    gh issue edit "$NUM" --remove-label ready --add-label in-progress
  else
    gh issue edit "$NUM" --add-label in-progress
  fi
  if ! git worktree add "$WORKTREE_PATH" -b "$BRANCH" origin/main; then
    if [[ "$WAS_READY" -eq 1 ]]; then
      echo "ERROR: git worktree add failed for issue #${NUM}; rolling back GitHub labels (in-progress -> ready)." >&2
      gh issue edit "$NUM" --remove-label in-progress --add-label ready >/dev/null 2>&1 || true
    else
      echo "ERROR: git worktree add failed for issue #${NUM}; rolling back GitHub label (removing in-progress)." >&2
      gh issue edit "$NUM" --remove-label in-progress >/dev/null 2>&1 || true
    fi
    exit 1
  fi
else
  git worktree add "$WORKTREE_PATH" -b "$BRANCH" origin/main
fi

echo "ISSUE_NUMBER=${NUM}"
echo "ISSUE_TITLE=${TITLE}"
echo "BRANCH_NAME=${BRANCH}"
echo "WORKTREE_PATH=${WORKTREE_PATH}"
