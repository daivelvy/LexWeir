#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/merge_pr.sh:
# 1. SHA mismatch fails closed (exit 3, zero `gh pr merge` or `gh issue edit` calls).
# 2. Closed PR fails closed (exit 3, zero mutations).
# 3. `--dry-run` prints planned merge command (WITHOUT --delete-branch), linked issues (ignoring fenced code blocks),
#    and ONLY branch-matched worktrees (excluding unrelated ../lexweir-issue-<other> dirs referenced in Closes) with zero mutations.
# 4. Happy path (clean matching worktree):
#    - Stub simulates real `gh pr merge --delete-branch` failing when the branch is checked out in a sibling worktree.
#    - Executes SHA-locked merge without --delete-branch, removes clean matching worktree `lexweir-issue-77`
#      without `--force`/`rm -rf`, preserves unrelated `lexweir-issue-78` referenced in `Fixes #78`,
#      deletes local branch `feat/issue-77-demo`, deletes remote branch on origin,
#      removes `in-progress` ONLY from non-fenced `Closes/Fixes/Resolves #N` issues (ignoring fenced #999),
#      fast-forwards local `main`, and runs `git worktree prune`.
# 5. Dirty matching worktree is preserved with a WARNING to stderr (and local branch kept while checked out),
#    while an unrelated worktree on a different branch referenced in `Closes` is also preserved.
# 6. Remote branch deletion failure surfaces a clear WARNING to stderr (not silently hidden).
# 7. Local `main` fast-forward failure (diverged local `main`) and unreachable base `git fetch` failure
#    both warn on stderr instead of aborting before `git worktree prune`, and stale prunable worktrees are pruned.
# 8. `gh pr view` multi-line stderr `hint:` notices on exit 0 never corrupt JSON parsing (exercised on PR #301),
#    while non-zero `gh pr view` exit fails closed (exit 3, zero mutations) and surfaces captured stderr diagnostics.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MERGE_PR_SRC="${SCRIPT_DIR}/merge_pr.sh"

# Static guard: merge_pr.sh must never use `worktree remove --force`/`-f` or `rm -rf`.
if grep -Eq "worktree remove[[:space:]]+(--force|-f)|rm[[:space:]]+-rf" "$MERGE_PR_SRC"; then
  echo "[FAIL] merge_pr.sh must not use 'worktree remove --force'/'-f' or 'rm -rf'!" >&2
  exit 1
fi

TMP_ROOT="$(cd "$(mktemp -d /tmp/lexweir-merge-pr-test.XXXXXX)" && pwd -P)"
trap 'rm -rf "$TMP_ROOT"' EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/lexweir"
WT_77="${TMP_ROOT}/lexweir-issue-77"
UNRELATED_78="${TMP_ROOT}/lexweir-issue-78"
WT_79="${TMP_ROOT}/lexweir-issue-79"
WT_80="${TMP_ROOT}/lexweir-issue-80"
WT_81="${TMP_ROOT}/lexweir-issue-81"
WT_82="${TMP_ROOT}/lexweir-issue-82"
WT_83="${TMP_ROOT}/lexweir-issue-83"
WT_STALE_1="${TMP_ROOT}/lexweir-stale-prune-1"
WT_STALE_2="${TMP_ROOT}/lexweir-stale-prune-2"
STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
mkdir -p "$BARE_ORIGIN" "$WORK_REPO" "$UNRELATED_78" "$STUB_BIN"

# Unrelated sibling directory matching `Fixes #78` in PR #301 body (MUST NOT be deleted)
echo "do not delete" >"${UNRELATED_78}/important.txt"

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

  # Create a realistic clean sibling worktree & feature branch for issue #77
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
      cat >&2 <<'HINT'
hint: if you need to wait for this pull request, consider running with --watch
hint: gh wrapper notice: using cached host credentials
HINT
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
    303)
      cat <<JSON
{
  "number": 303,
  "state": "OPEN",
  "headRefOid": "\${STUB_PR303_SHA:?}",
  "headRefName": "feat/issue-79-dirty",
  "baseRefName": "main",
  "body": "Closes #79\nCloses #80",
  "labels": [{"name": "auto-reviewed:low-risk"}]
}
JSON
      exit 0
      ;;
    304)
      cat <<JSON
{
  "number": 304,
  "state": "OPEN",
  "headRefOid": "\${STUB_PR304_SHA:?}",
  "headRefName": "feat/issue-81-remote-fail",
  "baseRefName": "main",
  "body": "Closes #81",
  "labels": [{"name": "auto-reviewed:low-risk"}]
}
JSON
      exit 0
      ;;
    305)
      cat <<JSON
{
  "number": 305,
  "state": "OPEN",
  "headRefOid": "\${STUB_PR305_SHA:?}",
  "headRefName": "feat/issue-82-diverge-prune",
  "baseRefName": "main",
  "body": "Closes #82",
  "labels": [{"name": "auto-reviewed:low-risk"}]
}
JSON
      exit 0
      ;;
    306)
      cat <<JSON
{
  "number": 306,
  "state": "OPEN",
  "headRefOid": "\${STUB_PR306_SHA:?}",
  "headRefName": "feat/issue-83-fetch-fail-prune",
  "baseRefName": "nonexistent-base-ref",
  "body": "Closes #83",
  "labels": [{"name": "auto-reviewed:low-risk"}]
}
JSON
      exit 0
      ;;
    307)
      echo "HTTP 502: Bad Gateway from GitHub API" >&2
      exit 1
      ;;
    *)
      echo "unexpected pr view: \$*" >&2
      exit 1
      ;;
  esac
