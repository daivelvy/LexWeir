#!/usr/bin/env bash
set -euo pipefail

# LexWeir 每日 25 分钟驾驶舱中文高管战报生成器 (daily_digest.sh)
#
# 聚合指定时间窗内的已合入 PR 吞吐、开放队列状态、待 Maintainer 拍板的 P0/Stop-Line PR、
# 基于 `## 6. Daily Integrated Smoke Recipe` 过滤后的 10 分钟集成点验打勾清单，
# 以及复杂度加权（additions + deletions）10% 抽检盲盒推荐与 Top-3 非测试源码文件。
#
# 用法：
#   bash scripts/agent/daily_digest.sh [--since-hours <n>] [--out <path>] [--seed <str>] [-h|--help]
#
# 退出码：
#   0 - 战报生成成功（含时间窗内 0 合入的正常空态）。
#   1 - 缺少必需依赖命令（gh / python3）或落盘失败。
#   2 - CLI 参数非法。
#   3 - GitHub API 调用失败或 JSON 解析失败（fail-closed）。

SINCE_HOURS=24
OUT_PATH=""
SEED_STR=""

usage() {
  cat <<'EOF'
用法:
  bash scripts/agent/daily_digest.sh [--since-hours <n>] [--out <path>] [--seed <str>] [-h|--help]

选项:
  --since-hours <n>  统计时间窗口（小时，正整数，默认: 24）
  --out <path>       将生成的中文 Markdown 战报同时落盘到指定文件路径
  --seed <str>       复杂度加权 10% 随机抽检的确定性种子（默认取当前 UTC 日期 YYYY-MM-DD）
  -h, --help         显示本帮助信息
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --since-hours)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --since-hours 需要一个正整数小时值。" >&2
        exit 2
      fi
      SINCE_HOURS="$2"
      shift 2
      ;;
    --out)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --out 需要一个非空文件路径。" >&2
        exit 2
      fi
      OUT_PATH="$2"
      shift 2
      ;;
    --seed)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --seed 需要一个非空字符串。" >&2
        exit 2
      fi
      SEED_STR="$2"
      shift 2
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

if [[ ! "$SINCE_HOURS" =~ ^[0-9]+$ || "$SINCE_HOURS" -lt 1 ]]; then
  echo "ERROR: --since-hours 必须是 >= 1 的正整数（收到: '${SINCE_HOURS}'）。" >&2
  exit 2
fi

for cmd in gh python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: 未找到必需命令: $cmd" >&2
    exit 1
  fi
done

GH_ERR_FILE="$(mktemp /tmp/lexweir-daily-digest-gh.err.XXXXXX)"
TMP_OUT=""
cleanup() {
  rm -f "$GH_ERR_FILE" 2>/dev/null || true
  if [[ -n "$TMP_OUT" ]]; then
    rm -f "$TMP_OUT" 2>/dev/null || true
  fi
}
trap cleanup EXIT

GH_LAST_OUT=""
run_gh_json() {
  : >"$GH_ERR_FILE"
  if ! GH_LAST_OUT="$(gh "$@" </dev/null 2>"$GH_ERR_FILE")"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "ERROR: gh $* 执行失败 (fail-closed): ${gh_err:-$GH_LAST_OUT}" >&2
    exit 3
  fi
}

run_gh_json pr list --state merged --limit 100 --json number,title,url,mergedAt,additions,deletions,labels,files,body,mergeCommit
MERGED_PRS_JSON="$GH_LAST_OUT"

run_gh_json pr list --state open --limit 100 --json number,title,url,isDraft,headRefOid,headRefName,labels
OPEN_PRS_JSON="$GH_LAST_OUT"

run_gh_json issue list --label ready --state open --limit 100 --json number,title,state,labels,body
READY_ISSUES_JSON="$GH_LAST_OUT"

run_gh_json issue list --state open --limit 200 --json number
OPEN_ISSUES_JSON="$GH_LAST_OUT"

