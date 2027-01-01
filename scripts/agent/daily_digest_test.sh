#!/usr/bin/env bash
set -euo pipefail

# Deterministic offline regression test suite for scripts/agent/daily_digest.sh
# and .github/workflows/nightly-sanitizers.yml contract checks:
# 1. Full 4-section Chinese digest generation:
#    - Isolates multi-line `hint:` stderr noise from `gh --json` (exit 0) without corrupting JSON.
#    - Filters merged PRs strictly by `--since-hours` window (excludes older PR #99).
#    - Reports throughput totals and open queue counts (`changes-requested`, claimable vs blocked `ready`,
#      ignoring fenced code blocks in Issue #303).
#    - Section 2 lists ONLY OPEN PRs carrying `stop-line-hit`, `blocked:p0`, or `needs-human-review`
#      with exact `bash scripts/agent/merge_pr.sh --pr <num> --sha <headRefOid>` commands.
#    - Section 3 prints `bash scripts/agent/smoke_playground.sh` first, folds `SMOKE_SURFACE: headless-only`
#      PR #101 (even with HTML comment mentioning `interactive`), puts `SMOKE_SURFACE: interactive` PR #102
#      (even with HTML comment mentioning `headless-only`) and legacy UI/CLI fallback PR #103 into the
#      `- [ ]` interactive checklist, and folds non-UI/CLI unclassified PR #104.
#    - Section 4 deterministically selects 1 PR under fixed `--seed` from the `auto-reviewed:low-risk`
#      priority pool weighted by `additions + deletions`, lists Top-3 non-test source files (excluding
#      larger `tests/*` and `docs/*.md` edits), and writes identical output to `--out <file>`.
# 2. Empty window (0 merged PRs, 0 pending P0 PRs): exits 0 cleanly with all 4 sections rendered.
# 3. Fallback pool (merged PRs without `auto-reviewed:low-risk`): still picks deterministically and lists Top-3 files.
# 4. Fail-closed on GitHub API failure (exit 3, surfaces stderr diagnostic) and invalid JSON (exit 3).
# 5. CLI argument validation (`--since-hours 0`, `--since-hours abc`, unknown flag -> exit 2; `--help` -> exit 0).
# 6. `.github/workflows/nightly-sanitizers.yml` structural & YAML validity check.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd -P)"
DAILY_DIGEST_SRC="${SCRIPT_DIR}/daily_digest.sh"
NIGHTLY_YML="${REPO_ROOT}/.github/workflows/nightly-sanitizers.yml"

if [[ ! -x "$DAILY_DIGEST_SRC" ]]; then
  echo "[FAIL] scripts/agent/daily_digest.sh is missing or not executable" >&2
  exit 1
fi

TMP_ROOT="$(cd "$(mktemp -d /tmp/lexweir-daily-digest-test.XXXXXX)" && pwd -P)"
trap 'rm -rf "$TMP_ROOT"' EXIT

STUB_BIN="${TMP_ROOT}/bin"
mkdir -p "$STUB_BIN"

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
SCENARIO="${STUB_SCENARIO:-normal}"

if [[ "$SCENARIO" == "api_error" ]]; then
  echo "HTTP 503: Service Unavailable from GitHub GraphQL API" >&2
  exit 1
fi

if [[ "$SCENARIO" == "bad_json" ]]; then
  printf '{not valid json'
  exit 0
fi

# Emit multi-line hint noise on stderr even on exit 0 to enforce strict stderr isolation
cat >&2 <<'HINT'
hint: gh wrapper notice: cached token active
hint: checking repository metadata
HINT

if [[ "${1:-}" == "pr" && "${2:-}" == "list" ]]; then
  if [[ "$*" == *"--state merged"* ]]; then
    if [[ "$SCENARIO" == "empty" ]]; then
      echo '[]'
      exit 0
    fi
    if [[ "$SCENARIO" == "fallback_pool" ]]; then
      cat <<'JSON'
