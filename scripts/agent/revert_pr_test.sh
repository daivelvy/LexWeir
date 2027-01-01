#!/usr/bin/env bash
set -euo pipefail

# Deterministic offline regression test suite for scripts/agent/revert_pr.sh:
# - Static safety guard: revert_pr.sh never pushes directly to `main`, never calls `gh pr merge`, never passes `--admin`.
# - Real local bare origin + work repository with:
#     * PR #401: single-parent squash commit (`Closes #51`, `Fixes #52`, plus fenced `Closes #999`).
#     * PR #402: two-parent `--no-ff` merge commit (`Resolves #53`).
#     * PR #403: commit that cleanly conflicts with a subsequent commit on `main`.
# 1. Non-Chinese `--reason` (including Chinese hidden inside inline backticks) fails closed (exit 3, zero gh/git mutations).
# 2. Non-MERGED PR (`OPEN`), missing `mergeCommit.oid`, and `gh pr view` API failure fail closed (exit 3, zero mutations)
#    while tolerating multi-line `hint:` stderr noise on exit 0.
# 3. `--dry-run` accurately detects `single-parent` (parent=1) vs `merge-parent-1` (parent=2) and linked issues
#    (ignoring fenced code blocks) with zero branches, zero PRs, and zero worktrees created.
# 4. Happy path (single-parent squash commit PR #401): creates `revert/pr-401-<short-sha>` in isolated temp worktree,
#    pushes ONLY the revert branch (never touches `origin/main`), opens Chinese Revert PR WITHOUT `Closes #` auto-close
#    keywords, reopens #51 & #52 with Chinese reason + Revert PR link comment, restores `ready` & removes `in-progress`
#    (ignoring fenced #999), and leaves 0 leftover worktrees or local revert branches.
# 5. Happy path (two-parent merge commit PR #402): auto-runs `git revert -m 1`, reverts merge payload cleanly,
#    reopens #53, leaves `origin/main` untouched and 0 leftover worktrees.
# 6. Merge conflict on PR #403: aborts safely with exit 4, prints conflict path, removes temp worktree & local branch,
#    and performs zero remote push / PR create / Issue reopen mutations.
# 7. Existing remote revert branch for PR #401 fails closed (exit 3, zero duplicate mutations).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REVERT_PR_SRC="${SCRIPT_DIR}/revert_pr.sh"

if [[ ! -x "$REVERT_PR_SRC" ]]; then
  echo "[FAIL] scripts/agent/revert_pr.sh is missing or not executable" >&2
  exit 1
fi

# Static safety guard: never directly push to main, never self-merge, never bypass rulesets with --admin
if grep -Eq "git .*push[[:space:]]+.*origin[[:space:]]+main|gh[[:space:]]+pr[[:space:]]+merge|--admin" "$REVERT_PR_SRC"; then
  echo "[FAIL] revert_pr.sh violated branch-protection red line (direct main push / gh pr merge / --admin)!" >&2
  exit 1
fi

TMP_ROOT="$(cd "$(mktemp -d /tmp/lexweir-revert-pr-test.XXXXXX)" && pwd -P)"
trap 'rm -rf "$TMP_ROOT"' EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/lexweir"
STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
CAPTURE_DIR="${TMP_ROOT}/captures"
mkdir -p "$BARE_ORIGIN" "$WORK_REPO" "$STUB_BIN" "$CAPTURE_DIR"

