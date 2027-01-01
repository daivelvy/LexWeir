#!/usr/bin/env bash
set -euo pipefail

# LexWeir 分支保护兼容的一键 Revert PR + 自动重开原 Issue 脚本 (revert_pr.sh)
#
# 严禁向 `main` 直接推送提交（100% 遵守 AGENTS.md §0.5 与 GitHub `main-protect` Ruleset）。
# 在临时隔离 worktree 中基于最新 `origin/<baseRefName>` 创建 `revert/pr-<num>-<short-sha>` 分支，
# 自动识别单亲 squash/rebase commit 与多亲 merge commit（`-m 1`）执行 `git revert --no-edit`，
# 推送回滚分支并创建中文 Revert PR，同时自动重开原 PR 关联的 `Closes/Fixes/Resolves #<issue>`、
# 附加含中文原因与 Revert PR 链接的评论、并打回 `ready` 标签（移除残留 `in-progress`）。
#
# 用法：
#   bash scripts/agent/revert_pr.sh --pr <num> --reason <中文原因> [--dry-run] [-h|--help]
#
# 退出码：
#   0 - Revert PR 创建及关联 Issue 重开闭环成功（或 --dry-run 预演成功）。
#   1 - 缺少必需依赖命令（gh / git / python3）或未预期运行失败。
#   2 - CLI 参数非法或缺失必填参数。
#   3 - Fail-closed 前置校验失败（非中文原因、PR 非 MERGED、mergeCommit 缺失、API/JSON 错误、
#       远端基线不可达或回滚分支已存在；零远端写入）。
#   4 - `git revert` 产生合并冲突（已安全 `git revert --abort` 并彻底清理临时 worktree 与临时分支）。

PR_NUM=""
REASON=""
HAS_REASON=0
DRY_RUN=0

usage() {
  cat <<'EOF'
用法:
  bash scripts/agent/revert_pr.sh --pr <num> --reason <中文原因> [--dry-run] [-h|--help]

选项:
  --pr <num>           已合入 (MERGED) 的目标 PR 编号（必填，纯数字）
  --reason <中文原因>   回滚原因说明（必填，去除反引号后须包含至少 4 个汉字）
  --dry-run            只读预演：校验状态/父节点模式/关联 Issue 并打印计划，零分支与远端变更
  -h, --help           显示本帮助信息
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pr)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --pr 需要一个数字 PR 编号。" >&2
        exit 2
      fi
      PR_NUM="$2"
      shift 2
      ;;
    --reason)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --reason 需要填写中文回滚原因。" >&2
        exit 2
      fi
      REASON="$2"
      HAS_REASON=1
      shift 2
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: 未知参数: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [[ -z "$PR_NUM" || "$HAS_REASON" -ne 1 ]]; then
  echo "ERROR: --pr 与 --reason 均为必填参数。" >&2
  usage >&2
  exit 2
fi