[
  {
    "number": 150,
    "title": "feat(pipeline): 非自动单复杂度回退测试",
    "url": "https://github.com/daivelvy/LexWeir/pull/150",
    "mergedAt": "2027-01-01T20:00:00Z",
    "additions": 180,
    "deletions": 20,
    "labels": [{"name": "stop-line-hit"}],
    "mergeCommit": {"oid": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
    "files": [
      {"path": "tests/pipeline/big_test.cpp", "additions": 900, "deletions": 0},
      {"path": "src/pipeline/secret_vault.cpp", "additions": 120, "deletions": 10},
      {"path": "src/pipeline/sse_restorer.cpp", "additions": 50, "deletions": 5},
      {"path": "docs/subsystems/secret-vault-sse.md", "additions": 200, "deletions": 0}
    ],
    "body": "## 6. Daily Integrated Smoke Recipe\n- **Smoke Surface**: `SMOKE_SURFACE: headless-only`"
  }
]
JSON
      exit 0
    fi

    cat <<'JSON'
[
  {
    "number": 101,
    "title": "feat(net): 无头纯后端优化与连接池调优",
    "url": "https://github.com/daivelvy/LexWeir/pull/101",
    "mergedAt": "2027-01-01T22:00:00Z",
    "additions": 400,
    "deletions": 100,
    "labels": [{"name": "auto-reviewed:low-risk"}],
    "mergeCommit": {"oid": "1010101010101010101010101010101010101010"},
    "files": [
      {"path": "tests/net/big_gateway_test.cpp", "additions": 800, "deletions": 100},
      {"path": "docs/subsystems/streaming-proxy-core.md", "additions": 600, "deletions": 50},
      {"path": "src/net/gateway_server.cpp", "additions": 200, "deletions": 40},
      {"path": "src/policy/agent_router.cpp", "additions": 120, "deletions": 30},
      {"path": "src/cli/main.cpp", "additions": 80, "deletions": 20},
      {"path": "src/core/arena.cpp", "additions": 15, "deletions": 5}
    ],
    "body": "## 1. Semantic Change Description\nCloses #501\n\n## 6. Daily Integrated Smoke Recipe\n<!-- 二选一：SMOKE_SURFACE: headless-only 或 SMOKE_SURFACE: interactive -->\n- **Smoke Surface**: `SMOKE_SURFACE: headless-only`\n- **Preconditions**: 无\n- **Smoke Commands / Interactive Steps**:\n```bash\nctest --test-dir build-guards\n```\n- **Expected Observable Signal**: 全绿"
  },
  {
    "number": 102,
    "title": "feat(studio): 新增实时连接池热力看板交互",
    "url": "https://github.com/daivelvy/LexWeir/pull/102",
    "mergedAt": "2027-01-01T21:00:00Z",
    "additions": 30,
    "deletions": 10,
    "labels": [{"name": "auto-reviewed:low-risk"}],
    "mergeCommit": {"oid": "1020102010201020102010201020102010201020"},
    "files": [
      {"path": "apps/studio/qml/PoolsView.qml", "additions": 25, "deletions": 5},
      {"path": "apps/studio/tests/studio_viewmodel_test.cpp", "additions": 50, "deletions": 0}
    ],
    "body": "## 1. Semantic Change Description\nCloses #502\n\n## 6. Daily Integrated Smoke Recipe\n<!-- 模板注释提及 SMOKE_SURFACE: headless-only 不得误判 -->\n- **Smoke Surface**: `SMOKE_SURFACE: interactive`\n- **Preconditions**: 已构建 build-control-plane 与 build-studio\n- **Smoke Commands / Interactive Steps**:\n```bash\nbash scripts/agent/smoke_playground.sh\n# 点击 Pools 页签检查冷却态\n```\n- **Expected Observable Signal**: 窗口右上角显示 LIVE · UDS 且冷却倒计时跳动"
  },
  {
    "number": 103,
    "title": "feat(studio): 旧版 UI 布局修复无第六节",
    "url": "https://github.com/daivelvy/LexWeir/pull/103",
    "mergedAt": "2027-01-01T20:30:00Z",
    "additions": 60,
    "deletions": 20,
    "labels": [{"name": "ready-for-manual-qa"}],
    "mergeCommit": {"oid": "1030103010301030103010301030103010301030"},
    "files": [
      {"path": "apps/studio/qml/Main.qml", "additions": 60, "deletions": 20}
    ],
    "body": "## 1. Semantic Change Description\nCloses #503\n旧 PR 尚未包含 Daily Integrated Smoke Recipe。"
  },
  {
    "number": 104,
    "title": "docs: 补充文档错别字修正",
    "url": "https://github.com/daivelvy/LexWeir/pull/104",
    "mergedAt": "2027-01-01T19:00:00Z",
    "additions": 5,
    "deletions": 5,
    "labels": [],
    "mergeCommit": {"oid": "1040104010401040104010401040104010401040"},
    "files": [
      {"path": "docs/subsystems/cli-wrap.md", "additions": 5, "deletions": 5}
    ],
    "body": "纯文档旧单，无 SMOKE_SURFACE 字段。"
  },
  {
    "number": 99,
    "title": "feat(old): 72 小时前的过期合入 PR",
    "url": "https://github.com/daivelvy/LexWeir/pull/99",
    "mergedAt": "2026-12-29T10:00:00Z",
    "additions": 999,
    "deletions": 111,
    "labels": [{"name": "auto-reviewed:low-risk"}],
    "mergeCommit": {"oid": "9999999999999999999999999999999999999999"},
    "files": [
      {"path": "src/net/old_file.cpp", "additions": 999, "deletions": 111}
    ],
    "body": "## 6. Daily Integrated Smoke Recipe\n- **Smoke Surface**: `SMOKE_SURFACE: interactive`"
  }
]
JSON
    exit 0
  fi

  if [[ "$*" == *"--state open"* ]]; then
    if [[ "$SCENARIO" == "empty" ]]; then
      echo '[]'
      exit 0
    fi
    cat <<'JSON'
[
  {
    "number": 201,
    "title": "chore(workflow): 命中 Stop-Line 待人工拍板",
    "url": "https://github.com/daivelvy/LexWeir/pull/201",
    "isDraft": false,
    "headRefOid": "1111111111111111111111111111111111111111",
    "headRefName": "feat/issue-201-stop-line",
    "labels": [{"name": "stop-line-hit"}, {"name": "needs-human-review"}]
  },
  {
    "number": 202,
    "title": "fix(net): 严重 P0 阻塞待拍板",
    "url": "https://github.com/daivelvy/LexWeir/pull/202",
    "isDraft": false,
    "headRefOid": "2222222222222222222222222222222222222222",
    "headRefName": "feat/issue-202-p0",
    "labels": [{"name": "blocked:p0"}]
  },
  {
    "number": 203,
    "title": "feat(policy): 低风险自动合入候选不应进拍板箱",
    "url": "https://github.com/daivelvy/LexWeir/pull/203",
    "isDraft": false,
    "headRefOid": "3333333333333333333333333333333333333333",
    "headRefName": "feat/issue-203-p2",
    "labels": [{"name": "auto-reviewed:low-risk"}]
  },
  {
    "number": 204,
    "title": "fix(cli): 返工中 PR",
    "url": "https://github.com/daivelvy/LexWeir/pull/204",
    "isDraft": false,
    "headRefOid": "4444444444444444444444444444444444444444",
    "headRefName": "feat/issue-204-rework",
    "labels": [{"name": "changes-requested"}]
  }
]
JSON
    exit 0
  fi
fi

if [[ "${1:-}" == "issue" && "${2:-}" == "list" ]]; then
  if [[ "$SCENARIO" == "empty" ]]; then
    echo '[]'
    exit 0
  fi
  if [[ "$*" == *"--label ready"* ]]; then
    cat <<'JSON'
[
  {
    "number": 301,
    "title": "无阻塞可领任务",
    "state": "OPEN",
    "labels": [{"name": "ready"}],
    "body": "前置依赖：无"
  },
  {
    "number": 302,
    "title": "被 #305 阻塞的任务",
    "state": "OPEN",
    "labels": [{"name": "ready"}],
    "body": "前置依赖：#305"
  },
  {
    "number": 303,
    "title": "代码块中的假依赖不应阻塞",
    "state": "OPEN",
    "labels": [{"name": "ready"}],
    "body": "说明文本\n```text\nDepends on #305\n```"
  }
]
JSON
    exit 0
  fi
  cat <<'JSON'
[
  {"number": 301},
  {"number": 302},
  {"number": 303},
  {"number": 305}
]
JSON
  exit 0
fi

echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# ---------------------------------------------------------------------------
# Case 1: Full 4-section report, SMOKE_SURFACE filtering, P0 inbox, queue counts,
# deterministic weighted spot-check, Top-3 non-test source files, and --out write
# ---------------------------------------------------------------------------
OUT_FILE_1="${TMP_ROOT}/out/digest-1.md"
OUT_FILE_2="${TMP_ROOT}/out/digest-2.md"

REPORT_1="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="normal" \
  LEXWEIR_DAILY_DIGEST_NOW="2027-01-02T00:00:00Z" \
    bash "$DAILY_DIGEST_SRC" --since-hours 24 --seed "fixed-seed-42" --out "$OUT_FILE_1"
)"

