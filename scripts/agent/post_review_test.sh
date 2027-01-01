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
# 11. Enforces dual-perspective review gate on --risk p2 and --risk p1-manual-qa (including under --dry-run):
#     fails closed (exit 3, zero gh calls) when Auditor A (规格与契约审计) or Auditor B (红队安全与跨层审计)
#     is missing, hidden inside HTML comments or fenced code blocks, or spoofed by prefix tokens (Auditor Alpha/Beta).
# 12. Accepts Chinese-only dual-review headings (规格与契约审计 + 红队安全与跨层审计 / 红队安全与跨层断链审计)
#     and injects both `<!-- lexweir-nightly-review: <sha> -->` and `<!-- lexweir-dual-review: <sha> -->` idempotently.
# 13. Fails closed (exit 3, zero gh calls) when --body-file carries a stale or empty `lexweir-dual-review` SHA marker
#     across all risks (p0/p1-defect/p1-manual-qa/p2), even with --allow-single-review or --dry-run.
# 14. Permits single-perspective fast blocking/rework on --risk p0 and --risk p1-defect (without injecting
#     `lexweir-dual-review`), while injecting both markers when dual-review sections are present.
# 15. Supports `--allow-single-review` emergency compatibility override on p2/p1-manual-qa without forging
#     `lexweir-dual-review`, and fails closed (exit 3) if a single-review draft pre-declares a matching
#     `<!-- lexweir-dual-review: <same_sha> -->` marker.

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
BODY_SINGLE_FAST="${TMP_ROOT}/body-single-fast.md"
BODY_ONLY_AUDITOR_A="${TMP_ROOT}/body-only-auditor-a.md"
BODY_ONLY_AUDITOR_B="${TMP_ROOT}/body-only-auditor-b.md"
BODY_COMMENTED_DUAL="${TMP_ROOT}/body-commented-dual.md"
BODY_FENCED_DUAL="${TMP_ROOT}/body-fenced-dual.md"
BODY_WORD_BOUNDARY_TRAP="${TMP_ROOT}/body-word-boundary-trap.md"
BODY_CN_DUAL_STD="${TMP_ROOT}/body-cn-dual-std.md"
BODY_CN_DUAL_VARIANT="${TMP_ROOT}/body-cn-dual-variant.md"
BODY_STALE_DUAL_MARKER="${TMP_ROOT}/body-stale-dual-marker.md"
BODY_EMPTY_DUAL_MARKER="${TMP_ROOT}/body-empty-dual-marker.md"
BODY_FORGED_DUAL_MARKER="${TMP_ROOT}/body-forged-dual-marker.md"
mkdir -p "$STUB_BIN"

cat >"$BODY_FILE" <<'EOF'
## 审核结论汇总
全部架构守卫与合并树测试均已通过，未发现阻塞缺陷。

### Auditor A（规格与契约审计）
- 关联 Issue 验收条款、6 项 PR 证据（含 4a/4b 与 Smoke Recipe）及文档同步核验通过。

### Auditor B（红队安全与跨层断链审计）
- 跨层序列化、Arena 内存边界、FD/Socket 生命周期与测试闭环专项排查无缺陷。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 常规测试固件校验，无跨平台或生命周期隐性陷阱。
EOF

cat >"$BODY_WITH_MARKER" <<'EOF'
<!-- lexweir-nightly-review: deadbeef1234 -->

## 审核结论汇总
当前提交已完成标记与全量回归核对。

### Auditor A（规格与契约审计）
- 规格不变量与运行时文档同步检查通过。

### Auditor B（红队安全与跨层审计）
- 5 类红队安全与跨层断链故障模式核验通过。

- **LESSONS.md 评估与结论**：`Already Added in This PR` — 本 PR 差异中已完整沉淀对应的经验教训条目。
EOF

cat >"$BODY_SINGLE_FAST" <<'EOF'
## 审核结论汇总
预检阶段发现合并冲突或止损线命中，直接快速阻断并交由对应流程处理。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 常规单视角预检快速阻断。
EOF

