#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/create_issue.sh and
# .github/workflows/issue-language-guard.yml:
# 1. Pure English title + Chinese body -> exit 3, zero gh calls.
# 2. Chinese title + pure English body (including Chinese hidden inside HTML comments,
#    fenced code blocks, and inline backticks) -> exit 3, zero gh calls.
# 3. Valid Chinese title ('[L3 net] 修复 Linux TLS SIGPIPE 崩溃') + valid Chinese body ->
#    --validate-only, --dry-run, and live stubbed `gh issue create --label ready` all succeed (exit 0),
#    isolating exit-0 stderr `hint:` noise from stdout URL while surfacing non-zero stderr diagnostics.
# 4. When `node` is installed, executes `.github/workflows/issue-language-guard.yml`'s JS workflow
#    script in `vm` against English vs Chinese issue fixtures to verify cloud-guard parity & zero-noise behavior.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CREATE_ISSUE_SRC="${SCRIPT_DIR}/create_issue.sh"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
WORKFLOW_YML="${REPO_ROOT}/.github/workflows/issue-language-guard.yml"
TEMPLATE_DIR="${REPO_ROOT}/.github/ISSUE_TEMPLATE"

TMP_ROOT="$(mktemp -d /tmp/lexweir-create-issue-test.XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
VALID_BODY_FILE="${TMP_ROOT}/valid-body.md"
TRICK_ENGLISH_BODY_FILE="${TMP_ROOT}/trick-english-body.md"
mkdir -p "$STUB_BIN"

cat >"$VALID_BODY_FILE" <<'EOF'
## 1. 目标与背景
- **要解决什么问题**：在 Linux `ubuntu-latest` 下 OpenSSL `SSL_write` 遇到对端提前关闭连接时触发 `SIGPIPE` 导致进程崩溃。
- **期望的可观测行为（Before → After）**：通过自定义无锁 Socket BIO 注入 `MSG_NOSIGNAL`，确保连接断开时返回 `kPeerClosedOrError` 且不触发信号崩溃。
EOF

cat >"$TRICK_ENGLISH_BODY_FILE" <<'EOF'
<!-- 隐藏在 HTML 注释中的中文字符绝不能绕过正文语言门禁检查 -->
## 1. Goal & Background
- **Problem**: Fix `行内反引号里的中文字符也不能绕过检查` in TLS socket teardown.
```cpp
// 围栏代码块里的中文注释同样不能计入正文汉字数量
int fd = -1;
```
~~~text
波浪线围栏代码块里的中文输出同样不能计入正文汉字数量
~~~
EOF

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="${STUB_GH_LOG:?}"
echo "$*" >>"$LOG_FILE"

if [[ "${1:-}" == "issue" && "${2:-}" == "create" ]]; then
  if [[ "${STUB_GH_FAIL:-0}" == "1" ]]; then
    echo "HTTP 422: Validation Failed (label not found)" >&2
    exit 1
  fi
  cat >&2 <<'HINT'
hint: creating issue in daivelvy/LexWeir using cached credentials
hint: run `gh issue view --web` to open in browser
HINT
  echo "https://github.com/daivelvy/LexWeir/issues/999"
  exit 0
fi

echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# Case 1: Pure English title (and bracket-only Chinese tag + English title) + Chinese body -> exit 3, zero gh calls
for bad_title in \
  "[L3 net] Fix Linux TLS SIGPIPE crash on peer close" \
  "[网络层] Fix Linux TLS SIGPIPE crash on peer close" \
  "[L3 net] \`修复崩溃但仅在反引号内\` Fix crash"