set +e
REPORT_MD="$(
  MERGED_PRS_JSON="$MERGED_PRS_JSON" \
  OPEN_PRS_JSON="$OPEN_PRS_JSON" \
  READY_ISSUES_JSON="$READY_ISSUES_JSON" \
  OPEN_ISSUES_JSON="$OPEN_ISSUES_JSON" \
  python3 - "$SINCE_HOURS" "$SEED_STR" <<'PY'
from __future__ import annotations

import hashlib
import json
import os
import random
import re
import subprocess
import sys
from datetime import datetime, timedelta, timezone
from typing import Any, Dict, List, Optional, Set, Tuple

since_hours = int(sys.argv[1])
seed_arg = sys.argv[2]


def parse_json_list(env_name: str, label: str) -> List[Dict[str, Any]]:
    raw = os.environ.get(env_name, "")
    try:
        parsed = json.loads(raw)
    except Exception as exc:
        print(f"ERROR: {label} JSON 解析失败 (fail-closed): {exc}", file=sys.stderr)
        sys.exit(3)
    if not isinstance(parsed, list):
        print(f"ERROR: {label} 预期返回 JSON 数组 (fail-closed)。", file=sys.stderr)
        sys.exit(3)
    return [item for item in parsed if isinstance(item, dict)]


def parse_iso_utc(raw: str) -> Optional[datetime]:
    text = (raw or "").strip()
    if not text:
        return None
    if text.endswith("Z"):
        text = text[:-1] + "+00:00"
    try:
        dt = datetime.fromisoformat(text)
    except ValueError:
        return None
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return dt.astimezone(timezone.utc)


def get_label_names(item: Dict[str, Any]) -> Set[str]:
    return {
        (lbl.get("name") or "").strip().lower()
        for lbl in (item.get("labels") or [])
        if isinstance(lbl, dict) and (lbl.get("name") or "").strip()
    }


def strip_fenced_code_blocks(text: str) -> str:
    out: List[str] = []
    fence_char: Optional[str] = None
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


def clean_single_line(text: str) -> str:
    return re.sub(r"\s+", " ", (text or "").strip())


def escape_md_cell(text: str) -> str:
    return clean_single_line(text).replace("|", "\\|")


blocker_keyword_re = re.compile(r"(?:depends\s+on|blocked\s+by|前置依赖)", re.IGNORECASE)
issue_ref_re = re.compile(r"#(\d+)")


def extract_blocker_nums(issue: Dict[str, Any]) -> List[int]:
    self_num = int(issue["number"])
    body = strip_fenced_code_blocks(issue.get("body") or "")
    deps: List[int] = []
    seen: Set[int] = set()
    for line in body.splitlines():
        m = blocker_keyword_re.search(line)
        if not m:
            continue
        suffix = line[m.end():]
        for ref_m in issue_ref_re.finditer(suffix):
            dep = int(ref_m.group(1))
            if dep != self_num and dep not in seen:
                seen.add(dep)
                deps.append(dep)
    return deps


def extract_smoke_section(body: str) -> str:
    lines = (body or "").splitlines()
    start_idx: Optional[int] = None
    section_re = re.compile(r"^##\s+(?:6\.?\s*)?.*Daily\s+Integrated\s+Smoke\s+Recipe", re.IGNORECASE)
    for idx, line in enumerate(lines):
        if section_re.search(line.strip()):
            start_idx = idx + 1
            break
    if start_idx is None:
        return ""
    collected: List[str] = []
    in_fence = False
    fence_char = ""
    fence_len = 0
    for line in lines[start_idx:]:
        stripped = line.lstrip(" \t")
        if not in_fence:
            fm = re.match(r"^(\x60{3,}|~{3,})", stripped)
            if fm:
                in_fence = True
                fence_char = fm.group(1)[0]
                fence_len = len(fm.group(1))
            elif re.match(r"^##\s+", stripped):
                break
        else:
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
                in_fence = False
        collected.append(line)
    return "\n".join(collected).strip()