cat >"$BODY_ONLY_AUDITOR_A" <<'EOF'
## 审核结论汇总
已完成规格检查，未附带另一独立视角的审查段落。

### Auditor A（规格与契约审计）
- 关联 Issue 与 6 项 PR 证据均已核对通过。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 单视角规格审查样本。
EOF

cat >"$BODY_ONLY_AUDITOR_B" <<'EOF'
## 审核结论汇总
已完成红队安全检查，未附带另一独立视角的审查段落。

### Auditor B（红队安全与跨层审计）
- 跨层序列化、内存边界与安全围栏核验通过。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 单视角安全排查样本。
EOF

cat >"$BODY_COMMENTED_DUAL" <<'EOF'
<!--
### Auditor A（规格与契约审计）
### Auditor B（红队安全与跨层审计）
-->
## 审核结论汇总
全部架构守卫与合并树测试均已通过，但双视角段落仅隐藏在 HTML 注释中。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 注释绕过负向用例。
EOF

cat >"$BODY_FENCED_DUAL" <<'EOF'
## 审核结论汇总
全部架构守卫与合并树测试均已通过，以下双视角标识仅出现在围栏代码块中：
```markdown
### Auditor A（规格与契约审计）
```
~~~text
### Auditor B（红队安全与跨层审计）
~~~
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 围栏代码块绕过负向用例。
EOF

cat >"$BODY_WORD_BOUNDARY_TRAP" <<'EOF'
## 审核结论汇总
全部架构守卫与合并树测试均已通过，仅存在混淆前缀标识符。
- Auditor Alpha 完成了一般性阅读。
- Auditor Beta 完成了一般性阅读。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 词边界误匹配负向用例。
EOF

cat >"$BODY_CN_DUAL_STD" <<'EOF'
## 审核结论汇总
全量门禁与双盲独立中文审计均已通过。

### 规格与契约审计
- 核对关联 Issue 不变量、4a/4b 边界与 Smoke Recipe 完整一致。

### 红队安全与跨层审计
- 跨层字段投影、Arena 零堆预算、FD 生命周期与真实闭环测试排查无异常。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 中文双视角标准标题测试固件。
EOF

cat >"$BODY_CN_DUAL_VARIANT" <<'EOF'
## 审核结论汇总
全量门禁与双盲独立中文审计均已通过。

### 规格与契约审计
- 关联 Issue 与运行时文档契约已同步更新。

### 红队安全与跨层断链审计
- 5 类红队故障模式专项核查未发现回退。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 中文双视角断链标题变体测试固件。
EOF

cat >"$BODY_STALE_DUAL_MARKER" <<'EOF'
<!-- lexweir-dual-review: olddead0001 -->

## 审核结论汇总
携带旧提交双签标记的历史评审草稿。

### Auditor A（规格与契约审计）
- 历史提交规格检查通过。

### Auditor B（红队安全与跨层审计）
- 历史提交红队安全检查通过。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 旧双签标记防陈旧负向用例。
EOF

cat >"$BODY_EMPTY_DUAL_MARKER" <<'EOF'
<!-- lexweir-dual-review:   -->

## 审核结论汇总
携带空白双签标记的异常草稿。

### Auditor A（规格与契约审计）
- 规格检查通过。

### Auditor B（红队安全与跨层审计）
- 红队安全检查通过。

- **LESSONS.md 评估与结论**：`No Lesson Needed` — 空白双签标记负向用例。
EOF

cat >"$BODY_FORGED_DUAL_MARKER" <<'EOF'
<!-- lexweir-dual-review: forgedsha01 -->

## 审核结论汇总
未执行双视角独立审计却预先伪造了同 SHA 的双签注释标记。
- **LESSONS.md 评估与结论**：`No Lesson Needed` — 伪造双签标记负向用例。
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

