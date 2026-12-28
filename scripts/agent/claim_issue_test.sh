#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/claim_issue.sh:
# 1. Existing local branch fails BEFORE mutating GitHub labels (zero `gh issue edit` calls).
# 2. `git worktree add` failure triggers automatic label rollback (`--remove-label in-progress --add-label ready`).
# 3. `--issue <num>` rejects already `in-progress` issue (exit 4) unless `--force` is passed.
# 4. `--issue <num>` rejects non-OPEN issue (exit 3) with zero mutations.
# 5. Auto-pickup skips lower-numbered `ready` issues with open blockers (`Depends on #N`, `Blocked by #N`, `前置依赖 #N`),
#    ignores blocker references inside fenced code blocks (``` and ~~~),
#    claims the next unblocked `ready` issue (including one whose dependency is CLOSED),
#    and returns QUEUE_EMPTY=1 + ALL_BLOCKED=1 cleanly when all `ready` issues are blocked.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CLAIM_SRC="${SCRIPT_DIR}/claim_issue.sh"

TMP_ROOT="$(mktemp -d /tmp/lexweir-claim-issue-test.XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/lexweir"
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
  cp "$CLAIM_SRC" scripts/agent/claim_issue.sh
  chmod +x scripts/agent/claim_issue.sh
  echo "seed" >README.md
  git add .
  git commit -m "seed" >/dev/null 2>&1
  git branch -M main
  git push -u origin main >/dev/null 2>&1
)

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="${STUB_GH_LOG:?}"
echo "$*" >>"$LOG_FILE"

if [[ "${1:-}" == "issue" && "${2:-}" == "view" ]]; then
  NUM="${3:-}"
  case "$NUM" in
    50)
      echo '{"number":50,"title":"Existing Branch Task","state":"OPEN","labels":[{"name":"ready"}],"body":"Normal task"}'
      exit 0
      ;;
    51)
      echo '{"number":51,"title":"Rollback Worktree Failure Task","state":"OPEN","labels":[{"name":"ready"}],"body":"Normal task"}'
      exit 0
      ;;
    52)
      echo '{"number":52,"title":"Already Claimed Task","state":"OPEN","labels":[{"name":"in-progress"}],"body":"Already in progress"}'
      exit 0
      ;;
    53)
      echo '{"number":53,"title":"Closed Task","state":"CLOSED","labels":[],"body":"Done"}'
      exit 0
      ;;
    54)
      echo '{"number":54,"title":"Unlabeled Explicit Rollback Task","state":"OPEN","labels":[],"body":"Explicit claim without ready label"}'
      exit 0
      ;;
    *)
      echo "unexpected issue view: $*" >&2
      exit 1
      ;;
  esac
fi

if [[ "${1:-}" == "issue" && "${2:-}" == "list" ]]; then
  MODE="${STUB_LIST_MODE:-mixed}"
  if [[ "$*" == *"--label ready"* ]]; then
    if [[ "$MODE" == "all-blocked" ]]; then
      cat <<'JSON'
[
  {"number":60,"title":"Blocked By Open 59","state":"OPEN","labels":[{"name":"ready"}],"body":"Depends on #59"},
  {"number":61,"title":"Blocked By Chinese Dep 59","state":"OPEN","labels":[{"name":"ready"}],"body":"- **接口前置依赖**：需先合入 #59"}
]
JSON
    elif [[ "$MODE" == "fenced" ]]; then
      cat <<'JSON'
[
  {"number":63,"title":"Fenced Then Real Blocker","state":"OPEN","labels":[{"name":"ready"}],"body":"```markdown\nDepends on #999\n```\nReal blocker: Depends on #59"},
  {"number":64,"title":"Only Fenced Code Block Refs","state":"OPEN","labels":[{"name":"ready"}],"body":"Example only:\n```text\nDepends on #999\nBlocked by #59\n```\n~~~markdown\n前置依赖 #58\n~~~\nNo real blockers."}
]
JSON
    else
      cat <<'JSON'
[
  {"number":60,"title":"Blocked By Open 59","state":"OPEN","labels":[{"name":"ready"}],"body":"Depends on #59"},
  {"number":61,"title":"Blocked By Open 58","state":"OPEN","labels":[{"name":"ready"}],"body":"Blocked by #58"},
  {"number":62,"title":"Unblocked Closed Dep 10","state":"OPEN","labels":[{"name":"ready"}],"body":"Depends on #10 and self #62"}
]
JSON
    fi
    exit 0
  else
    # Open issues list: #58, #59, #999 are OPEN; #10 is NOT in open list (CLOSED)
    cat <<'JSON'