do
  for extra_flag in "" "--validate-only" "--dry-run"; do
    : >"$LOG_FILE"
    set +e
    if [[ -n "$extra_flag" ]]; then
      ERR_OUT="$(
        PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
          bash "$CREATE_ISSUE_SRC" --title "$bad_title" --body-file "$VALID_BODY_FILE" --label ready "$extra_flag" 2>&1
      )"
    else
      ERR_OUT="$(
        PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
          bash "$CREATE_ISSUE_SRC" --title "$bad_title" --body-file "$VALID_BODY_FILE" --label ready 2>&1
      )"
    fi
    RC=$?
    set -e
    if [[ "$RC" -ne 3 ]]; then
      echo "[FAIL] Case 1 ('${bad_title}' ${extra_flag}) expected exit 3, got rc=${RC} out=${ERR_OUT}" >&2
      exit 1
    fi
    if ! grep -Fq "ERROR:" <<<"$ERR_OUT" || ! grep -Fq -- "--title" <<<"$ERR_OUT"; then
      echo "[FAIL] Case 1 ('${bad_title}' ${extra_flag}) expected ERROR: --title diagnostic, got: ${ERR_OUT}" >&2
      exit 1
    fi
    if [[ -s "$LOG_FILE" ]]; then
      echo "[FAIL] Case 1 ('${bad_title}' ${extra_flag}) invoked gh despite English title! Calls:" >&2
      cat "$LOG_FILE" >&2
      exit 1
    fi
  done
done

# Case 2: Valid Chinese title + pure English body (even with Chinese inside HTML comments / fenced code / inline backticks) -> exit 3, zero gh calls
for extra_flag in "" "--validate-only" "--dry-run"; do
  : >"$LOG_FILE"
  set +e
  if [[ -n "$extra_flag" ]]; then
    ERR_BODY="$(
      PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
        bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$TRICK_ENGLISH_BODY_FILE" --label ready "$extra_flag" 2>&1
    )"
  else
    ERR_BODY="$(
      PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
        bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$TRICK_ENGLISH_BODY_FILE" --label ready 2>&1
    )"
  fi
  RC_BODY=$?
  set -e
  if [[ "$RC_BODY" -ne 3 ]]; then
    echo "[FAIL] Case 2 (${extra_flag:-live}) expected exit 3 on English prose body, got rc=${RC_BODY} out=${ERR_BODY}" >&2
    exit 1
  fi
  if ! grep -Fq "ERROR:" <<<"$ERR_BODY" || ! grep -Fq "issue body" <<<"$ERR_BODY"; then
    echo "[FAIL] Case 2 (${extra_flag:-live}) expected ERROR: issue body diagnostic, got: ${ERR_BODY}" >&2
    exit 1
  fi
  if [[ -s "$LOG_FILE" ]]; then
    echo "[FAIL] Case 2 (${extra_flag:-live}) invoked gh despite English body! Calls:" >&2
    cat "$LOG_FILE" >&2
    exit 1
  fi
done

# Also verify inline --body with pure English fails closed (exit 3, zero gh calls)
: >"$LOG_FILE"
set +e
ERR_INLINE="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body "Pure English inline body without Chinese explanation." 2>&1
)"
RC_INLINE=$?
set -e
if [[ "$RC_INLINE" -ne 3 ]] || [[ -s "$LOG_FILE" ]]; then
  echo "[FAIL] Case 2b expected exit 3 & zero gh calls on English --body, got rc=${RC_INLINE} out=${ERR_INLINE}" >&2
  exit 1
fi

# Case 3: Valid Chinese title + valid Chinese body -> --validate-only, --dry-run, and live stubbed gh issue create succeed
: >"$LOG_FILE"
VAL_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$VALID_BODY_FILE" --validate-only
)"
if [[ "$VAL_OUT" != "VALID_CHINESE_ISSUE=1" ]] || [[ -s "$LOG_FILE" ]]; then
  echo "[FAIL] Case 3a (--validate-only) unexpected output='${VAL_OUT}' or non-empty gh log" >&2
  exit 1
fi