# Case 5: clean PR + --risk p1-manual-qa adds ready-for-manual-qa, removes other 4 labels, and injects both SHA markers
: >"$LOG_FILE"
CAP_P1_QA="${TMP_ROOT}/captured-p1-qa.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P1_QA" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha abcdef05 --risk p1-manual-qa --body-file "$BODY_FILE" >/dev/null
if [[ "$(grep -Fc "<!-- lexweir-nightly-review: abcdef05 -->" "$CAP_P1_QA")" -ne 1 ]]; then
  echo "[FAIL] Case 5 missing injected lexweir-nightly-review marker in posted body." >&2
  exit 1
fi
if [[ "$(grep -Fc "<!-- lexweir-dual-review: abcdef05 -->" "$CAP_P1_QA")" -ne 1 ]]; then
  echo "[FAIL] Case 5 missing injected lexweir-dual-review marker in posted body." >&2
  exit 1
fi
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --add-label ready-for-manual-qa"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label needs-human-review"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label blocked:p0"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label changes-requested"
assert_has_call "Case 5 (p1-manual-qa)" "pr edit 202 --remove-label auto-reviewed:low-risk"

# Case 6: clean PR + --risk p2 succeeds, swaps labels, injects missing dual-review marker without duplicating existing
# nightly-review marker, and stays strictly idempotent (count == 1 for both) when re-passed an already dual-tagged body.
: >"$LOG_FILE"
CAP_P2="${TMP_ROOT}/captured-p2.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P2" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha deadbeef1234 --risk p2 --body-file "$BODY_WITH_MARKER" >/dev/null
MARKER_COUNT="$(grep -Fc "<!-- lexweir-nightly-review: deadbeef1234 -->" "$CAP_P2")"
DUAL_COUNT="$(grep -Fc "<!-- lexweir-dual-review: deadbeef1234 -->" "$CAP_P2")"
if [[ "$MARKER_COUNT" -ne 1 || "$DUAL_COUNT" -ne 1 ]]; then
  echo "[FAIL] Case 6 expected nightly=1 and dual=1 SHA markers, got nightly=${MARKER_COUNT} dual=${DUAL_COUNT}" >&2
  exit 1
fi
assert_has_call "Case 6 (p2)" "pr edit 202 --add-label auto-reviewed:low-risk"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label needs-human-review"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label blocked:p0"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label changes-requested"
assert_has_call "Case 6 (p2)" "pr edit 202 --remove-label ready-for-manual-qa"

: >"$LOG_FILE"
CAP_P2_IDEM="${TMP_ROOT}/captured-p2-idempotent.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P2_IDEM" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha deadbeef1234 --risk p2 --body-file "$CAP_P2" >/dev/null
MARKER_COUNT_2="$(grep -Fc "<!-- lexweir-nightly-review: deadbeef1234 -->" "$CAP_P2_IDEM")"
DUAL_COUNT_2="$(grep -Fc "<!-- lexweir-dual-review: deadbeef1234 -->" "$CAP_P2_IDEM")"
if [[ "$MARKER_COUNT_2" -ne 1 || "$DUAL_COUNT_2" -ne 1 ]]; then
  echo "[FAIL] Case 6b idempotency expected nightly=1 and dual=1 SHA markers, got nightly=${MARKER_COUNT_2} dual=${DUAL_COUNT_2}" >&2
  exit 1
fi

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

# Case 11: Dual-perspective review gate MUST fail closed (exit 3, zero gh calls, including under --dry-run)
# on --risk p2 AND --risk p1-manual-qa whenever Auditor A or Auditor B is absent, hidden inside HTML comments or
# fenced code blocks, or spoofed by word-boundary prefix tokens (Auditor Alpha / Auditor Beta).
for missing_dual_body in \
  "$BODY_SINGLE_FAST" \
  "$BODY_ONLY_AUDITOR_A" \
  "$BODY_ONLY_AUDITOR_B" \
  "$BODY_COMMENTED_DUAL" \
  "$BODY_FENCED_DUAL" \
  "$BODY_WORD_BOUNDARY_TRAP"
