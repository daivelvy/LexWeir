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

GH_ERR_FILE="$(mktemp /tmp/lexweir-merge-pr-gh.err.XXXXXX)"
trap 'rm -f "$GH_ERR_FILE"' EXIT

if ! PR_JSON="$(gh pr view "$PR_NUM" --json number,state,headRefOid,headRefName,baseRefName,body,labels 2>"$GH_ERR_FILE")"; then
  GH_ERR="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
  echo "ERROR: Failed to inspect PR #${PR_NUM} (fail-closed): ${GH_ERR:-$PR_JSON}" >&2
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

MATCHING_WORKTREES=()
if [[ -n "$HEAD_REF" ]]; then
  WT_PORCELAIN="$(git -C "$REPO_ROOT" worktree list --porcelain)"
  while IFS= read -r -d '' wt_path; do
    [[ -n "$wt_path" ]] && MATCHING_WORKTREES+=("$wt_path")
  done < <(WT_PORCELAIN="$WT_PORCELAIN" python3 - "$REPO_ROOT" "$HEAD_REF" <<'PY'
import os, sys

repo_root = os.path.realpath(sys.argv[1])
target_branch = f"refs/heads/{sys.argv[2]}"
text = os.environ.get("WT_PORCELAIN", "")

blocks = []
cur = {}
for line in text.splitlines():
    if not line.strip():
        if cur:
            blocks.append(cur)
            cur = {}
        continue
    if line.startswith("worktree "):
        cur["worktree"] = line[len("worktree "):]
    elif line.startswith("branch "):
        cur["branch"] = line[len("branch "):]
if cur:
    blocks.append(cur)

# Exclude main checkout (first entry in porcelain output) and current REPO_ROOT.
excluded = {repo_root}
if blocks and "worktree" in blocks[0]:
    excluded.add(os.path.realpath(blocks[0]["worktree"]))

seen = set()
for block in blocks:
    wt = block.get("worktree")
    br = block.get("branch")
    if not wt or br != target_branch:
        continue
    real_wt = os.path.realpath(wt)
    if real_wt in excluded or real_wt in seen:
        continue
    seen.add(real_wt)
    sys.stdout.write(wt + "\0")
PY
  )
fi

# Do NOT pass --delete-branch to `gh pr merge`: when headRefName is checked out in a
# sibling worktree, `gh pr merge --delete-branch` fails local `git branch -D` under
# `set -e` right after remote merge. Instead, safely remove clean matching worktrees
# first, then delete the local and remote branches deterministically.
MERGE_CMD="gh pr merge ${PR_NUM} --${METHOD} --match-head-commit ${HEAD_SHA}"

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1"
  echo "PR_NUMBER=${PR_NUM}"
  echo "HEAD_SHA=${HEAD_SHA}"
  echo "MERGE_CMD=${MERGE_CMD}"
  echo "LINKED_ISSUES=${LINKED_ISSUES_CSV:-none}"
  if [[ "${#MATCHING_WORKTREES[@]}" -gt 0 ]]; then
    WT_CSV="$(IFS=,; echo "${MATCHING_WORKTREES[*]}")"
    echo "CLEANUP_WORKTREES=${WT_CSV}"
  else
    echo "CLEANUP_WORKTREES=none"
  fi
  echo "BASE_REF=${BASE_REF}"
  exit 0
fi

# 1. Execute SHA-locked remote merge (without --delete-branch)
gh pr merge "$PR_NUM" "--${METHOD}" --match-head-commit "$HEAD_SHA"

# 2. Safely remove clean matching sibling worktree(s) BEFORE deleting the local branch
SKIPPED_WORKTREE=0
for wt in "${MATCHING_WORKTREES[@]+"${MATCHING_WORKTREES[@]}"}"; do
  [[ -z "$wt" ]] && continue
  if [[ ! -d "$wt" ]]; then
    continue
  fi
  if [[ -n "$(git -C "$wt" status --porcelain)" ]]; then
    echo "WARNING: Skipping removal of dirty worktree '${wt}' (uncommitted or untracked changes present); local branch '${HEAD_REF}' will remain checked out." >&2
    SKIPPED_WORKTREE=1
    continue
  fi
  if ! REMOVE_WT_OUT="$(git -C "$REPO_ROOT" worktree remove "$wt" 2>&1)"; then
    echo "WARNING: Failed to remove worktree '${wt}': ${REMOVE_WT_OUT}" >&2
    SKIPPED_WORKTREE=1
  fi