def parse_smoke_surface(smoke_section: str) -> Optional[str]:
    if not smoke_section:
        return None
    # 先剥离 HTML 注释与围栏代码块，避免 PR 模板注释中的二选一示例误命中
    no_comments = re.sub(r"<!--[\s\S]*?-->", "", smoke_section)
    no_fences = strip_fenced_code_blocks(no_comments)
    # 优先匹配显式 Smoke Surface 字段行，再回退全文匹配
    field_m = re.search(
        r"Smoke\s+Surface[^\r\n]*SMOKE_SURFACE\s*:\s*(headless-only|interactive)\b",
        no_fences,
        re.IGNORECASE,
    )
    if field_m:
        return field_m.group(1).lower()
    m = re.search(r"SMOKE_SURFACE\s*:\s*(headless-only|interactive)\b", no_fences, re.IGNORECASE)
    if not m:
        return None
    return m.group(1).lower()


def extract_smoke_details(smoke_section: str) -> Tuple[str, List[str], str]:
    cleaned = re.sub(r"<!--[\s\S]*?-->", "", smoke_section or "").strip()
    preconditions = ""
    expected = ""
    commands: List[str] = []

    pre_m = re.search(r"^\s*[-*]\s*\*\*Preconditions\*\*\s*:\s*(.+)$", cleaned, re.IGNORECASE | re.MULTILINE)
    if pre_m:
        preconditions = clean_single_line(pre_m.group(1))

    exp_m = re.search(
        r"^\s*[-*]\s*\*\*Expected\s+Observable\s+Signal\*\*\s*:\s*(.+)$",
        cleaned,
        re.IGNORECASE | re.MULTILINE,
    )
    if exp_m:
        expected = clean_single_line(exp_m.group(1))

    # 提取围栏代码块中的具体命令或交互步骤
    in_fence = False
    fence_char = ""
    fence_len = 0
    block_lines: List[str] = []
    for line in cleaned.splitlines():
        stripped = line.lstrip(" \t")
        if not in_fence:
            fm = re.match(r"^(\x60{3,}|~{3,})", stripped)
            if fm:
                in_fence = True
                fence_char = fm.group(1)[0]
                fence_len = len(fm.group(1))
                block_lines = []
        else:
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
                in_fence = False
                for bl in block_lines:
                    s = bl.strip()
                    if s:
                        commands.append(s)
            else:
                block_lines.append(line)

    if not commands:
        # 若未用代码块，尝试抓取 Smoke Commands / Interactive Steps 下的列表行
        step_m = re.search(
            r"\*\*Smoke\s+Commands\s*/\s*Interactive\s+Steps\*\*\s*:\s*([\s\S]*?)(?:\n\s*[-*]\s*\*\*Expected|\Z)",
            cleaned,
            re.IGNORECASE,
        )
        if step_m:
            for ln in step_m.group(1).splitlines():
                s = ln.strip()
                if s:
                    commands.append(s)

    return preconditions, commands, expected


def is_legacy_ui_or_cli_pr(pr: Dict[str, Any]) -> bool:
    labels = get_label_names(pr)
    if labels.intersection({"area:studio", "area:cli", "area:ui", "ui", "gui"}):
        return True
    for f in (pr.get("files") or []):
        if not isinstance(f, dict):
            continue
        p = (f.get("path") or "").lstrip("./").lower()
        if (
            p.startswith("apps/studio/")
            or p.startswith("src/cli/")
            or p.endswith(".qml")
            or p == "scripts/agent/smoke_playground.sh"
        ):
            return True
    title = (pr.get("title") or "").lower()
    if re.search(r"\b(?:studio|qml|ui|gui|cli|wrap|plugin|smoke_playground)\b", title):
        return True
    return False


def is_test_or_doc_path(path: str) -> bool:
    p = (path or "").lstrip("./").lower()
    if not p:
        return True
    if p.startswith("tests/") or "/tests/" in p or p.startswith("docs/") or p.endswith(".md"):
        return True
    base = p.rsplit("/", 1)[-1]
    if re.match(r"^test_", base):
        return True
    if re.search(r"_tests?\.[^.]+$", base) or re.search(r"\.(?:test|spec)\.[^.]+$", base):
        return True
    return False


