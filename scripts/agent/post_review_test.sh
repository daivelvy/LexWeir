#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/post_review.sh:
# 1. Refuses --risk p1-defect, p1-manual-qa, AND p2 (exit 3, zero mutations) when PR carries 'stop-line-hit'.
# 2. Fails closed (exit 3, zero mutations) when gh pr view fails or returns invalid JSON for any state removing needs-human-review.
# 3. Allows --risk p0 on a 'stop-line-hit' PR, injects SHA marker, adds needs-human-review + blocked:p0, removes other states.
# 4. Allows --risk p1-defect on a clean PR, adds changes-requested, removes needs-human-review + blocked:p0 + ready-for-manual-qa + auto-reviewed:low-risk.
# 5. Allows --risk p1-manual-qa on a clean PR, adds ready-for-manual-qa, removes needs-human-review + blocked:p0 + changes-requested + auto-reviewed:low-risk.
# 6. Allows --risk p2 on a clean PR, adds auto-reviewed:low-risk, removes all other state labels, and avoids duplicating an existing SHA marker.
# 7. Supports legacy --risk p1 alias (keeps needs-human-review, removes blocked:p0 + changes-requested + ready-for-manual-qa + auto-reviewed:low-risk).
# 8. Fails closed (exit 3, zero mutations) when --body-file contains a stale SHA marker (!= --sha).
# 9. `gh pr view` multi-line stderr `hint:` notices on exit 0 never corrupt JSON label parsing (PR #201/#202),
#    while non-zero `gh pr view` exit still surfaces captured stderr diagnostics (PR #203); also fails closed
#    (exit 3, zero gh calls, including under --dry-run) when --body-file omits the mandatory LESSONS.md
#    assessment/conclusion (or hides the conclusion only inside fenced code blocks), and accepts all 4 canonical
#    LESSONS.md conclusion forms outside fenced code blocks (including inline backticks).
# 10. Fails closed (exit 3, zero gh calls, including under --dry-run) across p0 and p2 when --body-file is
#     written in English (< 8 Chinese characters in prose outside HTML comments, fenced code blocks, and inline
#     code spans), even when it contains a valid `LESSONS.md: No Lesson Needed` conclusion line.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
POST_REVIEW_SRC="${SCRIPT_DIR}/post_review.sh"

TMP_ROOT="$(mktemp -d /tmp/lexweir-post-review-test.XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
BODY_FILE="${TMP_ROOT}/body.md"
BODY_WITH_MARKER="${TMP_ROOT}/body-marker.md"
BODY_STALE_MARKER="${TMP_ROOT}/body-stale-marker.md"
BODY_NO_LESSONS="${TMP_ROOT}/body-no-lessons.md"
BODY_BARE_LESSONS="${TMP_ROOT}/body-bare-lessons.md"
BODY_FENCED_CONCLUSION="${TMP_ROOT}/body-fenced-conclusion.md"
BODY_ENGLISH_ONLY="${TMP_ROOT}/body-english-only.md"
BODY_CJK_ONLY_IN_CODE="${TMP_ROOT}/body-cjk-only-in-code.md"
mkdir -p "$STUB_BIN"

cat >"$BODY_FILE" <<'EOF'
## 审核结论汇总
全部架构守卫与合并树测试均已通过，未发现阻塞缺陷。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 常规测试固件校验，无跨平台或生命周期隐性陷阱。
EOF

cat >"$BODY_WITH_MARKER" <<'EOF'
<!-- lexweir-nightly-review: deadbeef1234 -->

## 审核结论汇总
当前提交已完成标记与全量回归核对。
- **LESSONS.md 评估与结论**：`Already Added in This PR` — 本 PR 差异中已完整沉淀对应的经验教训条目。
EOF

cat >"$BODY_STALE_MARKER" <<'EOF'
<!-- lexweir-nightly-review: stale00001111 -->

## 审核结论汇总
来自旧提交的历史草稿文件。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 旧草稿测试固件。
EOF

cat >"$BODY_NO_LESSONS" <<'EOF'
## 审核结论汇总
各项架构门禁与单元测试全部通过，代码符合分层规范。
EOF