do
  for gated_risk in p2 p1-manual-qa; do
    for dry_flag in "" "--dry-run"; do
      : >"$LOG_FILE"
      set +e
      if [[ -n "$dry_flag" ]]; then
        ERR_DUAL="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha dualgate0001 --risk "$gated_risk" --body-file "$missing_dual_body" "$dry_flag" 2>&1
        )"
      else
        ERR_DUAL="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha dualgate0001 --risk "$gated_risk" --body-file "$missing_dual_body" 2>&1
        )"
      fi
      RC_DUAL=$?
      set -e
      if [[ "$RC_DUAL" -ne 3 ]]; then
        echo "[FAIL] Case 11 (${missing_dual_body##*/}, ${gated_risk} ${dry_flag}) expected exit 3 on missing dual-review perspective, got rc=${RC_DUAL} out=${ERR_DUAL}" >&2
        exit 1
      fi
      if ! grep -Fq "ERROR:" <<<"$ERR_DUAL" || ! grep -Fq "dual-perspective review gate failed" <<<"$ERR_DUAL"; then
        echo "[FAIL] Case 11 (${missing_dual_body##*/}, ${gated_risk} ${dry_flag}) expected dual-perspective diagnostic, got: ${ERR_DUAL}" >&2
        exit 1
      fi
      if [[ "$missing_dual_body" == "$BODY_ONLY_AUDITOR_A" ]] && ! grep -Fq "Auditor B" <<<"$ERR_DUAL"; then
        echo "[FAIL] Case 11 (${missing_dual_body##*/}, ${gated_risk}) expected missing Auditor B in diagnostic, got: ${ERR_DUAL}" >&2
        exit 1
      fi
      if [[ "$missing_dual_body" == "$BODY_ONLY_AUDITOR_B" ]] && ! grep -Fq "Auditor A" <<<"$ERR_DUAL"; then
        echo "[FAIL] Case 11 (${missing_dual_body##*/}, ${gated_risk}) expected missing Auditor A in diagnostic, got: ${ERR_DUAL}" >&2
        exit 1
      fi
      if [[ -s "$LOG_FILE" ]]; then
        echo "[FAIL] Case 11 (${missing_dual_body##*/}, ${gated_risk} ${dry_flag}) invoked gh despite missing dual-review perspective! Calls:" >&2
        cat "$LOG_FILE" >&2
        exit 1
      fi
    done
  done
done

# Case 12: Chinese-only dual-review headings (规格与契约审计 + 红队安全与跨层审计 / 红队安全与跨层断链审计)
# pass on p2 and p1-manual-qa and inject both SHA markers cleanly (and remain idempotent on re-post).
for cn_body in "$BODY_CN_DUAL_STD" "$BODY_CN_DUAL_VARIANT"; do
  for gated_risk in p2 p1-manual-qa; do
    : >"$LOG_FILE"
    CAP_CN="${TMP_ROOT}/captured-${cn_body##*/}-${gated_risk}.md"
    PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_CN" \
      bash "$POST_REVIEW_SRC" --pr 202 --sha cnsha0012 --risk "$gated_risk" --body-file "$cn_body" >/dev/null
    if [[ "$(grep -Fc "<!-- lexweir-nightly-review: cnsha0012 -->" "$CAP_CN")" -ne 1 ]]; then
      echo "[FAIL] Case 12 (${cn_body##*/}, ${gated_risk}) expected nightly marker count=1" >&2
      exit 1
    fi
    if [[ "$(grep -Fc "<!-- lexweir-dual-review: cnsha0012 -->" "$CAP_CN")" -ne 1 ]]; then
      echo "[FAIL] Case 12 (${cn_body##*/}, ${gated_risk}) expected dual marker count=1" >&2
      exit 1
    fi
  done
done