merged_prs = parse_json_list("MERGED_PRS_JSON", "gh pr list --state merged")
open_prs = parse_json_list("OPEN_PRS_JSON", "gh pr list --state open")
ready_issues = parse_json_list("READY_ISSUES_JSON", "gh issue list --label ready")
open_issues = parse_json_list("OPEN_ISSUES_JSON", "gh issue list --state open")

now_override = (os.environ.get("LEXWEIR_DAILY_DIGEST_NOW") or "").strip()
if now_override:
    now_dt = parse_iso_utc(now_override)
    if now_dt is None:
        print(f"ERROR: LEXWEIR_DAILY_DIGEST_NOW 格式非法: {now_override}", file=sys.stderr)
        sys.exit(2)
else:
    now_dt = datetime.now(timezone.utc)

cutoff_dt = now_dt - timedelta(hours=since_hours)
effective_seed = seed_arg if seed_arg else now_dt.strftime("%Y-%m-%d")

# 过滤时间窗内已合入 PR
window_prs: List[Dict[str, Any]] = []
for pr in merged_prs:
    if "number" not in pr:
        continue
    merged_at = parse_iso_utc(str(pr.get("mergedAt") or ""))
    if merged_at is None:
        continue
    if merged_at >= cutoff_dt:
        pr_copy = dict(pr)
        pr_copy["_merged_dt"] = merged_at
        window_prs.append(pr_copy)

window_prs.sort(key=lambda item: (item["_merged_dt"], int(item["number"])), reverse=True)

total_additions = sum(max(0, int(pr.get("additions") or 0)) for pr in window_prs)
total_deletions = sum(max(0, int(pr.get("deletions") or 0)) for pr in window_prs)
total_lines = total_additions + total_deletions

# 统计开放队列状态
changes_requested_prs = [
    pr for pr in open_prs
    if "number" in pr and not pr.get("isDraft") and "changes-requested" in get_label_names(pr)
]
changes_requested_prs.sort(key=lambda item: int(item["number"]))

open_issue_nums = {int(it["number"]) for it in open_issues if "number" in it}
open_list_truncated = len(open_issues) >= 200
dep_state_cache: Dict[int, bool] = {}


def is_issue_open(dep_num: int) -> bool:
    if dep_num in open_issue_nums:
        return True
    if not open_list_truncated:
        return False
    if dep_num not in dep_state_cache:
        proc = subprocess.run(
            ["gh", "issue", "view", str(dep_num), "--json", "state"],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        )
        if proc.returncode != 0:
            dep_state_cache[dep_num] = True
        else:
            try:
                st = (json.loads(proc.stdout).get("state") or "").upper()
                dep_state_cache[dep_num] = st == "OPEN"
            except Exception:
                dep_state_cache[dep_num] = True
    return dep_state_cache[dep_num]


claimable_ready: List[Dict[str, Any]] = []
blocked_ready: List[Tuple[Dict[str, Any], List[int]]] = []
in_progress_ready_count = 0

for issue in sorted((it for it in ready_issues if "number" in it), key=lambda x: int(x["number"])):
    labels = get_label_names(issue)
    if "in-progress" in labels:
        in_progress_ready_count += 1
        continue
    deps = extract_blocker_nums(issue)
    open_deps = [d for d in deps if is_issue_open(d)]
    if open_deps:
        blocked_ready.append((issue, open_deps))
    else:
        claimable_ready.append(issue)

# 板块 2：待 Maintainer 拍板收件箱（OPEN 且含 stop-line-hit / blocked:p0 / needs-human-review）
decision_label_set = {"stop-line-hit", "blocked:p0", "needs-human-review"}
decision_prs: List[Tuple[Dict[str, Any], List[str]]] = []
for pr in sorted((p for p in open_prs if "number" in p), key=lambda x: int(x["number"])):
    lbls = get_label_names(pr)
    hit_lbls = sorted(lbls.intersection(decision_label_set))
    if hit_lbls:
        decision_prs.append((pr, hit_lbls))

# 板块 3：今日 main 10 分钟集成点验清单
headless_covered: List[Dict[str, Any]] = []
unclassified_non_ui: List[Dict[str, Any]] = []
interactive_items: List[Tuple[Dict[str, Any], str, str, List[str], str]] = []