fi

if [[ "\${1:-}" == "pr" && "\${2:-}" == "merge" ]]; then
  PR_NUM="\${3:-}"
  TARGET_SHA="${PR_SHA}"
  if [[ "\$PR_NUM" == "303" ]]; then
    TARGET_SHA="\${STUB_PR303_SHA:?}"
  elif [[ "\$PR_NUM" == "304" ]]; then
    TARGET_SHA="\${STUB_PR304_SHA:?}"
  elif [[ "\$PR_NUM" == "305" ]]; then
    TARGET_SHA="\${STUB_PR305_SHA:?}"
  elif [[ "\$PR_NUM" == "306" ]]; then
    TARGET_SHA="\${STUB_PR306_SHA:?}"
  fi
  # Simulate GitHub advancing origin/main to TARGET_SHA upon merge
  git --git-dir="${BARE_ORIGIN}" update-ref refs/heads/main "\${TARGET_SHA}"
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
if ! grep -Fq "headRefOid mismatch" <<<"$OUT1"; then
  echo "[FAIL] Case 1 expected headRefOid mismatch diagnostic (not JSON parse error), got: $OUT1" >&2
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

# Case 3: --dry-run prints plan with zero mutations, ignores fenced code block issue refs,
# and lists ONLY branch-matched worktrees (not unrelated ../lexweir-issue-78).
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
if grep -Fq "lexweir-issue-78" <<<"$OUT3"; then
  echo "[FAIL] Case 3 dry-run planned cleanup of unrelated directory lexweir-issue-78!" >&2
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
if [[ ! -d "$WT_77" || ! -f "${UNRELATED_78}/important.txt" ]]; then
  echo "[FAIL] Case 3 --dry-run deleted worktree or unrelated directory!" >&2
  exit 1
fi

# Case 4: Happy path merges without --delete-branch, removes clean matching worktree (no --force/rm -rf),
# preserves unrelated ../lexweir-issue-78 referenced in Fixes #78, deletes local & remote branch,
# cleans labels (excluding fenced refs), fast-forwards main, and prunes worktrees.
: >"$LOG_FILE"
ERR4="${TMP_ROOT}/case4.stderr"
OUT4="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 301 --sha "$PR_SHA" --method squash 2>"$ERR4"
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
  echo "[FAIL] Case 4 did not remove clean matching sibling worktree ${WT_77}!" >&2
  exit 1
fi
if [[ ! -f "${UNRELATED_78}/important.txt" ]]; then
  echo "[FAIL] Case 4 deleted unrelated directory ${UNRELATED_78} referenced only in Fixes #78!" >&2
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

# Case 5: Dirty matching worktree is preserved with WARNING (and local branch kept),
# while an unrelated worktree on another branch referenced in `Closes #80` is also untouched.
(
  cd "$WORK_REPO"
  git worktree add "$WT_79" -b feat/issue-79-dirty origin/main >/dev/null 2>&1
  (
    cd "$WT_79"
    echo "feature 79" >feature79.txt
    git add feature79.txt
    git commit -m "feat: implement issue 79" >/dev/null 2>&1
    git push origin feat/issue-79-dirty >/dev/null 2>&1
    # Leave uncommitted/untracked changes in the matching worktree
    echo "wip local edits" >wip-untracked.txt
  )
  git worktree add "$WT_80" -b feat/issue-80-other origin/main >/dev/null 2>&1
)
PR303_SHA="$(git -C "$WT_79" rev-parse HEAD)"

: >"$LOG_FILE"
ERR5="${TMP_ROOT}/case5.stderr"
OUT5="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_PR303_SHA="$PR303_SHA" \
    bash scripts/agent/merge_pr.sh --pr 303 --sha "$PR303_SHA" --method squash 2>"$ERR5"
)"
if ! grep -Fq "WARNING:" "$ERR5" || ! grep -Fq "dirty worktree" "$ERR5" || ! grep -Fq "$WT_79" "$ERR5"; then
  echo "[FAIL] Case 5 expected WARNING on stderr mentioning dirty worktree ${WT_79}, got:" >&2
  cat "$ERR5" >&2
  exit 1