REPORT_2="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="normal" \
  LEXWEIR_DAILY_DIGEST_NOW="2027-01-02T00:00:00Z" \
    bash "$DAILY_DIGEST_SRC" --since-hours 24 --seed "fixed-seed-42" --out "$OUT_FILE_2"
)"

if [[ ! -s "$OUT_FILE_1" ]]; then
  echo "[FAIL] Case 1 did not create non-empty --out file: $OUT_FILE_1" >&2
  exit 1
fi
if ! cmp -s "$OUT_FILE_1" "$OUT_FILE_2"; then
  echo "[FAIL] Case 1 fixed --seed did not produce byte-identical output!" >&2
  diff -u "$OUT_FILE_1" "$OUT_FILE_2" >&2 || true
  exit 1
fi
if [[ "$REPORT_1" != "$(cat "$OUT_FILE_1")" ]]; then
  echo "[FAIL] Case 1 stdout and --out file contents diverged!" >&2
  exit 1
fi

# Verify all 4 sections & throughput math (PR #101+#102+#103+#104 = 4 PRs, +495 / -135, excluding PR #99)
python3 - "$OUT_FILE_1" <<'PY'
import re, sys

text = open(sys.argv[1], "r", encoding="utf-8").read()

required_fragments = [
    "# LexWeir 每日 25 分钟驾驶舱战报",
    "## 1. 产线吞吐总览",
    "时间窗已合入 PR**：`4` 个（累计改动 `+495 / -135`，合计 `630` 行）",
    "`changes-requested` 返工 PR `1` 个 ｜ 可领 `ready` Issue `2` 个 ｜ 被阻塞 `ready` Issue `1` 个",
    "#302（等待 #305）",
    "## 2. 待 Maintainer 拍板收件箱",
    "bash scripts/agent/merge_pr.sh --pr 201 --sha 1111111111111111111111111111111111111111",
    "bash scripts/agent/merge_pr.sh --pr 202 --sha 2222222222222222222222222222222222222222",
    "## 3. 今日 `main` 10 分钟集成点验清单",
    "bash scripts/agent/smoke_playground.sh",
    "- [ ] **PR #102**：feat(studio): 新增实时连接池热力看板交互",
    "窗口右上角显示 LIVE · UDS 且冷却倒计时跳动",
    "- [ ] **PR #103**：feat(studio): 旧版 UI 布局修复无第六节",
    "已由无头门禁覆盖（免人工点验）",
    "## 4. 今日 10% 随机抽检盲盒",
]
for frag in required_fragments:
    if frag not in text:
        raise AssertionError(f"Case 1 missing expected fragment: {frag!r}\n---\n{text}")