for pr in window_prs:
    smoke_sec = extract_smoke_section(str(pr.get("body") or ""))
    surface = parse_smoke_surface(smoke_sec)
    if surface == "headless-only":
        headless_covered.append(pr)
    elif surface == "interactive":
        pre, cmds, exp = extract_smoke_details(smoke_sec)
        interactive_items.append((pr, "interactive", pre, cmds, exp))
    else:
        if is_legacy_ui_or_cli_pr(pr):
            pre, cmds, exp = extract_smoke_details(smoke_sec)
            interactive_items.append((pr, "legacy-ui-cli-fallback", pre, cmds, exp))
        else:
            unclassified_non_ui.append(pr)

# 板块 4：今日 10% 随机抽检盲盒（复杂度加权 additions + deletions，优先 auto-reviewed:low-risk）
selected_spot_pr: Optional[Dict[str, Any]] = None
spot_pool_label = ""
spot_weight = 0
spot_total_weight = 0
spot_top_files: List[Tuple[str, int, int, int]] = []
spot_files_fallback_all = False

if window_prs:
    auto_pool = [pr for pr in window_prs if "auto-reviewed:low-risk" in get_label_names(pr)]
    if auto_pool:
        pool = sorted(auto_pool, key=lambda x: int(x["number"]))
        spot_pool_label = "优先池（`auto-reviewed:low-risk` 自动合入单）"
    else:
        pool = sorted(window_prs, key=lambda x: int(x["number"]))
        spot_pool_label = "回退池（当前时间窗无 `auto-reviewed:low-risk` 单，按全量已合入 PR 加权）"

    weights = [max(1, int(p.get("additions") or 0) + int(p.get("deletions") or 0)) for p in pool]
    spot_total_weight = sum(weights)
    seed_digest = hashlib.sha256(effective_seed.encode("utf-8")).hexdigest()
    rng = random.Random(int(seed_digest, 16))
    ticket = rng.randrange(spot_total_weight)
    acc = 0
    for pr, w in zip(pool, weights):
        acc += w
        if ticket < acc:
            selected_spot_pr = pr
            spot_weight = w
            break

    if selected_spot_pr is not None:
        raw_files = [f for f in (selected_spot_pr.get("files") or []) if isinstance(f, dict) and f.get("path")]
        src_files: List[Tuple[str, int, int, int]] = []
        all_files: List[Tuple[str, int, int, int]] = []
        for f in raw_files:
            fpath = str(f.get("path") or "")
            fadd = max(0, int(f.get("additions") or 0))
            fdel = max(0, int(f.get("deletions") or 0))
            ftot = fadd + fdel
            all_files.append((fpath, fadd, fdel, ftot))
            if not is_test_or_doc_path(fpath):
                src_files.append((fpath, fadd, fdel, ftot))
        src_files.sort(key=lambda item: (-item[3], item[0]))
        all_files.sort(key=lambda item: (-item[3], item[0]))
        if src_files:
            spot_top_files = src_files[:3]
        else:
            spot_files_fallback_all = True
            spot_top_files = all_files[:3]

# 生成 1 页中文 Markdown 战报
out: List[str] = []
out.append("# LexWeir 每日 25 分钟驾驶舱战报")
out.append("")
out.append(
    f"- **统计窗口**：过去 `{since_hours}` 小时（`{cutoff_dt.strftime('%Y-%m-%d %H:%M:%SZ')}` ~ "
    f"`{now_dt.strftime('%Y-%m-%d %H:%M:%SZ')}`）"
)
out.append(f"- **抽检种子 (`--seed`)**：`{effective_seed}`")
out.append("")