# Case 13: Stale or empty `<!-- lexweir-dual-review: ... -->` marker MUST fail closed (exit 3, zero gh calls)
# across ALL risks (p0, p1-defect, p1-manual-qa, p2), including with --allow-single-review and --dry-run.
for stale_dual_body in "$BODY_STALE_DUAL_MARKER" "$BODY_EMPTY_DUAL_MARKER"; do
  for risk_case in p0 p1-defect p1-manual-qa p2; do
    for extra_flag in "" "--dry-run" "--allow-single-review"; do
      : >"$LOG_FILE"
      set +e
      if [[ -n "$extra_flag" ]]; then
        ERR_STALE_DUAL="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha freshdual999 --risk "$risk_case" --body-file "$stale_dual_body" "$extra_flag" 2>&1
        )"
      else
        ERR_STALE_DUAL="$(
          PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
            bash "$POST_REVIEW_SRC" --pr 202 --sha freshdual999 --risk "$risk_case" --body-file "$stale_dual_body" 2>&1
        )"
      fi
      RC_STALE_DUAL=$?
      set -e
      if [[ "$RC_STALE_DUAL" -ne 3 ]]; then
        echo "[FAIL] Case 13 (${stale_dual_body##*/}, ${risk_case} ${extra_flag}) expected exit 3 on stale/empty dual-review marker, got rc=${RC_STALE_DUAL} out=${ERR_STALE_DUAL}" >&2
        exit 1
      fi
      if ! grep -Fq "lexweir-dual-review" <<<"$ERR_STALE_DUAL" || ! grep -Fq "freshdual999" <<<"$ERR_STALE_DUAL"; then
        echo "[FAIL] Case 13 (${stale_dual_body##*/}, ${risk_case} ${extra_flag}) diagnostic missing dual-review/expected SHA: ${ERR_STALE_DUAL}" >&2
        exit 1
      fi
      if [[ "$stale_dual_body" == "$BODY_STALE_DUAL_MARKER" ]] && ! grep -Fq "olddead0001" <<<"$ERR_STALE_DUAL"; then
        echo "[FAIL] Case 13 (${risk_case} ${extra_flag}) diagnostic missing stale SHA olddead0001: ${ERR_STALE_DUAL}" >&2
        exit 1
      fi
      if [[ -s "$LOG_FILE" ]]; then
        echo "[FAIL] Case 13 (${stale_dual_body##*/}, ${risk_case} ${extra_flag}) invoked gh despite stale dual-review marker! Calls:" >&2
        cat "$LOG_FILE" >&2
        exit 1
      fi
    done
  done
done

# Case 14: Single-perspective fast blocking/rework on --risk p0 and --risk p1-defect passes cleanly without
# injecting `lexweir-dual-review`, whereas dual-perspective p0/p1-defect bodies inject both markers.
for fast_risk in p0 p1-defect; do
  : >"$LOG_FILE"
  CAP_SINGLE="${TMP_ROOT}/captured-single-${fast_risk}.md"
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_SINGLE" \
    bash "$POST_REVIEW_SRC" --pr 202 --sha fastsha0014 --risk "$fast_risk" --body-file "$BODY_SINGLE_FAST" >/dev/null
  if [[ "$(grep -Fc "<!-- lexweir-nightly-review: fastsha0014 -->" "$CAP_SINGLE")" -ne 1 ]]; then
    echo "[FAIL] Case 14 (${fast_risk} single) expected nightly marker count=1" >&2
    exit 1
  fi
  if grep -Fq "lexweir-dual-review" "$CAP_SINGLE"; then
    echo "[FAIL] Case 14 (${fast_risk} single) must NOT inject lexweir-dual-review on single-perspective body" >&2
    exit 1
  fi

  : >"$LOG_FILE"
  CAP_DUAL_FAST="${TMP_ROOT}/captured-dual-${fast_risk}.md"
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_DUAL_FAST" \
    bash "$POST_REVIEW_SRC" --pr 202 --sha dualfast0014 --risk "$fast_risk" --body-file "$BODY_FILE" >/dev/null
  if [[ "$(grep -Fc "<!-- lexweir-nightly-review: dualfast0014 -->" "$CAP_DUAL_FAST")" -ne 1 || "$(grep -Fc "<!-- lexweir-dual-review: dualfast0014 -->" "$CAP_DUAL_FAST")" -ne 1 ]]; then
    echo "[FAIL] Case 14 (${fast_risk} dual) expected both nightly and dual SHA markers" >&2
    exit 1
  fi