fi
if [[ ! -f "${WT_79}/wip-untracked.txt" ]]; then
  echo "[FAIL] Case 5 destroyed dirty matching worktree ${WT_79}!" >&2
  exit 1
fi
if [[ ! -d "$WT_80" ]]; then
  echo "[FAIL] Case 5 deleted unrelated worktree ${WT_80} referenced only via Closes #80!" >&2
  exit 1
fi
if ! git -C "$WORK_REPO" show-ref --verify --quiet refs/heads/feat/issue-79-dirty; then
  echo "[FAIL] Case 5 deleted local branch feat/issue-79-dirty while still checked out in dirty worktree!" >&2
  exit 1
fi
if git --git-dir="$BARE_ORIGIN" show-ref --verify --quiet refs/heads/feat/issue-79-dirty; then
  echo "[FAIL] Case 5 did not delete remote branch feat/issue-79-dirty on origin!" >&2
  exit 1
fi
if ! grep -Fq "issue edit 79 --remove-label in-progress" "$LOG_FILE" || \
   ! grep -Fq "issue edit 80 --remove-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 5 did not remove in-progress labels from linked issues #79 and #80!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 6: Remote branch deletion failure surfaces a clear WARNING on stderr.
(
  cd "$WORK_REPO"
  git worktree add "$WT_81" -b feat/issue-81-remote-fail origin/main >/dev/null 2>&1
  (
    cd "$WT_81"
    echo "feature 81" >feature81.txt
    git add feature81.txt
    git commit -m "feat: implement issue 81" >/dev/null 2>&1
    git push origin feat/issue-81-remote-fail >/dev/null 2>&1
  )
)
PR304_SHA="$(git -C "$WT_81" rev-parse HEAD)"

cat >"${BARE_ORIGIN}/hooks/pre-receive" <<'EOF'
#!/usr/bin/env bash
while read -r _old new ref; do
  if [[ "$ref" == "refs/heads/feat/issue-81-remote-fail" && "$new" == "0000000000000000000000000000000000000000" ]]; then
    echo "protected remote ref cannot be deleted" >&2
    exit 1
  fi
done
exit 0
EOF
chmod +x "${BARE_ORIGIN}/hooks/pre-receive"

: >"$LOG_FILE"
ERR6="${TMP_ROOT}/case6.stderr"
OUT6="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_PR304_SHA="$PR304_SHA" \
    bash scripts/agent/merge_pr.sh --pr 304 --sha "$PR304_SHA" --method squash 2>"$ERR6"
)"
if [[ -e "$WT_81" ]]; then
  echo "[FAIL] Case 6 did not remove clean matching worktree ${WT_81}!" >&2
  exit 1
fi
if git -C "$WORK_REPO" show-ref --verify --quiet refs/heads/feat/issue-81-remote-fail; then
  echo "[FAIL] Case 6 did not delete local branch feat/issue-81-remote-fail!" >&2
  exit 1
fi
if ! grep -Fq "WARNING:" "$ERR6" || ! grep -Fq "origin/feat/issue-81-remote-fail" "$ERR6"; then
  echo "[FAIL] Case 6 did not surface WARNING on stderr when remote branch deletion failed! stderr:" >&2
  cat "$ERR6" >&2
  exit 1
fi

# Case 7a: Diverged local `main` causes `git merge --ff-only` to fail -> warns on stderr, still runs `git worktree prune`.
(
  cd "$WORK_REPO"
  git worktree add "$WT_82" -b feat/issue-82-diverge-prune origin/main >/dev/null 2>&1
  (
    cd "$WT_82"
    echo "feature 82" >feature82.txt
    git add feature82.txt
    git commit -m "feat: implement issue 82" >/dev/null 2>&1
    git push origin feat/issue-82-diverge-prune >/dev/null 2>&1
  )
  # Create a stale prunable worktree entry (directory deleted without `git worktree remove`)
  git worktree add "$WT_STALE_1" -b feat/stale-prune-1 origin/main >/dev/null 2>&1
  rm -rf "$WT_STALE_1"
  # Diverge local `main` with a local-only commit so `git merge --ff-only origin/main` MUST fail
  echo "local diverged commit" >local-diverged.txt
  git add local-diverged.txt
  git commit -m "local: diverge main" >/dev/null 2>&1
)
PR305_SHA="$(git -C "$WT_82" rev-parse HEAD)"

if ! git -C "$WORK_REPO" worktree list --porcelain | grep -Fq "lexweir-stale-prune-1"; then
  echo "[FAIL] Case 7a setup failed: expected stale prunable worktree entry before merge_pr.sh" >&2
  exit 1
fi