# 板块 1
out.append("## 1. 产线吞吐总览")
out.append("")
out.append(
    f"- **时间窗已合入 PR**：`{len(window_prs)}` 个（累计改动 `+{total_additions} / -{total_deletions}`，合计 `{total_lines}` 行）"
)
out.append(
    f"- **当前开放队列**：`changes-requested` 返工 PR `{len(changes_requested_prs)}` 个 ｜ "
    f"可领 `ready` Issue `{len(claimable_ready)}` 个 ｜ 被阻塞 `ready` Issue `{len(blocked_ready)}` 个"
    + (f"（另 `{in_progress_ready_count}` 个带 `in-progress`）" if in_progress_ready_count else "")
)
if blocked_ready:
    blocked_summary = "；".join(
        f"#{int(it['number'])}（等待 {', '.join(f'#{d}' for d in deps)}）"
        for it, deps in blocked_ready
    )
    out.append(f"- **阻塞明细**：{blocked_summary}")
out.append("")

if window_prs:
    out.append("| PR | 标题 | 规模 | 合入时间 (UTC) | 标记 |")
    out.append("| :--- | :--- | :--- | :--- | :--- |")
    for pr in window_prs:
        num = int(pr["number"])
        title = escape_md_cell(str(pr.get("title") or ""))
        add_n = max(0, int(pr.get("additions") or 0))
        del_n = max(0, int(pr.get("deletions") or 0))
        m_str = pr["_merged_dt"].strftime("%Y-%m-%d %H:%M")
        lbls = get_label_names(pr)
        tags: List[str] = []
        if "auto-reviewed:low-risk" in lbls:
            tags.append("`auto-reviewed:low-risk`")
        if "stop-line-hit" in lbls:
            tags.append("`stop-line-hit`")
        if "ready-for-manual-qa" in lbls:
            tags.append("`ready-for-manual-qa`")
        tag_text = " ".join(tags) if tags else "常规合入"
        out.append(f"| #{num} | {title} | `+{add_n} / -{del_n}` | `{m_str}` | {tag_text} |")
else:
    out.append("> 当前时间窗内共有 `0` 个已合入 PR（空态正常，无新增合并吞吐）。")
out.append("")

# 板块 2
out.append("## 2. 待 Maintainer 拍板收件箱（唯一需人工拍板的 P0 / Stop-Line 清单）")
out.append("")
if decision_prs:
    out.append(f"共 `{len(decision_prs)}` 个开放 PR 命中人工拍板红线（`stop-line-hit` / `blocked:p0` / `needs-human-review`）：")
    out.append("")
    for pr, hit_lbls in decision_prs:
        num = int(pr["number"])
        title = clean_single_line(str(pr.get("title") or ""))
        sha = (pr.get("headRefOid") or "").strip()
        draft_note = " `[草稿]`" if pr.get("isDraft") else ""
        lbl_md = ", ".join(f"`{l}`" for l in hit_lbls)
        out.append(f"- **PR #{num}**{draft_note}：{title}")
        out.append(f"  - 命中标签：{lbl_md}")
        if sha:
            out.append(f"  - 锁定 SHA 合入命令：`bash scripts/agent/merge_pr.sh --pr {num} --sha {sha}`")
        else:
            out.append("  - 锁定 SHA 合入命令：`（缺失 headRefOid，请人工核对后再合入）`")
else:
    out.append("当前无待 Maintainer 拍板的 `stop-line-hit`、`blocked:p0` 或 `needs-human-review` PR。")
out.append("")

# 板块 3
out.append("## 3. 今日 `main` 10 分钟集成点验清单")
out.append("")
out.append("一键启动预灌真流量验收沙盒：`bash scripts/agent/smoke_playground.sh`")
out.append("")
if interactive_items:
    out.append(f"以下 `{len(interactive_items)}` 个已合入 PR 需要人工交互/视觉点验（已自动剔除 `SMOKE_SURFACE: headless-only` 纯后端单）：")
    out.append("")
    for pr, mode, pre, cmds, exp in interactive_items:
        num = int(pr["number"])
        title = clean_single_line(str(pr.get("title") or ""))
        badge = "`SMOKE_SURFACE: interactive`" if mode == "interactive" else "`未声明 SMOKE_SURFACE（旧 UI/CLI PR 兜底）`"
        out.append(f"- [ ] **PR #{num}**：{title}（{badge}）")
        if pre:
            out.append(f"  - 前置条件：{pre}")
        if cmds:
            out.append("  - 点验步骤：")
            for cmd_line in cmds[:8]:
                out.append(f"    - `{cmd_line}`")
        else:
            out.append("  - 点验步骤：请启动 `bash scripts/agent/smoke_playground.sh` 并对照 PR 正文核验核心交互路径。")
        if exp:
            out.append(f"  - 预期可观测信号：{exp}")
