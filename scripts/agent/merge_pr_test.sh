#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/merge_pr.sh:
# 1. SHA mismatch fails closed (exit 3, zero `gh pr merge` or `gh issue edit` calls).
# 2. Closed PR fails closed (exit 3, zero mutations).
# 3. `--dry-run` prints planned merge command (WITHOUT --delete-branch), linked issues (ignoring fenced code blocks),
#    and sibling worktrees with zero mutations.
# 4. Happy path:
#    - Stub simulates real `gh pr merge --delete-branch` failing when the branch is checked out in a sibling worktree.
#    - Executes SHA-locked merge without --delete-branch, removes sibling worktree `lexweir-issue-77`,
#      deletes local branch `feat/issue-77-demo`, deletes remote branch on origin,
#      removes `in-progress` ONLY from non-fenced `Closes/Fixes/Resolves #N` issues (ignoring fenced #999),
#      fast-forwards local `main`, and runs `git worktree prune`.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MERGE_PR_SRC="${SCRIPT_DIR}/merge_pr.sh"

TMP_ROOT="$(cd "$(mktemp -d /tmp/lexweir-merge-pr-test.XXXXXX)" && pwd -P)"
trap 'rm -rf "$TMP_ROOT"' EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/lexweir"
WT_77="${TMP_ROOT}/lexweir-issue-77"
STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
mkdir -p "$BARE_ORIGIN" "$WORK_REPO" "$STUB_BIN"

git init --bare "$BARE_ORIGIN" >/dev/null 2>&1
git init "$WORK_REPO" >/dev/null 2>&1
(
  cd "$WORK_REPO"
  git config user.email "test@lexweir.local"
  git config user.name "LexWeir Test"
  git remote add origin "$BARE_ORIGIN"
  mkdir -p scripts/agent
  cp "$MERGE_PR_SRC" scripts/agent/merge_pr.sh
  chmod +x scripts/agent/merge_pr.sh
  echo "base" >README.md
  git add .
  git commit -m "seed" >/dev/null 2>&1
  git branch -M main
  git push -u origin main >/dev/null 2>&1

  # Create a realistic sibling worktree & feature branch for issue #77
  git worktree add "$WT_77" -b feat/issue-77-demo origin/main >/dev/null 2>&1
  (
    cd "$WT_77"
    echo "feature 77" >feature77.txt
    git add feature77.txt
    git commit -m "feat: implement issue 77" >/dev/null 2>&1
    git push origin feat/issue-77-demo >/dev/null 2>&1
  )
)

PR_SHA="$(git -C "$WT_77" rev-parse HEAD)"

cat >"${STUB_BIN}/gh" <<EOF
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="\${STUB_GH_LOG:?}"
echo "\$*" >>"\$LOG_FILE"

if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" ]]; then
  PR_NUM="\${3:-}"
  case "\$PR_NUM" in
    301)
      cat <<'JSON'
{
  "number": 301,
  "state": "OPEN",
  "headRefOid": "${PR_SHA}",
  "headRefName": "feat/issue-77-demo",
  "baseRefName": "main",
  "body": "## Summary\nCloses #77\nAlso Fixes #78 and resolves #77\n\n\`\`\`text\nExample output: Closes #999\nFixes #998\n\`\`\`\n\n~~~\nResolves #997\n~~~",
  "labels": [{"name": "auto-reviewed:low-risk"}]
}
JSON
      exit 0
      ;;
    302)
      cat <<'JSON'
{
  "number": 302,
  "state": "MERGED",
  "headRefOid": "${PR_SHA}",
  "headRefName": "feat/issue-77-demo",
  "baseRefName": "main",
  "body": "Closes #77",
  "labels": []
}
JSON
      exit 0
      ;;
    *)
      echo "unexpected pr view: \$*" >&2
      exit 1
      ;;
  esac
fi

if [[ "\${1:-}" == "pr" && "\${2:-}" == "merge" ]]; then
  # Simulate GitHub advancing origin/main to PR_SHA upon merge
  git --git-dir="${BARE_ORIGIN}" update-ref refs/heads/main "${PR_SHA}"
  # Simulate real \`gh pr merge --delete-branch\` failing local branch deletion when
  # the feature branch is still checked out in a sibling worktree.
  if [[ "\$*" == *"--delete-branch"* ]]; then
    if git -C "${WORK_REPO}" worktree list --porcelain | grep -Fq "branch refs/heads/feat/issue-77-demo"; then
      echo "failed to delete local branch feat/issue-77-demo: error: cannot delete branch 'feat/issue-77-demo' used by worktree at '${WT_77}'" >&2
      exit 1
    fi
  fi
  exit 0
fi

if [[ "\${1:-}" == "issue" && "\${2:-}" == "edit" ]]; then
  exit 0
fi