git init --bare "$BARE_ORIGIN" >/dev/null 2>&1
git init "$WORK_REPO" >/dev/null 2>&1
(
  cd "$WORK_REPO"
  git config user.email "test@lexweir.local"
  git config user.name "LexWeir Test"
  git remote add origin "$BARE_ORIGIN"
  mkdir -p scripts/agent src
  cp "$REVERT_PR_SRC" scripts/agent/revert_pr.sh
  chmod +x scripts/agent/revert_pr.sh
  echo "line1-base" >src/shared.txt
  echo "seed" >README.md
  git add .
  git commit -m "seed: initial main" >/dev/null 2>&1
  git branch -M main
  git push -u origin main >/dev/null 2>&1

  # Commit for PR #401: single-parent squash commit
  echo "feature 401 content" >src/feature401.txt
  git add src/feature401.txt
  git commit -m "feat: squash commit for PR #401" >/dev/null 2>&1
  git rev-parse HEAD >"${TMP_ROOT}/sha_401"

  # Commit for PR #402: real two-parent --no-ff merge commit
  git checkout -b tmp/pr-402 >/dev/null 2>&1
  echo "feature 402 content" >src/feature402.txt
  git add src/feature402.txt
  git commit -m "feat: branch commit for PR #402" >/dev/null 2>&1
  git checkout main >/dev/null 2>&1
  git merge --no-ff tmp/pr-402 -m "Merge pull request #402 from daivelvy/tmp/pr-402" >/dev/null 2>&1
  git rev-parse HEAD >"${TMP_ROOT}/sha_402"
  git branch -D tmp/pr-402 >/dev/null 2>&1

  # Commit for PR #403 + later conflicting edit on the same line of src/shared.txt
  echo "line1-from-pr-403" >src/shared.txt
  git add src/shared.txt
  git commit -m "feat: commit for PR #403" >/dev/null 2>&1
  git rev-parse HEAD >"${TMP_ROOT}/sha_403"

  echo "line1-overwritten-later-by-pr-404" >src/shared.txt
  git add src/shared.txt
  git commit -m "feat: overwrite same line to force revert conflict on #403" >/dev/null 2>&1

  git push origin main >/dev/null 2>&1
)

SHA_401="$(cat "${TMP_ROOT}/sha_401")"
SHA_402="$(cat "${TMP_ROOT}/sha_402")"
SHA_403="$(cat "${TMP_ROOT}/sha_403")"
ORIGIN_MAIN_BEFORE="$(git --git-dir="$BARE_ORIGIN" rev-parse refs/heads/main)"

cat >"${STUB_BIN}/gh" <<EOF
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="\${STUB_GH_LOG:?}"
CAPTURE_DIR="\${STUB_CAPTURE_DIR:?}"
echo "\$*" >>"\$LOG_FILE"

if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" ]]; then
  PR_NUM="\${3:-}"
  case "\$PR_NUM" in
    401)
      cat >&2 <<'HINT'
hint: gh wrapper notice: cached session active
hint: extra stderr line must not pollute JSON
HINT
      cat <<JSON
{
  "number": 401,
  "title": "feat(net): 引入高风险流控策略",
  "url": "https://github.com/daivelvy/LexWeir/pull/401",
  "state": "MERGED",
  "baseRefName": "main",
  "mergeCommit": {"oid": "${SHA_401}"},
  "body": "## 1. Summary\nCloses #51\nFixes #52\n\n\`\`\`text\n示例文档：Closes #999\n\`\`\`\n\n~~~\nResolves #998\n~~~"
}
JSON
      exit 0
      ;;
    402)
      cat <<JSON
{
  "number": 402,
  "title": "feat(policy): 多亲合并提交测试",
  "url": "https://github.com/daivelvy/LexWeir/pull/402",
  "state": "MERGED",
  "baseRefName": "main",
  "mergeCommit": {"oid": "${SHA_402}"},
  "body": "## 1. Summary\nResolves #53"
}
JSON
      exit 0
      ;;
    403)
      cat <<JSON
{
  "number": 403,
  "title": "feat(core): 必然触发回滚冲突的变更",
  "url": "https://github.com/daivelvy/LexWeir/pull/403",
  "state": "MERGED",
  "baseRefName": "main",
  "mergeCommit": {"oid": "${SHA_403}"},
  "body": "## 1. Summary\nCloses #54"
}
JSON
      exit 0
      ;;
    404)
      cat <<JSON
{
  "number": 404,
  "title": "feat(open): 未合入的开放 PR",
  "url": "https://github.com/daivelvy/LexWeir/pull/404",
  "state": "OPEN",
  "baseRefName": "main",
  "mergeCommit": {"oid": "${SHA_401}"},
  "body": "Closes #55"
}
JSON
      exit 0
      ;;
    405)
      cat <<JSON
{
  "number": 405,
  "title": "feat(missing-oid): 缺失 mergeCommit 的异常 PR",
  "url": "https://github.com/daivelvy/LexWeir/pull/405",
  "state": "MERGED",
  "baseRefName": "main",
  "mergeCommit": null,
  "body": "Closes #56"
}
JSON
      exit 0
      ;;
    406)
      echo "HTTP 502: Bad Gateway while querying PR #406" >&2
      exit 1
      ;;
    *)
      echo "unexpected pr view: \$*" >&2
      exit 1
      ;;
  esac