# Expired PR #99 must never appear anywhere in the 24h digest
if "#99" in text or "过期合入 PR" in text:
    raise AssertionError("Case 1 included out-of-window PR #99!")

# Section 2 must NOT include PR #203 (auto-reviewed:low-risk) or PR #204 (changes-requested)
sec2 = text.split("## 2. 待 Maintainer 拍板收件箱", 1)[1].split("## 3. 今日", 1)[0]
if "#203" in sec2 or "#204" in sec2:
    raise AssertionError(f"Case 1 Section 2 leaked non-P0/Stop-Line PRs:\n{sec2}")

# Section 3 checklist must NOT include headless-only PR #101 or non-UI doc PR #104 as `- [ ]` items
sec3 = text.split("## 3. 今日", 1)[1].split("## 4. 今日", 1)[0]
if "- [ ] **PR #101**" in sec3:
    raise AssertionError(f"Case 1 Section 3 failed to filter out SMOKE_SURFACE: headless-only PR #101!\n{sec3}")
if "- [ ] **PR #104**" in sec3:
    raise AssertionError(f"Case 1 Section 3 erroneously included non-UI doc PR #104 in interactive checklist!\n{sec3}")
# PR #101 MUST be inside the <details> folded summary
details_part = sec3.split("<details>", 1)[1] if "<details>" in sec3 else ""
if "**PR #101**" not in details_part:
    raise AssertionError(f"Case 1 Section 3 missing PR #101 inside folded headless-only summary!\n{sec3}")