: >"$LOG_FILE"
ERR7A="${TMP_ROOT}/case7a.stderr"
set +e
OUT7A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_PR305_SHA="$PR305_SHA" \
    bash scripts/agent/merge_pr.sh --pr 305 --sha "$PR305_SHA" --method squash 2>"$ERR7A"
)"
RC7A=$?
set -e
if [[ "$RC7A" -ne 0 ]]; then
  echo "[FAIL] Case 7a merge_pr.sh aborted (rc=${RC7A}) on diverged main fast-forward failure instead of warning and pruning! stderr:" >&2
  cat "$ERR7A" >&2
  exit 1
fi
if ! grep -Fq "WARNING:" "$ERR7A" || ! grep -Fq "Failed to fast-forward local 'main'" "$ERR7A"; then
  echo "[FAIL] Case 7a expected WARNING on stderr for diverged main fast-forward failure! stderr:" >&2
  cat "$ERR7A" >&2
  exit 1
fi
if [[ -e "$WT_82" ]]; then
  echo "[FAIL] Case 7a did not remove clean matching worktree ${WT_82}!" >&2
  exit 1
fi
if git -C "$WORK_REPO" worktree list --porcelain | grep -Fq "lexweir-stale-prune-1"; then
  echo "[FAIL] Case 7a did NOT execute 'git worktree prune' after fast-forward failure! Worktrees:" >&2
  git -C "$WORK_REPO" worktree list --porcelain >&2
  exit 1
fi

# Case 7b: Unreachable base ref `git fetch` failure -> warns on stderr, still runs `git worktree prune`.
(
  cd "$WORK_REPO"
  git worktree add "$WT_83" -b feat/issue-83-fetch-fail-prune origin/main >/dev/null 2>&1
  (
    cd "$WT_83"
    echo "feature 83" >feature83.txt
    git add feature83.txt
    git commit -m "feat: implement issue 83" >/dev/null 2>&1
    git push origin feat/issue-83-fetch-fail-prune >/dev/null 2>&1
  )
  git worktree add "$WT_STALE_2" -b feat/stale-prune-2 origin/main >/dev/null 2>&1
  rm -rf "$WT_STALE_2"
)
PR306_SHA="$(git -C "$WT_83" rev-parse HEAD)"

: >"$LOG_FILE"
ERR7B="${TMP_ROOT}/case7b.stderr"
set +e
OUT7B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_PR306_SHA="$PR306_SHA" \
    bash scripts/agent/merge_pr.sh --pr 306 --sha "$PR306_SHA" --method squash 2>"$ERR7B"
)"
RC7B=$?
set -e
if [[ "$RC7B" -ne 0 ]]; then
  echo "[FAIL] Case 7b merge_pr.sh aborted (rc=${RC7B}) on base fetch failure instead of warning and pruning! stderr:" >&2
  cat "$ERR7B" >&2
  exit 1
fi
if ! grep -Fq "WARNING:" "$ERR7B" || ! grep -Fq "Failed to fetch 'origin/nonexistent-base-ref'" "$ERR7B"; then
  echo "[FAIL] Case 7b expected WARNING on stderr for base fetch failure! stderr:" >&2
  cat "$ERR7B" >&2
  exit 1
fi
if git -C "$WORK_REPO" worktree list --porcelain | grep -Fq "lexweir-stale-prune-2"; then
  echo "[FAIL] Case 7b did NOT execute 'git worktree prune' after fetch failure! Worktrees:" >&2
  git -C "$WORK_REPO" worktree list --porcelain >&2
  exit 1
fi

# Case 8: Non-zero `gh pr view` exit fails closed (exit 3, zero mutations) and surfaces captured stderr diagnostics.
: >"$LOG_FILE"
set +e
OUT8="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/merge_pr.sh --pr 307 --sha "$PR_SHA" 2>&1
)"
RC8=$?
set -e
if [[ "$RC8" -ne 3 ]]; then
  echo "[FAIL] Case 8 expected exit 3 on gh pr view API failure, got rc=$RC8 out=$OUT8" >&2
  exit 1
fi
if ! grep -Fq "HTTP 502: Bad Gateway from GitHub API" <<<"$OUT8"; then
  echo "[FAIL] Case 8 expected captured stderr diagnostic in ERROR output, got: $OUT8" >&2
  exit 1
fi
if grep -Eq "^(pr merge|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 8 mutated PR/issue despite gh pr view API failure! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

echo "[PASS] merge_pr_test.sh verified SHA mismatch fail-closed, closed PR fail-closed, stderr-isolated gh JSON parsing & API-error diagnostics, fenced-code-block filtering, --dry-run, branch-matched clean worktree removal (no --force/rm -rf), dirty worktree preservation with warning, unrelated Closes path preservation, remote delete error warning, linked-issue untagging, local main fast-forward, and reliable git worktree prune on fetch/ff-only failure."