fi

if [[ "\${1:-}" == "pr" && "\${2:-}" == "create" ]]; then
  shift 2
  HEAD_BR=""
  TITLE_ARG=""
  BODY_PATH=""
  while [[ \$# -gt 0 ]]; do
    case "\$1" in
      --head) HEAD_BR="\${2:-}"; shift 2 ;;
      --title) TITLE_ARG="\${2:-}"; shift 2 ;;
      --body-file) BODY_PATH="\${2:-}"; shift 2 ;;
      *) shift ;;
    esac
  done
  SAFE_NAME="\$(printf '%s' "\$HEAD_BR" | tr '/' '_')"
  printf '%s\n' "\$TITLE_ARG" >"\${CAPTURE_DIR}/pr_title_\${SAFE_NAME}.txt"
  if [[ -n "\$BODY_PATH" && -f "\$BODY_PATH" ]]; then
    cp "\$BODY_PATH" "\${CAPTURE_DIR}/pr_body_\${SAFE_NAME}.md"
  fi
  echo "hint: creating pull request on GitHub" >&2
  echo "https://github.com/daivelvy/LexWeir/pull/900"
  exit 0
fi

if [[ "\${1:-}" == "issue" && "\${2:-}" == "reopen" ]]; then
  exit 0
fi

if [[ "\${1:-}" == "issue" && "\${2:-}" == "comment" ]]; then
  ISS="\${3:-}"
  shift 3
  while [[ \$# -gt 0 ]]; do
    case "\$1" in
      --body-file)
        cp "\${2:-}" "\${CAPTURE_DIR}/issue_comment_\${ISS}.md"
        shift 2
        ;;
      *) shift ;;
    esac
  done
  exit 0
fi

if [[ "\${1:-}" == "issue" && "\${2:-}" == "edit" ]]; then
  exit 0
fi

echo "unexpected gh invocation: \$*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# ---------------------------------------------------------------------------
# Case 1: Non-Chinese --reason fails closed (exit 3, zero gh calls)
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
set +e
OUT1A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 401 --reason "regression in nightly" 2>&1
)"
RC1A=$?
OUT1B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 401 --reason "\`全部中文躲在反引号里\` bug" 2>&1
)"
RC1B=$?
set -e

if [[ "$RC1A" -ne 3 || "$RC1B" -ne 3 ]]; then
  echo "[FAIL] Case 1 expected exit 3 on non-Chinese --reason (got 1a=${RC1A}, 1b=${RC1B})" >&2
  exit 1
fi
if [[ -s "$LOG_FILE" ]]; then
  echo "[FAIL] Case 1 invoked gh despite non-Chinese --reason! Log:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 2: Non-MERGED PR, missing mergeCommit.oid, and API failure -> exit 3
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
set +e
OUT2A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 404 --reason "发现未合入回归需要拦截" 2>&1
)"
RC2A=$?
OUT2B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 405 --reason "缺失合并提交哈希拦截测试" 2>&1
)"
RC2B=$?
OUT2C="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 406 --reason "验证远端接口报错闭锁" 2>&1
)"
RC2C=$?
set -e

if [[ "$RC2A" -ne 3 || "$RC2B" -ne 3 || "$RC2C" -ne 3 ]]; then
  echo "[FAIL] Case 2 expected exit 3 (got 2a=${RC2A}, 2b=${RC2B}, 2c=${RC2C})" >&2
  exit 1