# Section 4 must pick from auto-reviewed:low-risk pool (#101 or #102), never #103/#104
sec4 = text.split("## 4. 今日", 1)[1]
if "优先池" not in sec4:
    raise AssertionError(f"Case 1 Section 4 did not use auto-reviewed:low-risk priority pool!\n{sec4}")
if not ("**PR #101**" in sec4 or "**PR #102**" in sec4):
    raise AssertionError(f"Case 1 Section 4 picked outside auto-reviewed:low-risk pool!\n{sec4}")
PY

# Verify weighted sampling & Top-3 non-test source files specifically when PR #101 (weight 500 vs 40) is picked
PICKED_101=0
PICKED_102=0
VERIFIED_TOP3=0
for i in $(seq 1 25); do
  R_SAMPLE="$(
    PATH="${STUB_BIN}:${PATH}" \
    STUB_SCENARIO="normal" \
    LEXWEIR_DAILY_DIGEST_NOW="2027-01-02T00:00:00Z" \
      bash "$DAILY_DIGEST_SRC" --since-hours 24 --seed "weight-probe-${i}"
  )"
  SEC4_SAMPLE="${R_SAMPLE##*## 4. 今日 10% 随机抽检盲盒}"
  if grep -Fq "**PR #101**" <<<"$SEC4_SAMPLE"; then
    PICKED_101=$((PICKED_101 + 1))
    if [[ "$VERIFIED_TOP3" -eq 0 ]]; then
      python3 - "$SEC4_SAMPLE" <<'PY'
import sys
s = sys.argv[1]
expected_top3 = [
    "1. `src/net/gateway_server.cpp`（`+200 / -40`，共 `240` 行）",
    "2. `src/policy/agent_router.cpp`（`+120 / -30`，共 `150` 行）",
    "3. `src/cli/main.cpp`（`+80 / -20`，共 `100` 行）",
]
for line in expected_top3:
    if line not in s:
        raise AssertionError(f"Top-3 non-test source file mismatch! Expected {line!r} in:\n{s}")