cat >"$BODY_BARE_LESSONS" <<'EOF'
## 审核结论汇总
- **发现问题**：仅在 `LESSONS.md:14` 存在一处排版引用说明，未给出四选一评估结论。
EOF

cat >"$BODY_FENCED_CONCLUSION" <<'EOF'
## 审核结论汇总
全部架构守卫与合并树测试均已通过，以下仅在围栏代码块中引用了 `LESSONS.md` 模板示例，正文未给出本次审核结论：
```markdown
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 该行位于反引号围栏代码块内，不得视作有效结论。
```
~~~text
No Lesson Needed
~~~
EOF

cat >"$BODY_ENGLISH_ONLY" <<'EOF'
## Review Summary
All merged-tree architecture guards and CTest targets passed cleanly with zero findings.
- **LESSONS.md Assessment & Conclusion**: `No Lesson Needed` — routine refactor with no reusable trap.
EOF

cat >"$BODY_CJK_ONLY_IN_CODE" <<'EOF'
<!-- 这里的中文位于 HTML 注释中，不应计入正文汉字数量 -->
## Review Summary
All checks green; findings: `行内反引号中的中文标识符也不应计入正文汉字数量`.
```text
围栏代码块内部的中文日志输出同样不应计入正文汉字数量
```
~~~markdown
波浪线代码块内部的中文同样不应计入正文汉字数量
~~~
- **LESSONS.md**: `No Lesson Needed` — pure English prose body.
EOF

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="${STUB_GH_LOG:?}"
echo "$*" >>"$LOG_FILE"

if [[ "${1:-}" == "pr" && "${2:-}" == "view" ]]; then
  PR_NUM="${3:-}"
  case "$PR_NUM" in
    201)
      cat >&2 <<'HINT'
hint: if you need to wait for this pull request, consider running with --watch
hint: gh wrapper notice: using cached host credentials
HINT
      echo '{"labels":[{"name":"stop-line-hit"},{"name":"needs-human-review"}]}'
      exit 0
      ;;
    202)
      cat >&2 <<'HINT'
hint: if you need to wait for this pull request, consider running with --watch
hint: gh wrapper notice: using cached host credentials
HINT
      echo '{"labels":[{"name":"needs-human-review"}]}'
      exit 0
      ;;
    203)
      echo "HTTP 500: GitHub API unavailable" >&2
      exit 1
      ;;
    204)
      echo 'NOT_VALID_JSON'
      exit 0
      ;;
    *)
      echo '{"labels":[]}'
      exit 0
      ;;
  esac
fi

if [[ "${1:-}" == "pr" && "${2:-}" == "comment" ]]; then
  shift 3
  while [[ $# -gt 0 ]]; do
    if [[ "$1" == "--body-file" ]]; then
      if [[ -n "${STUB_CAPTURED_BODY:-}" ]]; then
        cp "$2" "$STUB_CAPTURED_BODY"
      fi
      shift 2
    else
      shift
    fi
  done
  exit 0
fi

if [[ "${1:-}" == "pr" && "${2:-}" == "edit" ]]; then
  exit 0
fi

echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

assert_has_call() {
  local desc="$1"
  local pattern="$2"
  if ! grep -Fq "$pattern" "$LOG_FILE"; then
    echo "[FAIL] ${desc}: missing expected gh call '${pattern}'. Calls:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
}

# Case 1: stop-line-hit PR MUST fail closed (exit 3, zero mutations) for p1-defect, p1-manual-qa, AND p2
for blocked_risk in p1-defect p1-manual-qa p2; do
  : >"$LOG_FILE"
  set +e
  ERR_OUT="$(
    PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
      bash "$POST_REVIEW_SRC" --pr 201 --sha "sha-${blocked_risk}" --risk "$blocked_risk" --body-file "$BODY_FILE" 2>&1
  )"
  RC=$?
  set -e
  if [[ "$RC" -ne 3 ]]; then
    echo "[FAIL] Case 1 (${blocked_risk}) expected exit 3 on stop-line-hit PR, got rc=$RC out=$ERR_OUT" >&2
    exit 1
  fi
  if ! grep -Fq "label 'stop-line-hit' is present" <<<"$ERR_OUT"; then
    echo "[FAIL] Case 1 (${blocked_risk}) expected stop-line-hit diagnostic (not JSON parse error), got: $ERR_OUT" >&2
    exit 1
  fi
  if grep -Eq "^pr (comment|edit) " "$LOG_FILE"; then
    echo "[FAIL] Case 1 (${blocked_risk}) mutated PR despite stop-line-hit block! Calls:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
done

# Case 2: gh pr view API failure & invalid JSON MUST fail closed (exit 3, zero mutations)
for blocked_risk in p1-defect p1-manual-qa p2; do
  for bad_pr in 203 204; do
    : >"$LOG_FILE"
    set +e
    ERR_OUT="$(
      PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
        bash "$POST_REVIEW_SRC" --pr "$bad_pr" --sha "sha-api-${bad_pr}" --risk "$blocked_risk" --body-file "$BODY_FILE" 2>&1
    )"
    RC=$?
    set -e
    if [[ "$RC" -ne 3 ]]; then
      echo "[FAIL] Case 2 (PR #${bad_pr}, ${blocked_risk}) expected exit 3 on API/JSON failure, got rc=$RC out=$ERR_OUT" >&2
      exit 1
    fi
    if [[ "$bad_pr" == "203" ]] && ! grep -Fq "HTTP 500: GitHub API unavailable" <<<"$ERR_OUT"; then
      echo "[FAIL] Case 2 (PR #203, ${blocked_risk}) expected captured stderr diagnostic in ERROR output, got: $ERR_OUT" >&2
      exit 1
    fi
    if grep -Eq "^pr (comment|edit) " "$LOG_FILE"; then
      echo "[FAIL] Case 2 (PR #${bad_pr}, ${blocked_risk}) mutated PR despite API/JSON failure! Calls:" >&2
      cat "$LOG_FILE" >&2
      exit 1
    fi
  done