[
  {"number":58},
  {"number":59},
  {"number":60},
  {"number":61},
  {"number":62},
  {"number":63},
  {"number":64},
  {"number":999}
]
JSON
    exit 0
  fi
fi

if [[ "${1:-}" == "issue" && "${2:-}" == "edit" ]]; then
  exit 0
fi

echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# Case 1: Existing local branch fails BEFORE mutating GitHub labels (zero `gh issue edit` calls)
(
  cd "$WORK_REPO"
  git branch "feat/issue-50-existing-branch-task"
)
: >"$LOG_FILE"
set +e
OUT1="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 50 2>&1
)"
RC1=$?
set -e
if [[ "$RC1" -eq 0 ]]; then
  echo "[FAIL] Case 1 expected non-zero exit when local branch already exists, got 0: $OUT1" >&2
  exit 1
fi
if grep -Fq "issue edit" "$LOG_FILE"; then
  echo "[FAIL] Case 1 mutated GitHub labels despite pre-existing local branch! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 2: `git worktree add` failure triggers automatic label rollback (--remove-label in-progress --add-label ready)
REAL_GIT="$(command -v git)"
FAIL_GIT_BIN="${TMP_ROOT}/fail-git-bin"
mkdir -p "$FAIL_GIT_BIN"
cat >"${FAIL_GIT_BIN}/git" <<EOF
#!/usr/bin/env bash
if [[ "\${1:-}" == "worktree" && "\${2:-}" == "add" ]]; then
  echo "fatal: simulated git worktree add failure" >&2
  exit 128
fi
exec "${REAL_GIT}" "\$@"
EOF
chmod +x "${FAIL_GIT_BIN}/git"

: >"$LOG_FILE"
set +e
OUT2="$(
  cd "$WORK_REPO" &&
  PATH="${FAIL_GIT_BIN}:${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 51 2>&1
)"
RC2=$?
set -e
if [[ "$RC2" -eq 0 ]]; then
  echo "[FAIL] Case 2 expected non-zero exit when git worktree add fails, got 0: $OUT2" >&2
  exit 1
fi
if ! grep -Fq "issue edit 51 --remove-label ready --add-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 2 missing initial claim label edit. Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if ! grep -Fq "issue edit 51 --remove-label in-progress --add-label ready" "$LOG_FILE"; then
  echo "[FAIL] Case 2 did NOT roll back GitHub labels after git worktree add failure! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 2b: Explicit --issue WITHOUT `ready` label whose git worktree add fails must NOT fabricate `ready` on rollback
: >"$LOG_FILE"
set +e
OUT2B="$(
  cd "$WORK_REPO" &&
  PATH="${FAIL_GIT_BIN}:${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 54 2>&1
)"
RC2B=$?
set -e
if [[ "$RC2B" -eq 0 ]]; then
  echo "[FAIL] Case 2b expected non-zero exit when git worktree add fails, got 0: $OUT2B" >&2
  exit 1
fi
if ! grep -Fq "issue edit 54 --remove-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 2b did not remove in-progress on rollback! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi
if grep -Fq -- "--add-label ready" "$LOG_FILE"; then
  echo "[FAIL] Case 2b erroneously added 'ready' label to issue #54 that never had it! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 3a: --issue 52 (already in-progress) rejected with exit 4 and zero mutations
: >"$LOG_FILE"
set +e
OUT3A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 52 2>&1
)"
RC3A=$?
set -e
if [[ "$RC3A" -ne 4 ]]; then
  echo "[FAIL] Case 3a expected exit 4 for already in-progress issue without --force, got rc=$RC3A out=$OUT3A" >&2
  exit 1
fi
if grep -Fq "issue edit" "$LOG_FILE"; then
  echo "[FAIL] Case 3a mutated labels despite rejecting in-progress issue!" >&2
  exit 1
fi

# Case 3b: --issue 52 --force succeeds and creates worktree
: >"$LOG_FILE"
OUT3B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 52 --force
)"
if [[ ! -d "${TMP_ROOT}/lexweir-issue-52" ]]; then
  echo "[FAIL] Case 3b expected worktree ${TMP_ROOT}/lexweir-issue-52 to be created. Output: $OUT3B" >&2
  exit 1
fi

# Case 4: --issue 53 (CLOSED) rejected with exit 3 and zero mutations
: >"$LOG_FILE"
set +e
OUT4="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash scripts/agent/claim_issue.sh --issue 53 2>&1
)"
RC4=$?
set -e
if [[ "$RC4" -ne 3 ]]; then
  echo "[FAIL] Case 4 expected exit 3 for CLOSED issue, got rc=$RC4 out=$OUT4" >&2
  exit 1