for excluded in ("tests/net/big_gateway_test.cpp", "docs/subsystems/streaming-proxy-core.md", "src/core/arena.cpp"):
    if excluded in s:
        raise AssertionError(f"Excluded test/doc/4th file leaked into Top-3: {excluded!r}\n{s}")
PY
      VERIFIED_TOP3=1
    fi
  elif grep -Fq "**PR #102**" <<<"$SEC4_SAMPLE"; then
    PICKED_102=$((PICKED_102 + 1))
  else
    echo "[FAIL] Weighted probe picked unexpected PR outside auto-reviewed:low-risk pool: $SEC4_SAMPLE" >&2
    exit 1
  fi
done

if [[ "$VERIFIED_TOP3" -ne 1 || "$PICKED_101" -le "$PICKED_102" ]]; then
  echo "[FAIL] Complexity-weighted sampling failed (PICKED_101=${PICKED_101}, PICKED_102=${PICKED_102}, VERIFIED_TOP3=${VERIFIED_TOP3})" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 2: Empty window (0 merged PRs, 0 open PRs, 0 ready issues) exits 0 cleanly
# ---------------------------------------------------------------------------
EMPTY_REPORT="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="empty" \
  LEXWEIR_DAILY_DIGEST_NOW="2027-01-02T00:00:00Z" \
    bash "$DAILY_DIGEST_SRC" --since-hours 24 --seed "empty-seed"
)"
if ! grep -Fq "共有 \`0\` 个已合入 PR" <<<"$EMPTY_REPORT" || \
   ! grep -Fq "bash scripts/agent/smoke_playground.sh" <<<"$EMPTY_REPORT" || \
   ! grep -Fq "当前时间窗内无已合入 PR 可供 10% 随机抽检" <<<"$EMPTY_REPORT"; then
  echo "[FAIL] Case 2 empty-state report missing expected empty messages:" >&2
  printf '%s\n' "$EMPTY_REPORT" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 3: Fallback pool when no `auto-reviewed:low-risk` PR exists in window
# ---------------------------------------------------------------------------
FALLBACK_REPORT="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="fallback_pool" \
  LEXWEIR_DAILY_DIGEST_NOW="2027-01-02T00:00:00Z" \
    bash "$DAILY_DIGEST_SRC" --since-hours 24 --seed "fallback-seed"
)"
if ! grep -Fq "回退池" <<<"$FALLBACK_REPORT" || \
   ! grep -Fq "**PR #150**" <<<"$FALLBACK_REPORT" || \
   ! grep -Fq "1. \`src/pipeline/secret_vault.cpp\`" <<<"$FALLBACK_REPORT" || \
   grep -Fq "tests/pipeline/big_test.cpp" <<<"$FALLBACK_REPORT"; then
  echo "[FAIL] Case 3 fallback pool report mismatch:" >&2
  printf '%s\n' "$FALLBACK_REPORT" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 4: GitHub API error & invalid JSON fail closed (exit 3) with diagnostics
# ---------------------------------------------------------------------------
set +e
ERR_API="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="api_error" \
    bash "$DAILY_DIGEST_SRC" 2>&1
)"
RC_API=$?
ERR_JSON="$(
  PATH="${STUB_BIN}:${PATH}" \
  STUB_SCENARIO="bad_json" \
    bash "$DAILY_DIGEST_SRC" 2>&1
)"
RC_JSON=$?
set -e

if [[ "$RC_API" -ne 3 ]] || ! grep -Fq "HTTP 503: Service Unavailable from GitHub GraphQL API" <<<"$ERR_API"; then
  echo "[FAIL] Case 4a expected exit 3 with stderr diagnostic on API failure, got rc=${RC_API} out=${ERR_API}" >&2
  exit 1