fi
if ! grep -Fq "仅允许回滚 'MERGED' 状态的 PR" <<<"$OUT2A"; then
  echo "[FAIL] Case 2a expected MERGED state rejection diagnostic, got: $OUT2A" >&2
  exit 1
fi
if ! grep -Fq "缺少有效的 mergeCommit.oid" <<<"$OUT2B"; then
  echo "[FAIL] Case 2b expected missing mergeCommit.oid diagnostic, got: $OUT2B" >&2
  exit 1
fi
if ! grep -Fq "HTTP 502: Bad Gateway while querying PR #406" <<<"$OUT2C"; then
  echo "[FAIL] Case 2c did not surface captured gh stderr diagnostic: $OUT2C" >&2
  exit 1
fi
if grep -Eq "^(pr create|issue reopen|issue comment|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 2 performed remote mutations despite fail-closed validation!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 3: --dry-run distinguishes single-parent (#401) vs merge-parent-1 (#402)
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
DRY_401="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 401 --reason "预演单亲回滚流程" --dry-run
)"
DRY_402="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 402 --reason "预演多亲合并提交回滚" --dry-run
)"

SHORT_401="${SHA_401:0:8}"
SHORT_402="${SHA_402:0:8}"

if ! grep -Fq "DRY_RUN=1" <<<"$DRY_401" || \
   ! grep -Fq "REVERT_MODE=single-parent" <<<"$DRY_401" || \
   ! grep -Fq "PARENT_COUNT=1" <<<"$DRY_401" || \
   ! grep -Fq "REVERT_BRANCH=revert/pr-401-${SHORT_401}" <<<"$DRY_401" || \
   ! grep -Fq "LINKED_ISSUES=51,52" <<<"$DRY_401"; then
  echo "[FAIL] Case 3a dry-run output mismatch for single-parent #401:" >&2
  printf '%s\n' "$DRY_401" >&2
  exit 1
fi
if grep -Eq "999|998" <<<"$DRY_401"; then
  echo "[FAIL] Case 3a parsed fenced code block issue refs!" >&2
  exit 1
fi
if ! grep -Fq "REVERT_MODE=merge-parent-1" <<<"$DRY_402" || \
   ! grep -Fq "PARENT_COUNT=2" <<<"$DRY_402" || \
   ! grep -Fq "REVERT_BRANCH=revert/pr-402-${SHORT_402}" <<<"$DRY_402" || \
   ! grep -Fq "LINKED_ISSUES=53" <<<"$DRY_402"; then
  echo "[FAIL] Case 3b dry-run output mismatch for merge commit #402:" >&2
  printf '%s\n' "$DRY_402" >&2
  exit 1
fi
if grep -Eq "^(pr create|issue reopen|issue comment|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 3 --dry-run executed write gh calls!" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 4: Happy path — single-parent squash commit PR #401 full revert closure
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
OUT4="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 401 --reason "夜间巡检发现网关流控逻辑回归需紧急回滚"
)"

BR_401="revert/pr-401-${SHORT_401}"
if ! grep -Fq "REVERT_PR_URL=https://github.com/daivelvy/LexWeir/pull/900" <<<"$OUT4" || \
   ! grep -Fq "REVERT_BRANCH=${BR_401}" <<<"$OUT4" || \
   ! grep -Fq "REVERT_MODE=single-parent" <<<"$OUT4" || \
   ! grep -Fq "REOPENED_ISSUES=51,52" <<<"$OUT4"; then
  echo "[FAIL] Case 4 unexpected stdout:" >&2
  printf '%s\n' "$OUT4" >&2
  exit 1
fi

# origin/main MUST remain untouched
if [[ "$(git --git-dir="$BARE_ORIGIN" rev-parse refs/heads/main)" != "$ORIGIN_MAIN_BEFORE" ]]; then
  echo "[FAIL] Case 4 mutated origin/main directly (violated branch protection)!" >&2
  exit 1
fi