fi
if grep -Fq "issue edit" "$LOG_FILE"; then
  echo "[FAIL] Case 4 mutated labels for CLOSED issue!" >&2
  exit 1
fi

# Case 5a: Auto-pickup skips #60 (Depends on #59) and #61 (Blocked by #58) and claims #62 (Depends on closed #10 + self #62)
: >"$LOG_FILE"
OUT5A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_LIST_MODE="mixed" \
    bash scripts/agent/claim_issue.sh
)"
if ! grep -Fq "SKIPPED_BLOCKED=#60 (waiting on #59)" <<<"$OUT5A"; then
  echo "[FAIL] Case 5a expected SKIPPED_BLOCKED=#60, got:\n$OUT5A" >&2
  exit 1
fi
if ! grep -Fq "SKIPPED_BLOCKED=#61 (waiting on #58)" <<<"$OUT5A"; then
  echo "[FAIL] Case 5a expected SKIPPED_BLOCKED=#61, got:\n$OUT5A" >&2
  exit 1
fi
if ! grep -Fq "ISSUE_NUMBER=62" <<<"$OUT5A"; then
  echo "[FAIL] Case 5a expected ISSUE_NUMBER=62, got:\n$OUT5A" >&2
  exit 1
fi
if [[ ! -d "${TMP_ROOT}/lexweir-issue-62" ]]; then
  echo "[FAIL] Case 5a expected worktree ${TMP_ROOT}/lexweir-issue-62 to exist." >&2
  exit 1
fi
if ! grep -Fq "issue edit 62 --remove-label ready --add-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 5a did not claim issue #62. Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 5b: All ready issues blocked -> QUEUE_EMPTY=1 and ALL_BLOCKED=1, exit 0, zero mutations
: >"$LOG_FILE"
OUT5B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_LIST_MODE="all-blocked" \
    bash scripts/agent/claim_issue.sh
)"
if ! grep -Fq "QUEUE_EMPTY=1" <<<"$OUT5B" || ! grep -Fq "ALL_BLOCKED=1" <<<"$OUT5B"; then
  echo "[FAIL] Case 5b expected QUEUE_EMPTY=1 and ALL_BLOCKED=1, got:\n$OUT5B" >&2
  exit 1
fi
if ! grep -Fq "SKIPPED_BLOCKED=#61 (waiting on #59)" <<<"$OUT5B"; then
  echo "[FAIL] Case 5b expected Chinese 前置依赖 blocker note for #61, got:\n$OUT5B" >&2
  exit 1
fi
if grep -Fq "issue edit" "$LOG_FILE"; then
  echo "[FAIL] Case 5b mutated labels when all issues were blocked!" >&2
  exit 1
fi

# Case 5c: Fenced code block `Depends on #999` / `Blocked by #59` / `前置依赖 #58` does NOT falsely block claiming #64,
# while a real `Depends on #59` AFTER a closed fence in #63 STILL blocks #63 (and ignores fenced #999).
: >"$LOG_FILE"
OUT5C="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_LIST_MODE="fenced" \
    bash scripts/agent/claim_issue.sh
)"
if ! grep -Fq "SKIPPED_BLOCKED=#63 (waiting on #59)" <<<"$OUT5C"; then
  echo "[FAIL] Case 5c expected #63 to be skipped only on real blocker #59 (ignoring fenced #999), got:\n$OUT5C" >&2
  exit 1
fi
if grep -Fq "#999" <<<"$OUT5C"; then
  echo "[FAIL] Case 5c leaked fenced #999 into blocker output:\n$OUT5C" >&2
  exit 1
fi
if grep -Fq "SKIPPED_BLOCKED=#64" <<<"$OUT5C"; then
  echo "[FAIL] Case 5c falsely blocked #64 on fenced code block refs:\n$OUT5C" >&2
  exit 1
fi
if ! grep -Fq "ISSUE_NUMBER=64" <<<"$OUT5C"; then
  echo "[FAIL] Case 5c expected ISSUE_NUMBER=64 to be claimed, got:\n$OUT5C" >&2
  exit 1
fi
if [[ ! -d "${TMP_ROOT}/lexweir-issue-64" ]]; then
  echo "[FAIL] Case 5c expected worktree ${TMP_ROOT}/lexweir-issue-64 to exist." >&2
  exit 1
fi
if ! grep -Fq "issue edit 64 --remove-label ready --add-label in-progress" "$LOG_FILE"; then
  echo "[FAIL] Case 5c did not claim issue #64. Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

echo "[PASS] claim_issue_test.sh verified pre-flight branch/state checks, worktree-failure label rollback, --force re-claim, fenced-code-block blocker filtering, and dependency-aware auto-pickup."