: >"$LOG_FILE"
DRY_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$VALID_BODY_FILE" --label ready --dry-run
)"
if ! grep -Fq "DRY_RUN=1 gh issue create" <<<"$DRY_OUT" || [[ -s "$LOG_FILE" ]]; then
  echo "[FAIL] Case 3b (--dry-run) unexpected output='${DRY_OUT}' or non-empty gh log" >&2
  exit 1
fi

: >"$LOG_FILE"
LIVE_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$VALID_BODY_FILE" --label ready
)"
if [[ "$LIVE_OUT" != "https://github.com/daivelvy/LexWeir/issues/999" ]]; then
  echo "[FAIL] Case 3c (live create) stdout corrupted by stderr hints or wrong URL: '${LIVE_OUT}'" >&2
  exit 1
fi
if ! grep -Fq -- "--label ready" "$LOG_FILE"; then
  echo "[FAIL] Case 3c (live create) missing --label ready in gh invocation: $(cat "$LOG_FILE")" >&2
  exit 1
fi

# Verify non-zero gh exit surfaces captured stderr diagnostic
: >"$LOG_FILE"
set +e
FAIL_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_GH_FAIL=1 \
    bash "$CREATE_ISSUE_SRC" --title "[L3 net] 修复 Linux TLS SIGPIPE 崩溃" --body-file "$VALID_BODY_FILE" --label ready 2>&1
)"
RC_FAIL=$?
set -e
if [[ "$RC_FAIL" -eq 0 ]] || ! grep -Fq "HTTP 422: Validation Failed" <<<"$FAIL_OUT"; then
  echo "[FAIL] Case 3d expected non-zero exit with captured stderr diagnostic, got rc=${RC_FAIL} out=${FAIL_OUT}" >&2
  exit 1
fi

# Case 3e: Verify dual-track .github/ISSUE_TEMPLATE/*.md security & prototype contract
# and .github/workflows/issue-language-guard.yml `labeled` event coverage.
python3 - "$TEMPLATE_DIR" "$WORKFLOW_YML" <<'PY'
import json, pathlib, re, sys

template_dir = pathlib.Path(sys.argv[1])
workflow_yml = pathlib.Path(sys.argv[2])

expected_templates = {"agent-task.md", "bug-report.md", "feature-request.md"}
found_templates = {p.name for p in template_dir.glob("*.md")}
missing = expected_templates - found_templates
if missing:
    raise SystemExit(f"[FAIL] Missing required Issue templates in {template_dir}: {sorted(missing)}")

def parse_frontmatter_labels(md_path: pathlib.Path) -> list[str]:
    text = md_path.read_text(encoding="utf-8")
    m = re.match(r"^---\r?\n([\s\S]*?)\r?\n---\r?\n", text)
    if not m:
        raise SystemExit(f"[FAIL] {md_path.name} missing YAML frontmatter block")
    fm = m.group(1)
    lbl_m = re.search(r"^labels:\s*(\[[^\r\n]*\])\s*$", fm, flags=re.MULTILINE)
    if not lbl_m:
        raise SystemExit(f"[FAIL] {md_path.name} frontmatter missing inline `labels: [...]` list")
    labels = json.loads(lbl_m.group(1))
    if not isinstance(labels, list) or not labels:
        raise SystemExit(f"[FAIL] {md_path.name} frontmatter `labels` must be a non-empty list")
    return [str(x).strip().lower() for x in labels]

for tmpl_path in sorted(template_dir.glob("*.md")):
    labels = parse_frontmatter_labels(tmpl_path)
    if "ready" in labels:
        raise SystemExit(
            f"[FAIL] Security breach in {tmpl_path.name}: public Issue template must NEVER auto-attach 'ready' (got labels={labels})"
        )

agent_labels = parse_frontmatter_labels(template_dir / "agent-task.md")
if "agent-task" not in agent_labels:
    raise SystemExit(f"[FAIL] agent-task.md must carry 'agent-task' label (got {agent_labels})")
