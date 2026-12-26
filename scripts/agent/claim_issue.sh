#!/usr/bin/env bash
set -euo pipefail

# Claim one open 'ready' GitHub Issue and spawn an isolated git worktree.
# Usage:
#   bash scripts/agent/claim_issue.sh [--issue <num>] [--dry-run]

ISSUE_NUM=""
DRY_RUN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --issue)
      ISSUE_NUM="${2:-}"
      shift 2
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      echo "Usage: $0 [--issue <num>] [--dry-run]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

for cmd in gh git python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

REPO_ROOT="$(git rev-parse --show-toplevel)"
cd "$REPO_ROOT"

if [[ -n "$ISSUE_NUM" ]]; then
  ISSUE_JSON="$(gh issue view "$ISSUE_NUM" --json number,title,state,labels)"
else
  ISSUE_JSON="$(gh issue list --label ready --state open --limit 50 --json number,title,state,labels)"
fi

PARSED="$(python3 - "$ISSUE_NUM" "$ISSUE_JSON" <<'PY'
import json, re, sys

explicit_num = sys.argv[1]
data = json.loads(sys.argv[2])

if explicit_num:
    issue = data
    if issue.get("state") != "OPEN":
        print("ERROR: Issue is not open.", file=sys.stderr)
        sys.exit(3)
else:
    if not data:
        print("EMPTY")
        sys.exit(0)
    data.sort(key=lambda item: int(item["number"]))
    issue = data[0]

num = int(issue["number"])
title = issue.get("title", "").strip()
slug = re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")[:36].strip("-") or "task"
print(f"{num}\t{slug}\t{title}")
PY
)"

if [[ "$PARSED" == "EMPTY" ]]; then
  echo "QUEUE_EMPTY=1"
  echo "No open issues with label 'ready' found."
  exit 0
fi

IFS=$'\t' read -r NUM SLUG TITLE <<< "$PARSED"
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

if [[ -e "$WORKTREE_PATH" ]]; then
  echo "ERROR: Worktree path already exists: $WORKTREE_PATH" >&2
  exit 1
fi

git fetch origin main
gh issue edit "$NUM" --remove-label ready --add-label in-progress
git worktree add "$WORKTREE_PATH" -b "$BRANCH" origin/main

echo "ISSUE_NUMBER=${NUM}"
echo "ISSUE_TITLE=${TITLE}"
echo "BRANCH_NAME=${BRANCH}"
echo "WORKTREE_PATH=${WORKTREE_PATH}"