done

# 3. Delete local feature branch (only when no worktree still checks it out)
CUR_BRANCH="$(git -C "$REPO_ROOT" rev-parse --abbrev-ref HEAD)"
if [[ -n "$HEAD_REF" && "$CUR_BRANCH" != "$HEAD_REF" ]]; then
  if [[ "$SKIPPED_WORKTREE" -ne 0 ]] || git -C "$REPO_ROOT" worktree list --porcelain | grep -Fqx "branch refs/heads/${HEAD_REF}"; then
    echo "WARNING: Skipping deletion of local branch '${HEAD_REF}' because it is still checked out in a worktree." >&2
  elif git -C "$REPO_ROOT" show-ref --verify --quiet "refs/heads/${HEAD_REF}"; then
    if ! DEL_LOCAL_OUT="$(git -C "$REPO_ROOT" branch -D "$HEAD_REF" 2>&1)"; then
      echo "WARNING: Failed to delete local branch '${HEAD_REF}': ${DEL_LOCAL_OUT}" >&2
    fi
  fi
fi

# 4. Delete remote feature branch if still present on origin; surface errors clearly
if [[ -n "$HEAD_REF" && "$HEAD_REF" != "$BASE_REF" ]]; then
  set +e
  LS_REMOTE_OUT="$(git -C "$REPO_ROOT" ls-remote --exit-code --heads origin "refs/heads/${HEAD_REF}" 2>&1)"
  LS_REMOTE_RC=$?
  set -e
  if [[ "$LS_REMOTE_RC" -eq 0 ]]; then
    if ! DEL_REMOTE_OUT="$(git -C "$REPO_ROOT" push origin --delete "$HEAD_REF" 2>&1)"; then
      echo "WARNING: Failed to delete remote branch 'origin/${HEAD_REF}': ${DEL_REMOTE_OUT}" >&2
    fi
  elif [[ "$LS_REMOTE_RC" -ne 2 ]]; then
    echo "WARNING: Failed to inspect remote branch 'origin/${HEAD_REF}' via git ls-remote (exit ${LS_REMOTE_RC}): ${LS_REMOTE_OUT}" >&2
  fi
fi

# 5. Remove stale `in-progress` labels on linked issues
for issue_num in "${LINKED_ISSUES[@]+"${LINKED_ISSUES[@]}"}"; do
  [[ -z "$issue_num" ]] && continue
  gh issue edit "$issue_num" --remove-label in-progress >/dev/null 2>&1 || true
done

# 6. Fast-forward clean local base branch & prune worktrees reliably
if ! FETCH_OUT="$(git -C "$REPO_ROOT" fetch origin "$BASE_REF" 2>&1)"; then
  echo "WARNING: Failed to fetch 'origin/${BASE_REF}' (skipping local fast-forward; will still prune worktrees): ${FETCH_OUT}" >&2
elif [[ "$CUR_BRANCH" == "$BASE_REF" && -z "$(git -C "$REPO_ROOT" status --porcelain)" ]]; then
  if ! FF_OUT="$(git -C "$REPO_ROOT" merge --ff-only "origin/${BASE_REF}" 2>&1)"; then
    echo "WARNING: Failed to fast-forward local '${BASE_REF}' to 'origin/${BASE_REF}' (will still prune worktrees): ${FF_OUT}" >&2
  fi
else
  echo "NOTE: Skipped fast-forward of local '${BASE_REF}' (current branch='${CUR_BRANCH}' or working tree not clean)."
fi

git -C "$REPO_ROOT" worktree prune

echo "Merged PR #${PR_NUM} (${HEAD_SHA}) via --${METHOD} and synchronized local closure."