for triage_tmpl, req_lbl in [("bug-report.md", "bug"), ("feature-request.md", "proposal")]:
    t_labels = parse_frontmatter_labels(template_dir / triage_tmpl)
    if "triage" not in t_labels or req_lbl not in t_labels:
        raise SystemExit(f"[FAIL] {triage_tmpl} must carry '{req_lbl}' and 'triage' labels (got {t_labels})")

agent_text = (template_dir / "agent-task.md").read_text(encoding="utf-8")
required_snippets = [
    "lexweir-prototypes",
    "raw.githubusercontent.com",
    "/tmp",
    "核心数据与状态不变量",
    "前置依赖（硬阻塞",
    "并行接口契约与 Mock 边界",
    "Maintainer Stop-Line 施工预授权",
]
for snippet in required_snippets:
    if snippet not in agent_text:
        raise SystemExit(f"[FAIL] agent-task.md missing required contract clause: {snippet!r}")

for line in agent_text.splitlines():
    if "并行接口契约与 Mock 边界" in line:
        if re.search(r"(?:depends\s+on|blocked\s+by|前置依赖)", line, flags=re.IGNORECASE):
            raise SystemExit(
                f"[FAIL] Parallel contract line in agent-task.md contains claim_issue.sh blocker keyword: {line!r}"
            )

wf_text = workflow_yml.read_text(encoding="utf-8")
types_m = re.search(r"types:\s*\[([^\]]+)\]", wf_text)
if not types_m or "labeled" not in {t.strip() for t in types_m.group(1).split(",")}:
    raise SystemExit("[FAIL] issue-language-guard.yml must listen to `labeled` in on.issues.types")
PY

# Case 4: Execute `.github/workflows/issue-language-guard.yml`'s actual JS script in Node `vm` for workflow parity
WORKFLOW_PARITY_VERIFIED=0
if command -v node >/dev/null 2>&1; then
  WORKFLOW_JS="${TMP_ROOT}/workflow-script.js"
  python3 - "$WORKFLOW_YML" "$WORKFLOW_JS" <<'PY'
import sys, textwrap

yml_path, js_out = sys.argv[1], sys.argv[2]
with open(yml_path, "r", encoding="utf-8") as fh:
    lines = fh.readlines()

script_lines = []
in_script = False
script_indent = None
for line in lines:
    if not in_script:
        if line.lstrip().startswith("script: |"):
            in_script = True
        continue
    if line.strip() == "":
        script_lines.append("\n")
        continue
    indent = len(line) - len(line.lstrip(" "))
    if script_indent is None:
        script_indent = indent
    if indent < script_indent:
        break
    script_lines.append(line[script_indent:])

if not script_lines:
    raise SystemExit("ERROR: Failed to extract script block from issue-language-guard.yml")

with open(js_out, "w", encoding="utf-8") as out_fh:
    out_fh.write("".join(script_lines))
PY

  node - "$WORKFLOW_JS" "$VALID_BODY_FILE" "$TRICK_ENGLISH_BODY_FILE" <<'NODE'
const fs = require('fs');
const vm = require('vm');
const assert = require('assert');

const [scriptPath, validBodyPath, trickBodyPath] = process.argv.slice(2);
const scriptSource = fs.readFileSync(scriptPath, 'utf8');
const validBody = fs.readFileSync(validBodyPath, 'utf8');
const trickEnglishBody = fs.readFileSync(trickBodyPath, 'utf8');

async function runGuard(issue, existingComments = []) {
  const calls = {
    removedLabels: [],
    addedLabels: [],
    createdComments: [],
    updatedComments: [],
  };
  const commentsStore = existingComments.map((body, idx) => ({ id: 100 + idx, body }));

  const github = {
    paginate: async (fn, params) => fn(params),
    rest: {
      issues: {
        listComments: async () => commentsStore,
        removeLabel: async ({ name }) => {
          calls.removedLabels.push(name);
        },
        addLabels: async ({ labels }) => {
          calls.addedLabels.push(...labels);
        },
        createComment: async ({ body }) => {
          calls.createdComments.push(body);
        },
        updateComment: async ({ comment_id, body }) => {
          calls.updatedComments.push({ comment_id, body });
        },
      },
    },
  };

  const context = {
    repo: { owner: 'daivelvy', repo: 'LexWeir' },
    payload: { issue },
  };

  const wrapped = `(async ({ github, context }) => {\n${scriptSource}\n})`;
  const fn = vm.runInNewContext(wrapped, { console, Buffer });
  await fn({ github, context });
  return calls;
}