done

# Case 15: Emergency compatibility switch `--allow-single-review` permits single-perspective p2 / p1-manual-qa
# while NEVER forging `<!-- lexweir-dual-review: <sha> -->`.
for override_risk in p2 p1-manual-qa; do
  : >"$LOG_FILE"
  CAP_OVR="${TMP_ROOT}/captured-override-${override_risk}.md"
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_OVR" \
    bash "$POST_REVIEW_SRC" --pr 202 --sha ovrsha0015 --risk "$override_risk" --body-file "$BODY_SINGLE_FAST" --allow-single-review >/dev/null
  if [[ "$(grep -Fc "<!-- lexweir-nightly-review: ovrsha0015 -->" "$CAP_OVR")" -ne 1 ]]; then
    echo "[FAIL] Case 15 (${override_risk} --allow-single-review) expected nightly marker count=1" >&2
    exit 1
  fi
  if grep -Fq "lexweir-dual-review" "$CAP_OVR"; then
    echo "[FAIL] Case 15 (${override_risk} --allow-single-review) must NOT forge lexweir-dual-review marker" >&2
    exit 1
  fi
done

# Case 16: Forging a matching `<!-- lexweir-dual-review: <same_sha> -->` marker inside a single-perspective draft
# MUST fail closed (exit 3, zero gh calls) across p0, p1-defect, and p2 --allow-single-review.
for forged_case in "p0:" "p1-defect:" "p2:--allow-single-review"; do
  f_risk="${forged_case%%:*}"
  f_flag="${forged_case#*:}"
  : >"$LOG_FILE"
  set +e
  if [[ -n "$f_flag" ]]; then
    ERR_FORGED="$(
      PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
        bash "$POST_REVIEW_SRC" --pr 202 --sha forgedsha01 --risk "$f_risk" --body-file "$BODY_FORGED_DUAL_MARKER" "$f_flag" 2>&1
    )"
  else
    ERR_FORGED="$(
      PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
        bash "$POST_REVIEW_SRC" --pr 202 --sha forgedsha01 --risk "$f_risk" --body-file "$BODY_FORGED_DUAL_MARKER" 2>&1
    )"
  fi
  RC_FORGED=$?
  set -e
  if [[ "$RC_FORGED" -ne 3 ]]; then
    echo "[FAIL] Case 16 (${f_risk} ${f_flag}) expected exit 3 on forged dual-review marker, got rc=${RC_FORGED} out=${ERR_FORGED}" >&2
    exit 1
  fi
  if ! grep -Fq "lexweir-dual-review" <<<"$ERR_FORGED"; then
    echo "[FAIL] Case 16 (${f_risk} ${f_flag}) expected lexweir-dual-review diagnostic, got: ${ERR_FORGED}" >&2
    exit 1
  fi
  if [[ -s "$LOG_FILE" ]]; then
    echo "[FAIL] Case 16 (${f_risk} ${f_flag}) invoked gh despite forged dual-review marker! Calls:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
done

echo "[PASS] post_review_test.sh verified 4-state triage labels (p0/p1-defect/p1-manual-qa/p2 + legacy p1), dual-perspective review gate (Auditor A + Auditor B, Chinese/English headings, comment/fence/boundary defenses, --allow-single-review, stale/forged lexweir-dual-review blocking, dual marker idempotency), mandatory Chinese prose & LESSONS.md guards, stderr-isolated gh JSON parsing, and fail-closed stop-line-hit/API/stale-SHA protections."