if [[ ! "$PR_NUM" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --pr 必须为纯数字 PR 编号（收到: '${PR_NUM}'）。" >&2
  exit 2
fi

for cmd in gh git python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: 未找到必需命令: $cmd" >&2
    exit 1
  fi
done

# 1. Fail-closed 校验 --reason 去除反引号后至少包含 4 个汉字（零 gh/git 副作用）
if ! python3 - "$REASON" <<'PY'
from __future__ import annotations

import re
import sys

raw_reason = sys.argv[1]
stripped = re.sub(r"(\x60+)(?:(?!\1)[\s\S])*?\1", "", raw_reason)
cjk_count = len(re.findall(r"[\u4e00-\u9fff]", stripped))
if cjk_count < 4:
    print(
        f"ERROR: 拒绝回滚：--reason 去除反引号后仅含 {cjk_count} 个汉字（至少需要 4 个汉字）。"
        "请提供清晰的中文回滚原因。",
        file=sys.stderr,
    )
    sys.exit(3)
PY
then
  exit 3
fi

REPO_ROOT="$(git rev-parse --show-toplevel)"

TMP_ROOT="$(mktemp -d /tmp/lexweir-revert-pr.XXXXXX)"
GH_ERR_FILE="${TMP_ROOT}/gh.err"
PR_BODY_FILE="${TMP_ROOT}/revert_pr_body.md"
ISSUE_COMMENT_FILE="${TMP_ROOT}/issue_reopen_comment.md"
WT_DIR="${TMP_ROOT}/wt"
WT_CREATED=0
BRANCH_CREATED=0
REVERT_BRANCH=""
CLEANED_UP=0

cleanup() {
  local rc=$?
  if [[ "$CLEANED_UP" -eq 1 ]]; then
    return "$rc"
  fi
  CLEANED_UP=1

  if [[ "$WT_CREATED" -eq 1 ]]; then
    if [[ -d "$WT_DIR" ]]; then
      git -C "$WT_DIR" revert --abort >/dev/null 2>&1 || true
      git -C "$WT_DIR" reset --hard >/dev/null 2>&1 || true
      git -C "$WT_DIR" clean -fd >/dev/null 2>&1 || true
    fi
    if ! git -C "$REPO_ROOT" worktree remove "$WT_DIR" >/dev/null 2>&1; then
      git -C "$REPO_ROOT" worktree remove --force "$WT_DIR" >/dev/null 2>&1 || true
    fi
    git -C "$REPO_ROOT" worktree prune >/dev/null 2>&1 || true
    WT_CREATED=0
  fi

  if [[ "$BRANCH_CREATED" -eq 1 && -n "$REVERT_BRANCH" ]]; then
    if git -C "$REPO_ROOT" show-ref --verify --quiet "refs/heads/${REVERT_BRANCH}"; then
      git -C "$REPO_ROOT" branch -D "$REVERT_BRANCH" >/dev/null 2>&1 || true
    fi
    BRANCH_CREATED=0
  fi

  rm -rf "$TMP_ROOT" 2>/dev/null || true
  return "$rc"
}

handle_signal() {
  local sig_rc="$1"
  trap '' INT TERM
  cleanup
  exit "$sig_rc"
}

trap cleanup EXIT
trap 'handle_signal 130' INT
trap 'handle_signal 143' TERM

GH_LAST_OUT=""
run_gh_capture() {
  : >"$GH_ERR_FILE"
  if ! GH_LAST_OUT="$(gh "$@" </dev/null 2>"$GH_ERR_FILE")"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "ERROR: gh $* 执行失败 (fail-closed): ${gh_err:-$GH_LAST_OUT}" >&2
    return 3
  fi
  return 0
}

# 2. 查询目标 PR 状态、mergeCommit 与关联 Issue（stderr 严格隔离至临时文件）
if ! run_gh_capture pr view "$PR_NUM" --json number,title,url,state,baseRefName,mergeCommit,body; then
  exit 3
fi
PR_JSON="$GH_LAST_OUT"

set +e
PARSED="$(PR_JSON="$PR_JSON" python3 - "$PR_NUM" <<'PY'
from __future__ import annotations

import json
import os
import re
import sys

pr_num = sys.argv[1]
sep = "\x1f"

try:
    pr = json.loads(os.environ["PR_JSON"])
except Exception as exc:
    print(f"ERROR: gh pr view #{pr_num} 返回非法 JSON (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(pr, dict):
    print(f"ERROR: gh pr view #{pr_num} 预期返回 JSON 对象 (fail-closed)。", file=sys.stderr)
    sys.exit(3)

state = str(pr.get("state") or "").upper()
if state != "MERGED":
    print(
        f"ERROR: 拒绝回滚 PR #{pr_num}：当前状态为 '{state or 'UNKNOWN'}'，仅允许回滚 'MERGED' 状态的 PR。",
        file=sys.stderr,
    )
    sys.exit(3)

merge_commit = pr.get("mergeCommit")
merge_oid = ""
if isinstance(merge_commit, dict):
    merge_oid = str(merge_commit.get("oid") or "").strip()

if not merge_oid or not re.match(r"^[0-9a-fA-F]{7,40}$", merge_oid):
    print(
        f"ERROR: 拒绝回滚 PR #{pr_num}：缺少有效的 mergeCommit.oid（实际值: '{merge_oid}'）。",
        file=sys.stderr,
    )
    sys.exit(3)

base_ref = str(pr.get("baseRefName") or "main").strip() or "main"
title = re.sub(r"[\x1f\t\r\n]+", " ", str(pr.get("title") or "").strip())
url = re.sub(r"[\x1f\t\r\n]+", "", str(pr.get("url") or "").strip())
body = str(pr.get("body") or "")


def strip_fenced_code_blocks(text: str) -> str:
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
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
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
print(f"{merge_oid}{sep}{base_ref}{sep}{linked_csv}{sep}{url}{sep}{title}")
PY
)"
PARSE_RC=$?
set -e

if [[ "$PARSE_RC" -ne 0 ]]; then
  exit "$PARSE_RC"
fi

IFS=$'\x1f' read -r MERGE_OID BASE_REF LINKED_ISSUES_CSV PR_URL PR_TITLE <<< "$PARSED"

LINKED_ISSUES=()
if [[ -n "$LINKED_ISSUES_CSV" ]]; then
  IFS=',' read -r -a LINKED_ISSUES <<< "$LINKED_ISSUES_CSV"
fi

# 3. 刷新远端基线并解析 mergeCommit 父节点数（单亲 squash/rebase vs 多亲 merge -m 1）
if ! FETCH_OUT="$(git -C "$REPO_ROOT" fetch origin "+refs/heads/${BASE_REF}:refs/remotes/origin/${BASE_REF}" 2>&1)"; then
  echo "ERROR: 拉取远端基线 origin/${BASE_REF} 失败 (fail-closed): ${FETCH_OUT}" >&2
  exit 3
fi

if ! git -C "$REPO_ROOT" cat-file -e "${MERGE_OID}^{commit}" 2>/dev/null; then
  if ! FETCH_OID_OUT="$(git -C "$REPO_ROOT" fetch origin "$MERGE_OID" 2>&1)"; then
    echo "ERROR: 本地及远端均无法解析提交 ${MERGE_OID} (fail-closed): ${FETCH_OID_OUT}" >&2
    exit 3
  fi
fi

PARENTS_LINE="$(git -C "$REPO_ROOT" rev-list --parents -n 1 "$MERGE_OID" 2>/dev/null || true)"
read -r -a PARENT_TOKENS <<< "$PARENTS_LINE"
PARENT_COUNT=$(( ${#PARENT_TOKENS[@]} - 1 ))

if [[ "$PARENT_COUNT" -lt 1 ]]; then
  echo "ERROR: 提交 ${MERGE_OID} 缺少父提交（根提交或无效对象），拒绝回滚 (fail-closed)。" >&2
  exit 3
fi

REVERT_MODE="single-parent"
REVERT_ARGS=(revert --no-edit "$MERGE_OID")
if [[ "$PARENT_COUNT" -ge 2 ]]; then
  REVERT_MODE="merge-parent-1"
  REVERT_ARGS=(revert -m 1 --no-edit "$MERGE_OID")
fi

SHORT_SHA="${MERGE_OID:0:8}"
REVERT_BRANCH="revert/pr-${PR_NUM}-${SHORT_SHA}"

# 防止覆盖本地或远端已存在的同名回滚分支
if git -C "$REPO_ROOT" show-ref --verify --quiet "refs/heads/${REVERT_BRANCH}"; then
  echo "ERROR: 本地已存在同名回滚分支 '${REVERT_BRANCH}'，请先确认后重试 (fail-closed)。" >&2
  exit 3
fi

set +e
LS_REMOTE_OUT="$(git -C "$REPO_ROOT" ls-remote --exit-code --heads origin "refs/heads/${REVERT_BRANCH}" 2>&1)"
LS_REMOTE_RC=$?
set -e
if [[ "$LS_REMOTE_RC" -eq 0 ]]; then
  echo "ERROR: 远端 origin 已存在同名回滚分支 '${REVERT_BRANCH}'，请勿重复创建 (fail-closed)。" >&2
  exit 3
elif [[ "$LS_REMOTE_RC" -ne 2 ]]; then
  echo "ERROR: 检查远端回滚分支状态失败 (git ls-remote exit=${LS_REMOTE_RC}): ${LS_REMOTE_OUT}" >&2
  exit 3
fi

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1"
  echo "PR_NUMBER=${PR_NUM}"
  echo "BASE_REF=${BASE_REF}"
  echo "MERGE_COMMIT=${MERGE_OID}"
  echo "PARENT_COUNT=${PARENT_COUNT}"
  echo "REVERT_MODE=${REVERT_MODE}"
  echo "REVERT_BRANCH=${REVERT_BRANCH}"
  echo "LINKED_ISSUES=${LINKED_ISSUES_CSV:-none}"
  echo "REASON=${REASON}"
  exit 0
fi

# 4. 在临时隔离 worktree 中基于最新 origin/<baseRefName> 创建回滚分支并执行 git revert
if ! WT_OUT="$(git -C "$REPO_ROOT" worktree add -b "$REVERT_BRANCH" "$WT_DIR" "refs/remotes/origin/${BASE_REF}" 2>&1)"; then
  echo "ERROR: 创建临时隔离 worktree 失败: ${WT_OUT}" >&2
  exit 1
fi
WT_CREATED=1
BRANCH_CREATED=1

set +e
REVERT_OUT="$(git -C "$WT_DIR" "${REVERT_ARGS[@]}" 2>&1)"
REVERT_RC=$?
set -e

if [[ "$REVERT_RC" -ne 0 ]]; then
  CONFLICT_FILES="$(git -C "$WT_DIR" -c core.quotepath=false diff --name-only --diff-filter=U 2>/dev/null || true)"
  echo "ERROR: 对 PR #${PR_NUM} (${MERGE_OID}, mode=${REVERT_MODE}) 执行 git revert 发生冲突，已安全中止并清理临时 worktree。" >&2
  if [[ -n "$CONFLICT_FILES" ]]; then
    echo "冲突文件列表:" >&2
    printf '%s\n' "$CONFLICT_FILES" >&2
  fi
  echo "git revert 输出: ${REVERT_OUT}" >&2
  exit 4
fi

# 5. 严禁直接 push main；仅推送独立回滚分支到 origin
if [[ "$REVERT_BRANCH" == "$BASE_REF" || "$REVERT_BRANCH" == "main" ]]; then
  echo "ERROR: 安全红线拦截：拒绝向基线分支 '${REVERT_BRANCH}' 直接推送。" >&2
  exit 3
fi

if ! PUSH_OUT="$(git -C "$WT_DIR" push -u origin "refs/heads/${REVERT_BRANCH}:refs/heads/${REVERT_BRANCH}" 2>&1)"; then
  echo "ERROR: 推送回滚分支 '${REVERT_BRANCH}' 失败: ${PUSH_OUT}" >&2
  exit 1
fi

# 6. 生成中文 Revert PR 正文（注意：绝不写 Closes #N，避免合并 Revert PR 时再次关闭刚重开的 Issue）
REVERT_TITLE="revert: 回滚 PR #${PR_NUM} (${SHORT_SHA})"
if [[ -n "$PR_TITLE" ]]; then
  TRUNC_TITLE="$(python3 - "$PR_TITLE" <<'PY'
import sys
t = sys.argv[1].strip()
print(t[:48] + ("…" if len(t) > 48 else ""))
PY
)"
  REVERT_TITLE="revert: 回滚 PR #${PR_NUM} — ${TRUNC_TITLE}"
fi

LINKED_ISSUES_DISPLAY="无（原 PR 正文未解析到关联 Issue）"
if [[ "${#LINKED_ISSUES[@]}" -gt 0 ]]; then
  DISPLAY_PARTS=()
  for iss in "${LINKED_ISSUES[@]}"; do
    DISPLAY_PARTS+=("#${iss}")
  done
  LINKED_ISSUES_DISPLAY="$(IFS='、'; echo "${DISPLAY_PARTS[*]}")（已自动重开并恢复 \`ready\` 标签，注意本 PR 正文故意不写关闭关键字以防合入时误关）"
fi

cat >"$PR_BODY_FILE" <<EOF
## 1. Semantic Change Description

- **Affected Subsystem & Layer**: \`Revert-First 快速回滚\`（目标 PR #${PR_NUM}，\`${BASE_REF}\` 分支）
- **Related Issue**: 关联已重开 Issue：${LINKED_ISSUES_DISPLAY}
- **Trigger & Runtime Path**: Maintainer 触发 \`scripts/agent/revert_pr.sh\` 应急回滚已合入提交 \`${MERGE_OID}\`（父节点数：\`${PARENT_COUNT}\`，回滚模式：\`${REVERT_MODE}\`）
- **Observable Before -> After Behavior**:
  - **Before**: \`${BASE_REF}\` 包含已合入的 PR #${PR_NUM}（${PR_URL:-PR #${PR_NUM}}）引入的变更。
  - **After**: 干净撤销提交 \`${MERGE_OID}\`，将 \`${BASE_REF}\` 恢复至回滚前基线，原关联 Issue 已自动重开并打回 \`ready\` 队列等待根因修复。
- **回滚原因（Maintainer 说明）**: ${REASON}
- **Failure & Compatibility Behavior (\`fail_closed\` / SSE framing / memory wipe)**: 纯 \`git revert\` 反向补丁，遵守分支保护 Ruleset（零直接推送 \`main\`），待 CI 与审批确认后按标准门禁快速合入。

## 2. Break-It-On-Purpose (Red-Green Ablation) Evidence

- **Intentional Mutation Applied**: 本 PR 为自动化 Revert-First 应急回滚补丁（撤销 \`${MERGE_OID}\`），由远端 CI 全套门禁校验回滚后基线回归绿灯。
- **Captured \`FAIL\` (RED) Output**:
  \`\`\`text
  N/A（应急回滚 PR，触发原因：${REASON}）
  \`\`\`

## 3. Executed Checks & Raw Output

- [ ] \`bash tests/guards/ablation_verify.sh\`（由 GitHub Actions CI 自动执行）
- [ ] \`cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON && cmake --build build-guards && ctest --test-dir build-guards --output-on-failure\`（由 GitHub Actions CI 自动执行）

\`\`\`text
git ${REVERT_ARGS[*]} -> 干净通过，已推送至独立分支 ${REVERT_BRANCH}
\`\`\`

## 4. Explicitly Unverified Paths & Manual QA Boundary (Never Leave Blank)

### 4a. Blocking Human Interactive / Visual QA Required Before Merge (阻塞合入的人工交互验收项)

- **Blocking Manual QA Items**: Maintainer 确认回滚范围与 CI 绿灯后执行 SHA 锁定快速合入。

### 4b. Non-Blocking Platform / Long-Duration Boundary Disclosures (非阻塞跨平台/长时边界声明)

- **Not Run in This PR (Non-Blocking)**: 由远端 CI 在合并前执行双平台门禁复核。

## 5. Maintainer Stop-Line & Doc Sync Checklist

- [x] 本 PR 仅包含对 \`${MERGE_OID}\` 的干净反向提交（含其附带文档变更的对称撤销），零 \`docs/rfcs/\` 新增。
- [x] 原关联 Issue 已由 \`revert_pr.sh\` 重开并打回 \`ready\`，本 Revert PR 不使用自动关闭关键字。
- [x] **Maintainer Review Flag**: 请以 \`pr-stop-lines.yml\` 对反向补丁文件的实时判定为准；按分支保护规则由 Maintainer 审核合入。

## 6. Daily Integrated Smoke Recipe (日级综合冒烟点验剧本)

- **Smoke Surface**: \`SMOKE_SURFACE: headless-only\`
- **Preconditions**: 等待本 Revert PR 的 GitHub Actions CI 门禁全绿。
- **Smoke Commands / Interactive Steps**:
  \`\`\`bash
  bash tests/guards/ablation_verify.sh
  \`\`\`
- **Expected Observable Signal**: CI 与架构守卫全绿，确认回滚 PR #${PR_NUM} 后基线恢复健康。
EOF

if ! run_gh_capture pr create \
  --base "$BASE_REF" \
  --head "$REVERT_BRANCH" \
  --title "$REVERT_TITLE" \
  --body-file "$PR_BODY_FILE"; then
  echo "ERROR: 创建 Revert PR 失败，请手工清理远端分支 '${REVERT_BRANCH}' 或重试。" >&2
  exit 3
fi
REVERT_PR_URL="$(printf '%s' "$GH_LAST_OUT" | tr -d '\r' | tail -n 1)"

# 7. 自动重开关联 Issue、发表中文回滚原因与 Revert PR 链接评论，并恢复 ready（移除残留 in-progress）
REOPENED_LIST=()
for issue_num in "${LINKED_ISSUES[@]+"${LINKED_ISSUES[@]}"}"; do
  [[ -z "$issue_num" ]] && continue

  cat >"$ISSUE_COMMENT_FILE" <<EOF
### ⚠️ Revert-First 自动回滚重开通知

由于已合入的 **PR #${PR_NUM}**（提交 \`${MERGE_OID}\`）触发回滚，已自动创建回滚 PR 并重新开启本 Issue：

- **回滚原因**：${REASON}
- **关联回滚 PR**：${REVERT_PR_URL}
- **回滚分支与模式**：\`${REVERT_BRANCH}\`（\`${REVERT_MODE}\`）
- **后续动作**：已自动移除残留 \`in-progress\` 标签并重新挂载 \`ready\` 标签，待回滚 PR 合入后由流水线重新认领并修复根因。
EOF

  if ! run_gh_capture issue reopen "$issue_num"; then
    exit 3
  fi
  if ! run_gh_capture issue comment "$issue_num" --body-file "$ISSUE_COMMENT_FILE"; then
    exit 3
  fi
  if ! run_gh_capture issue edit "$issue_num" --add-label ready; then
    exit 3
  fi
  # 移除可能残留的 in-progress 标签（若原 Issue 未挂该标签也不阻断主流程）
  gh issue edit "$issue_num" --remove-label in-progress </dev/null >/dev/null 2>&1 || true
  REOPENED_LIST+=("$issue_num")
done

REOPENED_CSV="none"
if [[ "${#REOPENED_LIST[@]}" -gt 0 ]]; then
  REOPENED_CSV="$(IFS=','; echo "${REOPENED_LIST[*]}")"
fi

echo "REVERT_PR_URL=${REVERT_PR_URL}"
echo "REVERT_BRANCH=${REVERT_BRANCH}"
echo "REVERT_MODE=${REVERT_MODE}"
echo "REVERTED_COMMIT=${MERGE_OID}"
echo "REOPENED_ISSUES=${REOPENED_CSV}"