done

# Case 3: stop-line-hit PR + --risk p0 succeeds, injects SHA marker, sets needs-human-review + blocked:p0
: >"$LOG_FILE"
CAP_P0="${TMP_ROOT}/captured-p0.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P0" \
  bash "$POST_REVIEW_SRC" --pr 201 --sha abcdef03 --risk p0 --body-file "$BODY_FILE" >/dev/null
if ! grep -Fq "<!-- lexweir-nightly-review: abcdef03 -->" "$CAP_P0"; then
  echo "[FAIL] Case 3 missing injected SHA marker in posted body." >&2
  exit 1
fi
assert_has_call "Case 3 (p0)" "pr edit 201 --add-label needs-human-review"
assert_has_call "Case 3 (p0)" "pr edit 201 --add-label blocked:p0"
assert_has_call "Case 3 (p0)" "pr edit 201 --remove-label changes-requested"
assert_has_call "Case 3 (p0)" "pr edit 201 --remove-label ready-for-manual-qa"
assert_has_call "Case 3 (p0)" "pr edit 201 --remove-label auto-reviewed:low-risk"

# Case 4: clean PR + --risk p1-defect adds changes-requested, removes other 4 labels
: >"$LOG_FILE"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha abcdef04 --risk p1-defect --body-file "$BODY_FILE" >/dev/null
assert_has_call "Case 4 (p1-defect)" "pr edit 202 --add-label changes-requested"
assert_has_call "Case 4 (p1-defect)" "pr edit 202 --remove-label needs-human-review"
assert_has_call "Case 4 (p1-defect)" "pr edit 202 --remove-label blocked:p0"
assert_has_call "Case 4 (p1-defect)" "pr edit 202 --remove-label ready-for-manual-qa"
assert_has_call "Case 4 (p1-defect)" "pr edit 202 --remove-label auto-reviewed:low-risk"

# Case 5: clean PR + --risk p1-manual-qa adds ready-for-manual-qa, removes other 4 labels
: >"$LOG_FILE"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha abcdef05 --risk p1-manual-qa --body-file "$BODY_FILE" >/dev/null
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --add-label ready-for-manual-qa"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label needs-human-review"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label blocked:p0"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label changes-requested"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label auto-reviewed:low-risk"