echo "unexpected gh invocation: \$*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# Case 1: SHA mismatch fails closed (exit 3, zero mutations)
: >"$LOG_FILE"
set +e
OUT1="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 301 --sha "0000000000000000000000000000000000000000" 2>&1
)"
RC1=$?
set -e
if [[ "$RC1" -ne 3 ]]; then
  echo "[FAIL] Case 1 expected exit 3 on SHA mismatch, got rc=$RC1 out=$OUT1" >&2
  exit 1
fi
if grep -Eq "^(pr merge|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 1 mutated PR/issue despite SHA mismatch! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 2: Closed/merged PR fails closed (exit 3, zero mutations)
: >"$LOG_FILE"
set +e
OUT2="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 302 --sha "$PR_SHA" 2>&1
)"
RC2=$?
set -e
if [[ "$RC2" -ne 3 ]]; then
  echo "[FAIL] Case 2 expected exit 3 on non-OPEN PR, got rc=$RC2 out=$OUT2" >&2
  exit 1
fi
if grep -Eq "^(pr merge|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 2 mutated PR/issue despite non-OPEN state! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 3: --dry-run prints plan with zero mutations and ignores fenced code block issue refs
: >"$LOG_FILE"
OUT3="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 301 --sha "$PR_SHA" --method squash --dry-run
)"
if ! grep -Fq "DRY_RUN=1" <<<"$OUT3" || \
   ! grep -Fq "MERGE_CMD=gh pr merge 301 --squash --match-head-commit ${PR_SHA}" <<<"$OUT3" || \
   ! grep -Fq "LINKED_ISSUES=77,78" <<<"$OUT3" || \
   ! grep -Fq "CLEANUP_WORKTREES=${WT_77}" <<<"$OUT3"; then
  echo "[FAIL] Case 3 dry-run output missing expected plan fields:" >&2
  printf '%s\n' "$OUT3" >&2
  exit 1
fi
if grep -Eq "999|998|997" <<<"$OUT3"; then
  echo "[FAIL] Case 3 parsed issue numbers inside fenced code blocks!" >&2
  printf '%s\n' "$OUT3" >&2
  exit 1
fi
if grep -Eq "^(pr merge|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 3 --dry-run performed mutations! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if [[ ! -d "$WT_77" ]]; then
  echo "[FAIL] Case 3 --dry-run deleted sibling worktree!" >&2
  exit 1
fi

# Case 4: Happy path merges without --delete-branch, removes sibling worktree, deletes local & remote branch,
# cleans labels (excluding fenced refs), fast-forwards main, and prunes worktrees.
: >"$LOG_FILE"
OUT4="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 301 --sha "$PR_SHA" --method squash
)"
if ! grep -Fq "pr merge 301 --squash --match-head-commit ${PR_SHA}" "$LOG_FILE"; then
  echo "[FAIL] Case 4 did not run SHA-locked gh pr merge without --delete-branch! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if grep -Fq -- "--delete-branch" "$LOG_FILE"; then
  echo "[FAIL] Case 4 passed --delete-branch to gh pr merge (unsafe with active sibling worktree)!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if ! grep -Fq "issue edit 77 --remove-label in-progress" "$LOG_FILE" || \
   ! grep -Fq "issue edit 78 --remove-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 4 did not remove in-progress from linked issues #77 and #78! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if grep -Eq "issue edit (999|998|997) " "$LOG_FILE"; then
  echo "[FAIL] Case 4 edited issues referenced only inside fenced code blocks! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if [[ -e "$WT_77" ]]; then
  echo "[FAIL] Case 4 did not remove sibling worktree ${WT_77}!" >&2
  exit 1
fi
if git -C "$WORK_REPO" show-ref --verify --quiet refs/heads/feat/issue-77-demo; then
  echo "[FAIL] Case 4 did not delete local feature branch feat/issue-77-demo!" >&2
  exit 1
fi
if git --git-dir="$BARE_ORIGIN" show-ref --verify --quiet refs/heads/feat/issue-77-demo; then
  echo "[FAIL] Case 4 did not delete remote feature branch feat/issue-77-demo on origin!" >&2
  exit 1
fi
LOCAL_MAIN_SHA="$(git -C "$WORK_REPO" rev-parse HEAD)"
if [[ "$LOCAL_MAIN_SHA" != "$PR_SHA" ]]; then
  echo "[FAIL] Case 4 did not fast-forward local main (expected ${PR_SHA}, got ${LOCAL_MAIN_SHA})!" >&2
  exit 1
fi
WT_COUNT="$(git -C "$WORK_REPO" worktree list --porcelain | grep -c '^worktree ')"
if [[ "$WT_COUNT" -ne 1 ]]; then
  echo "[FAIL] Case 4 expected 1 remaining worktree after prune, got ${WT_COUNT}" >&2
  exit 1
fi

echo "[PASS] merge_pr_test.sh verified SHA mismatch fail-closed, closed PR fail-closed, fenced-code-block filtering, --dry-run, worktree-safe SHA-locked merge (no --delete-branch), local/remote branch & worktree cleanup, linked-issue untagging, and local main fast-forward."