# Remote revert branch must exist and have cleanly removed src/feature401.txt
if ! git --git-dir="$BARE_ORIGIN" show-ref --verify --quiet "refs/heads/${BR_401}"; then
  echo "[FAIL] Case 4 did not push remote branch ${BR_401}!" >&2
  exit 1
fi
if git --git-dir="$BARE_ORIGIN" ls-tree -r --name-only "refs/heads/${BR_401}" | grep -Fqx "src/feature401.txt"; then
  echo "[FAIL] Case 4 revert commit on ${BR_401} did not revert src/feature401.txt!" >&2
  exit 1
fi

# Verify Revert PR body is Chinese and contains NO auto-closing Closes/Fixes/Resolves #N keywords
SAFE_401="$(printf '%s' "$BR_401" | tr '/' '_')"
PR_BODY_401="${CAPTURE_DIR}/pr_body_${SAFE_401}.md"
if [[ ! -s "$PR_BODY_401" ]]; then
  echo "[FAIL] Case 4 did not pass --body-file to gh pr create" >&2
  exit 1
fi
if grep -Eiq "\b(close[sd]?|fix(e[sd])?|resolve[sd]?)[[:space:]]*:?[[:space:]]*#[0-9]+" "$PR_BODY_401"; then
  echo "[FAIL] Case 4 Revert PR body contained Closes/Fixes/Resolves #N which would re-close reopened issues on merge!" >&2
  cat "$PR_BODY_401" >&2
  exit 1
fi
if ! grep -Fq "夜间巡检发现网关流控逻辑回归需紧急回滚" "$PR_BODY_401"; then
  echo "[FAIL] Case 4 Revert PR body missing Chinese reason!" >&2
  exit 1
fi

# Verify linked issues #51 and #52 were reopened, commented with reason + PR URL, and labeled ready (minus in-progress),
# while fenced #999 / #998 were untouched.
for iss in 51 52; do
  if ! grep -Fq "issue reopen ${iss}" "$LOG_FILE" || \
     ! grep -Fq "issue edit ${iss} --add-label ready" "$LOG_FILE" || \
     ! grep -Fq "issue edit ${iss} --remove-label in-progress" "$LOG_FILE"; then
    echo "[FAIL] Case 4 missing reopen/label commands for issue #${iss}. Log:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
  if ! grep -Fq "夜间巡检发现网关流控逻辑回归需紧急回滚" "${CAPTURE_DIR}/issue_comment_${iss}.md" || \
     ! grep -Fq "https://github.com/daivelvy/LexWeir/pull/900" "${CAPTURE_DIR}/issue_comment_${iss}.md"; then
    echo "[FAIL] Case 4 comment for issue #${iss} missing Chinese reason or Revert PR URL!" >&2
    cat "${CAPTURE_DIR}/issue_comment_${iss}.md" >&2
    exit 1
  fi
done
if grep -Eq "issue (reopen|comment|edit) (999|998)\b" "$LOG_FILE"; then
  echo "[FAIL] Case 4 touched fenced code block issues #999/#998!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Zero leftover temporary worktrees or local revert branch
WT_COUNT_4="$(git -C "$WORK_REPO" worktree list --porcelain | grep -c '^worktree ')"
if [[ "$WT_COUNT_4" -ne 1 ]]; then
  echo "[FAIL] Case 4 left temporary worktree behind (count=${WT_COUNT_4})!" >&2
  git -C "$WORK_REPO" worktree list --porcelain >&2
  exit 1
fi
if git -C "$WORK_REPO" show-ref --verify --quiet "refs/heads/${BR_401}"; then
  echo "[FAIL] Case 4 left temporary local branch ${BR_401} behind!" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 5: Happy path — two-parent merge commit PR #402 (`git revert -m 1`)
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
OUT5="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 402 --reason "策略层合并提交引发权限回退需立即回滚"
)"

BR_402="revert/pr-402-${SHORT_402}"
if ! grep -Fq "REVERT_MODE=merge-parent-1" <<<"$OUT5" || \
   ! grep -Fq "REVERT_BRANCH=${BR_402}" <<<"$OUT5" || \
   ! grep -Fq "REOPENED_ISSUES=53" <<<"$OUT5"; then
  echo "[FAIL] Case 5 unexpected stdout for multi-parent merge commit:" >&2
  printf '%s\n' "$OUT5" >&2
  exit 1