# Case 6: clean PR + --risk p2 succeeds, swaps labels, and avoids duplicating existing SHA marker
: >"$LOG_FILE"
CAP_P2="${TMP_ROOT}/captured-p2.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P2" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha deadbeef1234 --risk p2 --body-file "$BODY_WITH_MARKER" >/dev/null
MARKER_COUNT="$(grep -Fc "<!-- lexweir-nightly-review: deadbeef1234 -->" "$CAP_P2")"
if [[ "$MARKER_COUNT" -ne 1 ]]; then
  echo "[FAIL] Case 6 expected exactly 1 SHA marker, got ${MARKER_COUNT}" >&2
  exit 1
fi
assert_has_call "Case 6 (p2)" "pr edit 202 --add-label auto-reviewed:low-risk"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label needs-human-review"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label blocked:p0"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label changes-requested"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label ready-for-manual-qa"

# Case 7: legacy --risk p1 alias keeps needs-human-review and cleans up other state labels
: >"$LOG_FILE"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
  bash "$POST_REVIEW_SRC" --pr 201 --sha abcdef07 --risk p1 --body-file "$BODY_FILE" >/dev/null
assert_has_call "Case 7 (legacy p1)" "pr edit 201 --add-label needs-human-review"
assert_has_call "Case 7 (legacy p1)" "pr edit 201 --remove-label blocked:p0"
assert_has_call "Case 7 (legacy p1)" "pr edit 201 --remove-label changes-requested"
assert_has_call "Case 7 (legacy p1)" "pr edit 201 --remove-label ready-for-manual-qa"
assert_has_call "Case 7 (legacy p1)" "pr edit 201 --remove-label auto-reviewed:low-risk"

# Case 8: Body file containing a mismatched SHA marker MUST fail closed (exit 3, zero mutations)
for risk_case in p0 p2; do
  : >"$LOG_FILE"
  set +e
  ERR_STALE="$(
    PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
      bash "$POST_REVIEW_SRC" --pr 202 --sha fresh9999aaaa --risk "$risk_case" --body-file "$BODY_STALE_MARKER" 2>&1
  )"
  RC_STALE=$?
  set -e
  if [[ "$RC_STALE" -ne 3 ]]; then
    echo "[FAIL] Case 8 (${risk_case}) expected exit 3 on stale SHA marker, got rc=${RC_STALE} out=${ERR_STALE}" >&2
    exit 1
  fi
  if ! grep -Fq "stale00001111" <<<"$ERR_STALE" || ! grep -Fq "fresh9999aaaa" <<<"$ERR_STALE"; then
    echo "[FAIL] Case 8 (${risk_case}) error message did not report mismatched SHAs: ${ERR_STALE}" >&2
    exit 1
  fi
  if [[ -s "$LOG_FILE" ]]; then
    echo "[FAIL] Case 8 (${risk_case}) invoked gh despite stale SHA marker! Calls:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
done

# Case 9: Body file omitting LESSONS.md assessment/conclusion MUST fail closed (exit 3, zero gh calls)
# across p0, p2, and --dry-run (missing LESSONS.md, bare LESSONS.md mention without conclusion,
# or conclusion appearing ONLY inside fenced code blocks).
for invalid_body in "$BODY_NO_LESSONS" "$BODY_BARE_LESSONS" "$BODY_FENCED_CONCLUSION"; do
  for risk_case in p0 p2; do
    for dry_flag in "" "--dry-run"; do
      : >"$LOG_FILE"
      set +e
      if [[ -n "$dry_flag" ]]; then
        ERR_LESSONS="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha lessons0001 --risk "$risk_case" --body-file "$invalid_body" "$dry_flag" 2>&1
        )"
      else
        ERR_LESSONS="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha lessons0001 --risk "$risk_case" --body-file "$invalid_body" 2>&1
        )"
      fi
      RC_LESSONS=$?
      set -e
      if [[ "$RC_LESSONS" -ne 3 ]]; then
        echo "[FAIL] Case 9 (${invalid_body##*/}, ${risk_case} ${dry_flag}) expected exit 3 on missing LESSONS.md conclusion, got rc=${RC_LESSONS} out=${ERR_LESSONS}" >&2
        exit 1
      fi
      if ! grep -Fq "ERROR:" <<<"$ERR_LESSONS" || ! grep -Fiq "lessons.md" <<<"$ERR_LESSONS"; then
        echo "[FAIL] Case 9 (${invalid_body##*/}, ${risk_case} ${dry_flag}) expected ERROR: LESSONS.md diagnostic, got: ${ERR_LESSONS}" >&2
        exit 1
      fi
      if [[ -s "$LOG_FILE" ]]; then
        echo "[FAIL] Case 9 (${invalid_body##*/}, ${risk_case} ${dry_flag}) invoked gh despite missing LESSONS.md conclusion! Calls:" >&2
        cat "$LOG_FILE" >&2
        exit 1
      fi
    done
  done
