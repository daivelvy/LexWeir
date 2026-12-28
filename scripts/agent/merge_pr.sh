#!/usr/bin/env bash
set -euo pipefail

# Post-audit SHA-locked PR merge & local worktree/label closure helper.
# Usage:
#   bash scripts/agent/merge_pr.sh --pr <num> --sha <sha> [--method squash|merge|rebase] [--dry-run]

PR_NUM=""
HEAD_SHA=""
METHOD="squash"
DRY_RUN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pr)
      PR_NUM="${2:-}"
      shift 2
      ;;
    --sha)
      HEAD_SHA="${2:-}"
      shift 2
      ;;
    --method)
      METHOD="${2:-}"
      shift 2
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      echo "Usage: $0 --pr <num> --sha <sha> [--method squash|merge|rebase] [--dry-run]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [[ -z "$PR_NUM" || -z "$HEAD_SHA" ]]; then
  echo "ERROR: --pr and --sha are both required." >&2
  exit 2
fi

if [[ ! "$PR_NUM" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --pr must be numeric (got: $PR_NUM)" >&2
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

for cmd in gh git python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

REPO_ROOT="$(git rev-parse --show-toplevel)"
PARENT_DIR="$(dirname "$REPO_ROOT")"

if ! PR_JSON="$(gh pr view "$PR_NUM" --json number,state,headRefOid,headRefName,baseRefName,body,labels 2>&1)"; then
  echo "ERROR: Failed to inspect PR #${PR_NUM} (fail-closed): ${PR_JSON}" >&2
  exit 3
fi

set +e
PARSED="$(PR_JSON="$PR_JSON" python3 - "$PR_NUM" "$HEAD_SHA" <<'PY'
import json, os, re, sys

pr_num = sys.argv[1]
expected_sha = sys.argv[2]
sep = "\x1f"

try:
    pr = json.loads(os.environ["PR_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr view for PR #{pr_num} (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

state = (pr.get("state") or "").upper()
if state != "OPEN":
    print(f"ERROR: Refusing to merge PR #{pr_num}: state is '{state}', expected 'OPEN'.", file=sys.stderr)
    sys.exit(3)

actual_sha = (pr.get("headRefOid") or "").strip()
if actual_sha != expected_sha:
    print(
        f"ERROR: Refusing to merge PR #{pr_num}: headRefOid mismatch "
        f"(expected '{expected_sha}', got '{actual_sha}').",
        file=sys.stderr,
    )
    sys.exit(3)

head_ref = (pr.get("headRefName") or "").strip()
base_ref = (pr.get("baseRefName") or "main").strip() or "main"
body = pr.get("body") or ""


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


stripped_body = strip_fenced_code_blocks(body)
issue_re = re.compile(r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s*:?\s*#(\d+)\b", re.IGNORECASE)
linked = []
seen = set()
for m in issue_re.finditer(stripped_body):
    n = m.group(1)
    if n not in seen:
        seen.add(n)
        linked.append(n)

linked_csv = ",".join(linked)
print(f"{head_ref}{sep}{base_ref}{sep}{linked_csv}")
PY
)"
PARSE_RC=$?
set -e

if [[ "$PARSE_RC" -ne 0 ]]; then
  exit "$PARSE_RC"
fi

IFS=$'\x1f' read -r HEAD_REF BASE_REF LINKED_ISSUES_CSV <<< "$PARSED"

LINKED_ISSUES=()
if [[ -n "$LINKED_ISSUES_CSV" ]]; then
  IFS=',' read -r -a LINKED_ISSUES <<< "$LINKED_ISSUES_CSV"
fi

WORKTREES_TO_CLEAN=()
for issue_num in "${LINKED_ISSUES[@]+"${LINKED_ISSUES[@]}"}"; do
  [[ -z "$issue_num" ]] && continue
  WT_CANDIDATE="${PARENT_DIR}/lexweir-issue-${issue_num}"
  if [[ -e "$WT_CANDIDATE" ]]; then
    WORKTREES_TO_CLEAN+=("$WT_CANDIDATE")
  fi
done

# Do NOT pass --delete-branch to `gh pr merge`: when headRefName is checked out in a
# sibling worktree (../lexweir-issue-<n>), `gh pr merge --delete-branch` fails local
# `git branch -D` under `set -e` right after remote merge. Instead, remove the sibling
# worktree first, then delete the local and remote branches deterministically.
MERGE_CMD="gh pr merge ${PR_NUM} --${METHOD} --match-head-commit ${HEAD_SHA}"

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1"
  echo "PR_NUMBER=${PR_NUM}"
  echo "HEAD_SHA=${HEAD_SHA}"
  echo "MERGE_CMD=${MERGE_CMD}"
  echo "LINKED_ISSUES=${LINKED_ISSUES_CSV:-none}"
  if [[ "${#WORKTREES_TO_CLEAN[@]}" -gt 0 ]]; then
    WT_CSV="$(IFS=,; echo "${WORKTREES_TO_CLEAN[*]}")"
    echo "CLEANUP_WORKTREES=${WT_CSV}"
  else
    echo "CLEANUP_WORKTREES=none"
  fi
  echo "BASE_REF=${BASE_REF}"
  exit 0
fi

# 1. Execute SHA-locked remote merge (without --delete-branch)
gh pr merge "$PR_NUM" "--${METHOD}" --match-head-commit "$HEAD_SHA"

# 2. Remove sibling worktree(s) BEFORE deleting the local branch
REAL_REPO_ROOT="$(cd "$REPO_ROOT" && pwd -P)"
for issue_num in "${LINKED_ISSUES[@]+"${LINKED_ISSUES[@]}"}"; do
  [[ -z "$issue_num" ]] && continue
  WT_PATH="${PARENT_DIR}/lexweir-issue-${issue_num}"
  if [[ -e "$WT_PATH" ]]; then
    REAL_WT="$(cd "$WT_PATH" && pwd -P 2>/dev/null || echo "$WT_PATH")"
    if [[ "$REAL_WT" != "$REAL_REPO_ROOT" ]]; then
      git -C "$REPO_ROOT" worktree remove --force "$WT_PATH" >/dev/null 2>&1 || rm -rf "$WT_PATH"
    fi
  fi
done

# 3. Delete local feature branch (now safe because sibling worktree is gone)
CUR_BRANCH="$(git -C "$REPO_ROOT" rev-parse --abbrev-ref HEAD)"
if [[ -n "$HEAD_REF" && "$CUR_BRANCH" != "$HEAD_REF" ]]; then
  if git -C "$REPO_ROOT" show-ref --verify --quiet "refs/heads/${HEAD_REF}"; then
    git -C "$REPO_ROOT" branch -D "$HEAD_REF" >/dev/null 2>&1 || true
  fi
fi

# 4. Delete remote feature branch (tolerant if GitHub auto-deleted it)
if [[ -n "$HEAD_REF" && "$HEAD_REF" != "$BASE_REF" ]]; then
  git -C "$REPO_ROOT" push origin --delete "$HEAD_REF" >/dev/null 2>&1 || true
fi

# 5. Remove stale `in-progress` labels on linked issues
for issue_num in "${LINKED_ISSUES[@]+"${LINKED_ISSUES[@]}"}"; do
  [[ -z "$issue_num" ]] && continue
  gh issue edit "$issue_num" --remove-label in-progress >/dev/null 2>&1 || true
done

# 6. Fast-forward clean local base branch & prune worktrees
git -C "$REPO_ROOT" fetch origin "$BASE_REF"
if [[ "$CUR_BRANCH" == "$BASE_REF" && -z "$(git -C "$REPO_ROOT" status --porcelain)" ]]; then
  git -C "$REPO_ROOT" merge --ff-only "origin/${BASE_REF}"
else
  echo "NOTE: Skipped fast-forward of local '${BASE_REF}' (current branch='${CUR_BRANCH}' or working tree not clean)."
fi

git -C "$REPO_ROOT" worktree prune

echo "Merged PR #${PR_NUM} (${HEAD_SHA}) via --${METHOD} and synchronized local closure."