fi
if git --git-dir="$BARE_ORIGIN" ls-tree -r --name-only "refs/heads/${BR_402}" | grep -Fqx "src/feature402.txt"; then
  echo "[FAIL] Case 5 merge-parent-1 revert did not remove src/feature402.txt!" >&2
  exit 1
fi
if [[ "$(git --git-dir="$BARE_ORIGIN" rev-parse refs/heads/main)" != "$ORIGIN_MAIN_BEFORE" ]]; then
  echo "[FAIL] Case 5 mutated origin/main directly!" >&2
  exit 1
fi
if ! grep -Fq "issue reopen 53" "$LOG_FILE" || ! grep -Fq "issue edit 53 --add-label ready" "$LOG_FILE"; then
  echo "[FAIL] Case 5 did not reopen and re-arm issue #53!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 6: Merge conflict on PR #403 -> exit 4, clean temp worktree/branch, zero mutations
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
set +e
OUT6="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 403 --reason "验证回滚冲突安全退出与临时目录零残留" 2>&1
)"
RC6=$?
set -e

SHORT_403="${SHA_403:0:8}"
BR_403="revert/pr-403-${SHORT_403}"

if [[ "$RC6" -ne 4 ]]; then
  echo "[FAIL] Case 6 expected exit 4 on revert conflict, got rc=${RC6} out=${OUT6}" >&2
  exit 1
fi
if ! grep -Fq "src/shared.txt" <<<"$OUT6"; then
  echo "[FAIL] Case 6 conflict stderr output missing conflicting file path src/shared.txt: $OUT6" >&2
  exit 1
fi
if grep -Eq "^(pr create|issue reopen|issue comment|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 6 performed remote PR/issue mutations despite revert conflict!" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if git --git-dir="$BARE_ORIGIN" show-ref --verify --quiet "refs/heads/${BR_403}"; then
  echo "[FAIL] Case 6 pushed remote branch ${BR_403} despite revert conflict!" >&2
  exit 1
fi
if git -C "$WORK_REPO" show-ref --verify --quiet "refs/heads/${BR_403}"; then
  echo "[FAIL] Case 6 left local branch ${BR_403} behind after conflict!" >&2
  exit 1
fi
WT_COUNT_6="$(git -C "$WORK_REPO" worktree list --porcelain | grep -c '^worktree ')"
if [[ "$WT_COUNT_6" -ne 1 ]]; then
  echo "[FAIL] Case 6 left temporary worktree behind after conflict (count=${WT_COUNT_6})!" >&2
  git -C "$WORK_REPO" worktree list --porcelain >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 7: Existing remote revert branch fails closed (exit 3, zero mutations)
# ---------------------------------------------------------------------------
: >"$LOG_FILE"
set +e
OUT7="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURE_DIR="$CAPTURE_DIR" \
    bash scripts/agent/revert_pr.sh --pr 401 --reason "重复回滚同分支应当被安全拦截" 2>&1
)"
RC7=$?
set -e

if [[ "$RC7" -ne 3 ]]; then
  echo "[FAIL] Case 7 expected exit 3 when remote revert branch already exists, got rc=${RC7} out=${OUT7}" >&2
  exit 1
fi
if grep -Eq "^(pr create|issue reopen|issue comment|issue edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 7 executed mutations despite existing remote revert branch!" >&2
  exit 1
fi

echo "[PASS] revert_pr_test.sh verified static branch-protection red lines, non-Chinese --reason fail-closed (exit 3), non-MERGED / missing-oid / API-error fail-closed with stderr isolation, --dry-run single-parent & merge-parent-1 detection, clean squash & merge-commit isolated worktree revert + Chinese Revert PR creation (without Closes # auto-close) + linked issue reopen/comment/ready restoration, conflict abort (exit 4) with 0 leftover worktrees/branches, and duplicate remote revert branch guard."