done

# Case 9b: Case-insensitive lessons.md + remaining canonical conclusion indicators ('Add New Lesson' and 'Increment Existing Lesson') pass on Chinese review bodies
for conclusion_line in \
  "- **lessons.md 评估结论**：\`Add New Lesson\` — 发现跨平台 BIO SIGPIPE 生命周期隐性陷阱。" \
  "- **LESSONS.md 评估与结论**：\`Increment Existing Lesson (Seen 1× -> 2×)\` — 命中已有条目 'Never merge 2>&1 into gh --json stdout captures'。"
do
  VALID_CONCLUSION_BODY="${TMP_ROOT}/body-valid-conclusion.md"
  cat >"$VALID_CONCLUSION_BODY" <<EOF
## 审核结论汇总
合并树全量门禁与回归测试已完成核验。
${conclusion_line}
EOF
  : >"$LOG_FILE"
  DRY_OUT="$(
    PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
      bash "$POST_REVIEW_SRC" --pr 201 --sha lessons0002 --risk p0 --body-file "$VALID_CONCLUSION_BODY" --dry-run
  )"
  if ! grep -Fq "DRY_RUN=1 PR=#201 RISK=p0" <<<"$DRY_OUT"; then
    echo "[FAIL] Case 9b expected --dry-run success for valid conclusion '${conclusion_line}', got: ${DRY_OUT}" >&2
    exit 1
  fi
done

# Case 10: Non-Chinese review bodies (all-English prose OR Chinese only inside HTML comments / fenced code / inline code,
# even with a valid 'LESSONS.md: No Lesson Needed' conclusion!) MUST fail closed (exit 3, zero gh calls) across p0, p2, and --dry-run.
for non_cjk_body in "$BODY_ENGLISH_ONLY" "$BODY_CJK_ONLY_IN_CODE"; do
  for risk_case in p0 p2; do
    for dry_flag in "" "--dry-run"; do
      : >"$LOG_FILE"
      set +e
      if [[ -n "$dry_flag" ]]; then
        ERR_CJK="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha cjkcheck0001 --risk "$risk_case" --body-file "$non_cjk_body" "$dry_flag" 2>&1
        )"
      else
        ERR_CJK="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha cjkcheck0001 --risk "$risk_case" --body-file "$non_cjk_body" 2>&1
        )"
      fi
      RC_CJK=$?
      set -e
      if [[ "$RC_CJK" -ne 3 ]]; then
        echo "[FAIL] Case 10 (${non_cjk_body##*/}, ${risk_case} ${dry_flag}) expected exit 3 on non-Chinese prose body, got rc=${RC_CJK} out=${ERR_CJK}" >&2
        exit 1
      fi
      if ! grep -Fq "ERROR:" <<<"$ERR_CJK" || ! grep -Fq "Chinese" <<<"$ERR_CJK"; then
        echo "[FAIL] Case 10 (${non_cjk_body##*/}, ${risk_case} ${dry_flag}) expected ERROR: Chinese diagnostic, got: ${ERR_CJK}" >&2
        exit 1
      fi
      if [[ -s "$LOG_FILE" ]]; then
        echo "[FAIL] Case 10 (${non_cjk_body##*/}, ${risk_case} ${dry_flag}) invoked gh despite non-Chinese review body! Calls:" >&2
        cat "$LOG_FILE" >&2
        exit 1
      fi
    done
  done
done

echo "[PASS] post_review_test.sh verified 4-state triage labels (p0/p1-defect/p1-manual-qa/p2 + legacy p1), mandatory Chinese prose guard, mandatory LESSONS.md assessment/conclusion guard (p0/p2/--dry-run), stderr-isolated gh JSON parsing & API-error diagnostics, fail-closed stop-line-hit, API/JSON & stale-SHA-marker guards across states, and SHA marker idempotency."