fi
if [[ "$RC_JSON" -ne 3 ]]; then
  echo "[FAIL] Case 4b expected exit 3 on malformed JSON, got rc=${RC_JSON} out=${ERR_JSON}" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 5: CLI argument validation & --help
# ---------------------------------------------------------------------------
bash "$DAILY_DIGEST_SRC" --help >/dev/null

set +e
bash "$DAILY_DIGEST_SRC" --since-hours 0 >/dev/null 2>&1
RC_ZERO=$?
bash "$DAILY_DIGEST_SRC" --since-hours abc >/dev/null 2>&1
RC_ALPHA=$?
bash "$DAILY_DIGEST_SRC" --unknown-flag >/dev/null 2>&1
RC_UNK=$?
set -e

if [[ "$RC_ZERO" -ne 2 || "$RC_ALPHA" -ne 2 || "$RC_UNK" -ne 2 ]]; then
  echo "[FAIL] Case 5 expected exit 2 on invalid CLI arguments (got zero=${RC_ZERO}, alpha=${RC_ALPHA}, unk=${RC_UNK})" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# Case 6: Verify .github/workflows/nightly-sanitizers.yml YAML & matrix contract
# ---------------------------------------------------------------------------
python3 - "$NIGHTLY_YML" <<'PY'
from pathlib import Path
import sys

yml_path = Path(sys.argv[1])
if not yml_path.is_file():
    raise AssertionError(f"Missing workflow file: {yml_path}")
raw = yml_path.read_text(encoding="utf-8")

# Always verify required triggers, matrix OSes, sanitizer flags, CTest floor, and smoke_playground
for needle in (
    "schedule:",
    "cron:",
    "workflow_dispatch:",
    "ubuntu-latest",
    "macos-latest",
    "LEXWEIR_ENABLE_ASAN_UBSAN=ON",
    "LEXWEIR_ENABLE_CONTROL_PLANE=ON",
    "LEXWEIR_ENABLE_TSAN=ON",
    "smoke_playground.sh",
    "--headless-check",
    "-lt 14",
    "halt_on_error=1",
):
    if needle not in raw:
        raise AssertionError(f"nightly-sanitizers.yml missing required contract token: {needle!r}")

try:
    import yaml  # type: ignore
except ImportError:
    yaml = None

if yaml is not None:
    doc = yaml.safe_load(raw)
    if not isinstance(doc, dict):
        raise AssertionError("nightly-sanitizers.yml did not parse to a YAML mapping")
    # PyYAML 1.1 parses bare `on:` as boolean True
    triggers = doc.get("on") if "on" in doc else doc.get(True)
    if not isinstance(triggers, dict) or "schedule" not in triggers or "workflow_dispatch" not in triggers:
        raise AssertionError(f"nightly-sanitizers.yml triggers invalid: {triggers!r}")
    jobs = doc.get("jobs") or {}
    if "asan-ubsan" not in jobs or "tsan" not in jobs:
        raise AssertionError(f"nightly-sanitizers.yml missing expected jobs: {list(jobs.keys())}")
    asan_os = jobs["asan-ubsan"]["strategy"]["matrix"]["os"]
    if set(asan_os) != {"ubuntu-latest", "macos-latest"}:
        raise AssertionError(f"asan-ubsan matrix OS mismatch: {asan_os!r}")
    if jobs["tsan"]["runs-on"] != "ubuntu-latest":
        raise AssertionError(f"tsan job must run on ubuntu-latest, got: {jobs['tsan']['runs-on']!r}")
PY

echo "[PASS] daily_digest_test.sh verified 4-section digest aggregation, stderr-isolated gh JSON parsing, SMOKE_SURFACE headless-only folding & interactive/legacy UI fallback extraction, P0/Stop-Line inbox filtering, deterministic complexity-weighted 10% spot-check with Top-3 non-test source files, empty/fallback states, fail-closed API/CLI handling, and nightly-sanitizers.yml contract."