else:
    out.append("今日时间窗内无需要人工交互点验的 `SMOKE_SURFACE: interactive` 或旧 UI/CLI 兜底 PR。")
out.append("")

if headless_covered or unclassified_non_ui:
    folded_total = len(headless_covered) + len(unclassified_non_ui)
    out.append("<details>")
    out.append(
        f"<summary>已由无头门禁覆盖（免人工点验）：共 {folded_total} 个 PR"
        f"（其中显式声明 <code>SMOKE_SURFACE: headless-only</code> {len(headless_covered)} 个"
        + (f"，未声明字段的非 UI/CLI 旧单 {len(unclassified_non_ui)} 个" if unclassified_non_ui else "")
        + "）</summary>"
    )
    out.append("")
    for pr in headless_covered:
        num = int(pr["number"])
        title = clean_single_line(str(pr.get("title") or ""))
        out.append(f"- **PR #{num}**：{title}（`SMOKE_SURFACE: headless-only`）")
    for pr in unclassified_non_ui:
        num = int(pr["number"])
        title = clean_single_line(str(pr.get("title") or ""))
        out.append(f"- **PR #{num}**：{title}（未声明 `SMOKE_SURFACE`，非 UI/CLI 变更）")
    out.append("")
    out.append("</details>")
    out.append("")

# 板块 4
out.append("## 4. 今日 10% 随机抽检盲盒（复杂度加权）")
out.append("")
if selected_spot_pr is not None:
    s_num = int(selected_spot_pr["number"])
    s_title = clean_single_line(str(selected_spot_pr.get("title") or ""))
    s_add = max(0, int(selected_spot_pr.get("additions") or 0))
    s_del = max(0, int(selected_spot_pr.get("deletions") or 0))
    pct = (spot_weight * 100.0 / spot_total_weight) if spot_total_weight > 0 else 100.0
    out.append(f"- **抽中 PR**：**PR #{s_num}** — {s_title}")
    out.append(f"- **抽检来源**：{spot_pool_label}")
    out.append(f"- **复杂度权重**：`+{s_add} / -{s_del}`（权重 `{spot_weight}` / 池总权重 `{spot_total_weight}`，占比 `{pct:.1f}%`，种子 `{effective_seed}`）")
    if spot_top_files:
        if spot_files_fallback_all:
            out.append("- **改动行数 Top-3 文件（该 PR 无非测试源码文件，已回退列出全部变动 Top-3）**：")
        else:
            out.append("- **改动行数最多的 Top-3 非测试源码文件**：")
        for idx, (fpath, fadd, fdel, ftot) in enumerate(spot_top_files, start=1):
            out.append(f"  {idx}. `{fpath}`（`+{fadd} / -{fdel}`，共 `{ftot}` 行）")
    else:
        out.append("- **改动文件**：该 PR 无文件变动明细。")
    out.append(f"- **快速回滚预案（若抽检发现回归）**：`bash scripts/agent/revert_pr.sh --pr {s_num} --reason \"<填写至少 4 个汉字的中文回滚原因>\"`")
else:
    out.append("当前时间窗内无已合入 PR 可供 10% 随机抽检。")
out.append("")

sys.stdout.write("\n".join(out))
PY
)"
PY_RC=$?
set -e

if [[ "$PY_RC" -ne 0 ]]; then
  exit "$PY_RC"
fi

if [[ -n "$OUT_PATH" ]]; then
  OUT_DIR="$(dirname "$OUT_PATH")"
  mkdir -p "$OUT_DIR"
  TMP_OUT="$(mktemp "${OUT_DIR}/.lexweir-daily-digest.XXXXXX")"
  printf '%s\n' "$REPORT_MD" >"$TMP_OUT"
  mv "$TMP_OUT" "$OUT_PATH"
  TMP_OUT=""
fi

printf '%s\n' "$REPORT_MD"