(async () => {
  // 4a. Clean Chinese issue -> zero comments, zero label mutations (zero noise!)
  const cleanRes = await runGuard({
    number: 10,
    title: '[L3 net] 修复 Linux TLS SIGPIPE 崩溃',
    body: validBody,
    labels: [{ name: 'ready' }],
  });
  assert.strictEqual(cleanRes.removedLabels.length, 0, 'clean Chinese issue must keep ready');
  assert.strictEqual(cleanRes.addedLabels.length, 0, 'clean Chinese issue must not add labels');
  assert.strictEqual(cleanRes.createdComments.length, 0, 'clean Chinese issue must post zero comments');
  assert.strictEqual(cleanRes.updatedComments.length, 0, 'clean Chinese issue must not update comments');

  // 4b. English title + valid Chinese body -> removes ready, adds needs-human-review, flags 标题
  const badTitleRes = await runGuard({
    number: 11,
    title: '[L3 net] Fix Linux TLS SIGPIPE crash',
    body: validBody,
    labels: [{ name: 'ready' }],
  });
  assert.deepStrictEqual(badTitleRes.removedLabels, ['ready']);
  assert.deepStrictEqual(badTitleRes.addedLabels, ['needs-human-review']);
  assert.strictEqual(badTitleRes.createdComments.length, 1);
  assert(badTitleRes.createdComments[0].includes('<!-- lexweir-issue-language-guard -->'));
  assert(badTitleRes.createdComments[0].includes('标题'));

  // 4c. Valid Chinese title + trick English body (Chinese only inside HTML comment / fenced code / backticks) -> flags 正文
  const badBodyRes = await runGuard({
    number: 12,
    title: '[L3 net] 修复 Linux TLS SIGPIPE 崩溃',
    body: trickEnglishBody,
    labels: [{ name: 'ready' }],
  });
  assert.deepStrictEqual(badBodyRes.removedLabels, ['ready']);
  assert.deepStrictEqual(badBodyRes.addedLabels, ['needs-human-review']);
  assert.strictEqual(badBodyRes.createdComments.length, 1);
  assert(badBodyRes.createdComments[0].includes('正文'));

  // 4d. Subsequent edit fixing the issue into Chinese -> updates existing guard comment to passed
  const fixedRes = await runGuard(
    {
      number: 12,
      title: '[L3 net] 修复 Linux TLS SIGPIPE 崩溃',
      body: validBody,
      labels: [{ name: 'needs-human-review' }],
    },
    [badBodyRes.createdComments[0]]
  );
  assert.strictEqual(fixedRes.createdComments.length, 0);
  assert.strictEqual(fixedRes.updatedComments.length, 1);
  assert(fixedRes.updatedComments[0].body.includes('<!-- lexweir-issue-language-guard -->'));
  assert(fixedRes.updatedComments[0].body.includes('✅ Issue 中文语言检查已通过'));

  // 4e. Re-editing an already-passed Chinese issue with unchanged passed comment -> idempotent (zero updateComment calls)
  const reeditedPassedRes = await runGuard(
    {
      number: 12,
      title: '[L3 net] 修复 Linux TLS SIGPIPE 崩溃（补充验收细节）',
      body: validBody,
      labels: [{ name: 'ready' }],
    },
    [fixedRes.updatedComments[0].body]
  );
  assert.strictEqual(reeditedPassedRes.removedLabels.length, 0);
  assert.strictEqual(reeditedPassedRes.addedLabels.length, 0);
  assert.strictEqual(reeditedPassedRes.createdComments.length, 0);
  assert.strictEqual(
    reeditedPassedRes.updatedComments.length,
    0,
    're-editing an already-passed Chinese issue must skip redundant updateComment when body is unchanged'
  );

  // 4f. Untriaged external English bug report (`bug` + `triage`, no `ready` or `agent-task`, no prior guard comment) -> zero noise!
  const untriagedEnglishRes = await runGuard({
    number: 13,
    title: '[Bug] Crash on Ubuntu 24.04 when peer closes TLS socket',
    body: 'Steps to reproduce:\n1. Start lexweir serve\n2. Disconnect client mid-stream',
    labels: [{ name: 'bug' }, { name: 'triage' }],
  });
  assert.strictEqual(untriagedEnglishRes.removedLabels.length, 0, 'untriaged bug report must not have labels removed');
  assert.strictEqual(untriagedEnglishRes.addedLabels.length, 0, 'untriaged bug report must not get needs-human-review');
  assert.strictEqual(untriagedEnglishRes.createdComments.length, 0, 'untriaged bug report must not get scolded');
  assert.strictEqual(untriagedEnglishRes.updatedComments.length, 0);

  // 4g. Arming that non-Chinese issue with `ready` (or `agent-task`) -> immediately blocks, strips `ready`, adds `needs-human-review` idempotently
  const armedEnglishRes = await runGuard({
    number: 13,
    title: '[Bug] Crash on Ubuntu 24.04 when peer closes TLS socket',
    body: 'Steps to reproduce:\n1. Start lexweir serve\n2. Disconnect client mid-stream',
    labels: [{ name: 'bug' }, { name: 'ready' }],
  });
  assert.deepStrictEqual(armedEnglishRes.removedLabels, ['ready']);
  assert.deepStrictEqual(armedEnglishRes.addedLabels, ['needs-human-review']);
  assert.strictEqual(armedEnglishRes.createdComments.length, 1);
  assert(armedEnglishRes.createdComments[0].includes('标题与正文'));

  const rerunAlreadyFlaggedRes = await runGuard(
    {
      number: 13,
      title: '[Bug] Crash on Ubuntu 24.04 when peer closes TLS socket',
      body: 'Steps to reproduce:\n1. Start lexweir serve\n2. Disconnect client mid-stream',
      labels: [{ name: 'agent-task' }, { name: 'needs-human-review' }],
    },
    [armedEnglishRes.createdComments[0]]
  );
  assert.strictEqual(rerunAlreadyFlaggedRes.removedLabels.length, 0);
  assert.strictEqual(rerunAlreadyFlaggedRes.addedLabels.length, 0, 'must skip redundant addLabels when needs-human-review already present');
  assert.strictEqual(rerunAlreadyFlaggedRes.createdComments.length, 0);
  assert.strictEqual(rerunAlreadyFlaggedRes.updatedComments.length, 0);
})().catch(err => {
  console.error('[FAIL] Workflow vm parity check failed:', err);
  process.exit(1);
});
NODE
  WORKFLOW_PARITY_VERIFIED=1
else
  echo "[SKIP] Case 4: node not found in PATH; skipped issue-language-guard.yml Node vm workflow parity check."
fi

if [[ "$WORKFLOW_PARITY_VERIFIED" -eq 1 ]]; then
  echo "[PASS] create_issue_test.sh verified mandatory Chinese title/body gates (--validate-only, --dry-run, live gh stderr isolation) and issue-language-guard.yml workflow parity (including idempotent comment updates)."
else
  echo "[PASS] create_issue_test.sh verified mandatory Chinese title/body gates (--validate-only, --dry-run, live gh stderr isolation) (issue-language-guard.yml Node vm workflow parity check skipped: node unavailable)."
fi
