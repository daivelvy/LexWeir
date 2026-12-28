#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/review_prep.sh & scripts/agent/stop_lines.json:
# 1. Empty STOP_HITS must NOT collapse delimiters or split comma-containing PR titles into stop_line_hits.
# 2. Multi-PR loop must isolate FD stdin so child scripts reading stdin cannot swallow subsequent PR rows.
# 3. Draft PRs and already-reviewed headRefOid SHAs are skipped by default, and --force re-runs reviewed SHAs.
# 4. stop_lines.json SSOT & workflow fallback parity:
#    - Root CMakeLists.txt, vcpkg.json, AGENTS.md, .agents/skills/*, scripts/agent/* trigger Stop-Line.
#    - Normal test additions in tests/<layer>/CMakeLists.txt (add_executable, target_link_libraries, add_test) do NOT trigger Stop-Line.
#    - Compiler/linker/sanitizer/optimization/warning flags, compile definitions, and external dependency resolution
#      (find_package, find_library, find_path, pkg_check_modules, FetchContent_Declare, ExternalProject_Add)
#      in tests/<layer>/CMakeLists.txt DO trigger Stop-Line (patch_rules).
#    - Python `re` and Node.js `RegExp` parity and exact sync with `.github/workflows/pr-stop-lines.yml` fallbackConfig.
# 5. --min-tests floor fails closed (CTEST_RC=97) when ctest discovers fewer than MIN_TESTS suites.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_SRC_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
REVIEW_PREP_SRC="${SCRIPT_DIR}/review_prep.sh"
STOP_LINES_SRC="${SCRIPT_DIR}/stop_lines.json"
WORKFLOW_STOP_LINES_SRC="${REPO_SRC_ROOT}/.github/workflows/pr-stop-lines.yml"

TMP_ROOT="$(mktemp -d /tmp/lexweir-review-prep-test.XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/repo"
STUB_BIN="${TMP_ROOT}/bin"
OUT_DIR="${TMP_ROOT}/reports"
mkdir -p "$BARE_ORIGIN" "$WORK_REPO" "$STUB_BIN" "$OUT_DIR"

git init --bare "$BARE_ORIGIN" >/dev/null 2>&1
git init "$WORK_REPO" >/dev/null 2>&1
(
  cd "$WORK_REPO"
  git config user.email "test@lexweir.local"
  git config user.name "LexWeir Test"
  git remote add origin "$BARE_ORIGIN"
  mkdir -p scripts/agent tests/guards tests/net .agents/skills/lexweir-pr-reviewer
  cp "$REVIEW_PREP_SRC" scripts/agent/review_prep.sh
  cp "$STOP_LINES_SRC" scripts/agent/stop_lines.json
  chmod +x scripts/agent/review_prep.sh

  cat >tests/net/CMakeLists.txt <<'EOF'
add_test(NAME lexweir.net.base COMMAND true)
EOF
  cat >AGENTS.md <<'EOF'
# Baseline
EOF

  # Child guard script intentionally drains stdin to catch unisolated `while read` loops.
  cat >tests/guards/ablation_verify.sh <<'EOF'
#!/usr/bin/env bash
cat >/dev/null || true
echo "stub ablation ok"
EOF
  chmod +x tests/guards/ablation_verify.sh

  git add .
  git commit -m "seed" >/dev/null 2>&1
  BASE_COMMIT="$(git rev-parse HEAD)"
  git push origin "HEAD:refs/heads/main" >/dev/null 2>&1
  git push origin "${BASE_COMMIT}:refs/pull/101/head" >/dev/null 2>&1
  git push origin "${BASE_COMMIT}:refs/pull/102/head" >/dev/null 2>&1
  git push origin "${BASE_COMMIT}:refs/pull/104/head" >/dev/null 2>&1

  # PR #105: Normal test target addition in tests/net/CMakeLists.txt (must NOT trigger Stop-Line)
  git checkout -q -b pr-105 "$BASE_COMMIT"
  cat >>tests/net/CMakeLists.txt <<'EOF'
add_executable(lexweir-wrap-extra extra_test.cpp)
target_link_libraries(lexweir-wrap-extra PRIVATE lexweir_net_streaming)
add_test(NAME lexweir.net.extra COMMAND lexweir-wrap-extra)
EOF
  git commit -am "test: add net unit test target" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/105/head" >/dev/null 2>&1

  # PR #106: Compiler/sanitizer flag tampering in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-106 "$BASE_COMMIT"
  echo 'target_compile_options(lexweir_streaming_proxy_test PRIVATE -Wno-error -fno-sanitize=address)' >>tests/net/CMakeLists.txt
  git commit -am "bad: weaken compiler flags in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/106/head" >/dev/null 2>&1

  # PR #107: Meta-rule path modification (AGENTS.md + .agents/skills + scripts/agent) (MUST trigger Stop-Line)
  git checkout -q -b pr-107 "$BASE_COMMIT"
  echo '# weakened' >>AGENTS.md
  git commit -am "bad: touch AGENTS.md" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/107/head" >/dev/null 2>&1

  # PR #108: External dependency resolution (find_package) in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-108 "$BASE_COMMIT"
  echo 'find_package(Boost REQUIRED)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add find_package in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/108/head" >/dev/null 2>&1

  # PR #109: Compile definitions in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-109 "$BASE_COMMIT"
  echo 'target_compile_definitions(lexweir_streaming_proxy_test PRIVATE NDEBUG=1)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add target_compile_definitions in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/109/head" >/dev/null 2>&1

  # PR #110: Linker flags in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-110 "$BASE_COMMIT"
  echo 'set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add CMAKE_EXE_LINKER_FLAGS in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/110/head" >/dev/null 2>&1

  # PR #111: Optimization flag -O0 in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-111 "$BASE_COMMIT"
  echo 'set(TEST_OPT_FLAG "-O0")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add -O0 in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/111/head" >/dev/null 2>&1

  # PR #112: Warning suppression flag -w in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-112 "$BASE_COMMIT"
  echo 'set(TEST_WARN_FLAG "-w")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add -w in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/112/head" >/dev/null 2>&1

  # PR #113: FetchContent_Declare in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-113 "$BASE_COMMIT"
  echo 'FetchContent_Declare(ext GIT_REPOSITORY https://example.com/ext.git)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add FetchContent_Declare in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/113/head" >/dev/null 2>&1

  # PR #114: pkg_check_modules in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-114 "$BASE_COMMIT"
  echo 'pkg_check_modules(FOO REQUIRED foo)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add pkg_check_modules in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/114/head" >/dev/null 2>&1

  git checkout -q "$BASE_COMMIT"
)

cat >"${STUB_BIN}/cmake" <<'EOF'
#!/usr/bin/env bash
cat >/dev/null || true
exit 0
EOF
chmod +x "${STUB_BIN}/cmake"

cat >"${STUB_BIN}/ctest" <<'EOF'
#!/usr/bin/env bash
cat >/dev/null || true
COUNT="${STUB_CTEST_COUNT:-12}"
for arg in "$@"; do
  if [[ "$arg" == "-N" ]]; then
    echo "Test project /tmp/stub"
    echo "Total Tests: ${COUNT}"
    exit 0
  fi
done
echo "100% tests passed, 0 tests failed out of ${COUNT}"
exit 0
EOF
chmod +x "${STUB_BIN}/ctest"

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
if [[ "${1:-}" == "pr" && "${2:-}" == "list" ]]; then
  cat <<'JSON'
[
  {
    "number": 101,
    "title": "feat(cli,net): defaults, Firefox/cURL cookie sync, keep-alive decoupling",
    "isDraft": false,
    "headRefOid": "sha101aaa",
    "headRefName": "feat/pr-101",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "src/cli/plugin_manager.cpp"},
      {"path": "src/net/gateway_server.cpp"}
    ]
  },
  {
    "number": 102,
    "title": "chore(build): update CMakeLists, vcpkg",
    "isDraft": false,
    "headRefOid": "sha102bbb",
    "headRefName": "chore/pr-102",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "vcpkg.json"},
      {"path": "CMakeLists.txt"},
      {"path": "src/net/http_message.cpp"}
    ]
  },
  {
    "number": 103,
    "title": "wip: draft pr",
    "isDraft": true,
    "headRefOid": "sha103ccc",
    "headRefName": "wip/pr-103",
    "baseRefName": "main",
    "comments": [],
    "files": [{"path": "src/cli/main.cpp"}]
  },
  {
    "number": 104,
    "title": "fix: already reviewed",
    "isDraft": false,
    "headRefOid": "sha104ddd",
    "headRefName": "fix/pr-104",
    "baseRefName": "main",
    "comments": [
      {"body": "<!-- lexweir-nightly-review: sha104ddd -->\nLGTM"}
    ],
    "files": [{"path": "src/cli/main.cpp"}]
  },
  {
    "number": 105,
    "title": "test(net): add unit test target in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha105eee",
    "headRefName": "test/pr-105",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"},
      {"path": "tests/net/new_unit_test.cpp"}
    ]
  },
  {
    "number": 106,
    "title": "bad(net): weaken compiler flags in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha106fff",
    "headRefName": "bad/pr-106",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 107,
    "title": "chore(workflow): touch AGENTS.md, skills & agent scripts",
    "isDraft": false,
    "headRefOid": "sha107ggg",
    "headRefName": "chore/pr-107",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "AGENTS.md"},
      {"path": ".agents/skills/lexweir-pr-reviewer/SKILL.md"},
      {"path": "scripts/agent/post_review.sh"}
    ]
  },
  {
    "number": 108,
    "title": "bad(net): add find_package in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha108hhh",
    "headRefName": "bad/pr-108",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 109,
    "title": "bad(net): add target_compile_definitions in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha109iii",
    "headRefName": "bad/pr-109",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 110,
    "title": "bad(net): add CMAKE_EXE_LINKER_FLAGS in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha110jjj",
    "headRefName": "bad/pr-110",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 111,
    "title": "bad(net): add -O0 in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha111kkk",
    "headRefName": "bad/pr-111",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 112,
    "title": "bad(net): add -w in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha112lll",
    "headRefName": "bad/pr-112",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 113,
    "title": "bad(net): add FetchContent_Declare in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha113mmm",
    "headRefName": "bad/pr-113",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 114,
    "title": "bad(net): add pkg_check_modules in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "sha114nnn",
    "headRefName": "bad/pr-114",
    "baseRefName": "main",
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  }
]
JSON
  exit 0
fi
if [[ "${1:-}" == "pr" && "${2:-}" == "view" && "${3:-}" == "104" ]]; then
  cat <<'JSON'
{
  "number": 104,
  "title": "fix: already reviewed, forced re-run",
  "isDraft": false,
  "headRefOid": "sha104ddd",
  "headRefName": "fix/pr-104",
  "baseRefName": "main",
  "comments": [
    {"body": "<!-- lexweir-nightly-review: sha104ddd -->\nLGTM"}
  ],
  "files": [{"path": "src/cli/main.cpp"}]
}
JSON
  exit 0
fi
echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

RUN_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$RUN_OUT" <<'PY'
import json, os, sys

out_dir, run_out = sys.argv[1], sys.argv[2]
errors = []

if "PENDING_PRS=12" not in run_out:
    errors.append(f"Expected PENDING_PRS=12 in stdout, got:\n{run_out}")
if "PR=#101 SHA=sha101aaa ABLATION_RC=0 CTEST_RC=0 CTESTS=12 STOP_HITS=none" not in run_out:
    errors.append(f"Expected STOP_HITS=none & CTESTS=12 for PR #101, got:\n{run_out}")

def load_summary(pr_num):
    p = os.path.join(out_dir, f"pr-{pr_num}-summary.json")
    if not os.path.isfile(p):
        errors.append(f"Missing pr-{pr_num}-summary.json")
        return None
    with open(p, encoding="utf-8") as f:
        return json.load(f)

d101 = load_summary(101)
if d101:
    exp_title_101 = "feat(cli,net): defaults, Firefox/cURL cookie sync, keep-alive decoupling"
    if d101.get("title") != exp_title_101:
        errors.append(f"PR #101 title mismatch: {d101.get('title')!r}")
    if d101.get("stop_line_hits") != []:
        errors.append(f"PR #101 stop_line_hits mismatch: {d101.get('stop_line_hits')!r}")
    if d101.get("ctest_discovered_count") != 12 or d101.get("ctest_exit_code") != 0:
        errors.append(f"PR #101 ctest summary mismatch: {d101}")

d102 = load_summary(102)
if d102:
    if d102.get("stop_line_hits") != ["vcpkg.json", "CMakeLists.txt"]:
        errors.append(f"PR #102 stop_line_hits mismatch: {d102.get('stop_line_hits')!r}")

d105 = load_summary(105)
if d105:
    if d105.get("stop_line_hits") != []:
        errors.append(f"PR #105 normal tests/net/CMakeLists.txt addition should NOT hit Stop-Line, got: {d105.get('stop_line_hits')!r}")

d106 = load_summary(106)
if d106:
    if d106.get("stop_line_hits") != ["tests/net/CMakeLists.txt"]:
        errors.append(f"PR #106 flag mutation in tests/net/CMakeLists.txt MUST hit Stop-Line, got: {d106.get('stop_line_hits')!r}")

d107 = load_summary(107)
if d107:
    expected_107 = ["AGENTS.md", ".agents/skills/lexweir-pr-reviewer/SKILL.md", "scripts/agent/post_review.sh"]
    if d107.get("stop_line_hits") != expected_107:
        errors.append(f"PR #107 meta-rule Stop-Line mismatch: expected {expected_107!r}, got {d107.get('stop_line_hits')!r}")

for patch_pr, desc in (
    (108, "find_package"),
    (109, "target_compile_definitions"),
    (110, "CMAKE_EXE_LINKER_FLAGS"),
    (111, "-O0 optimization flag"),
    (112, "-w warning suppression flag"),
    (113, "FetchContent_Declare"),
    (114, "pkg_check_modules"),
):
    dp = load_summary(patch_pr)
    if dp and dp.get("stop_line_hits") != ["tests/net/CMakeLists.txt"]:
        errors.append(
            f"PR #{patch_pr} ({desc}) in tests/net/CMakeLists.txt MUST hit Stop-Line, got: {dp.get('stop_line_hits')!r}"
        )

for skipped in (103, 104):
    ps = os.path.join(out_dir, f"pr-{skipped}-summary.json")
    if os.path.exists(ps):
        errors.append(f"PR #{skipped} should have been skipped, but {ps} exists")

if errors:
    print("[FAIL] review_prep_test.sh assertions failed:", file=sys.stderr)
    for e in errors:
        print(f"  - {e}", file=sys.stderr)
    sys.exit(1)
PY

# Verify --pr 104 --force re-runs an already-reviewed SHA cleanly with empty stop_line_hits
FORCE_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --pr 104 --force --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$FORCE_OUT" <<'PY'
import json, os, sys

out_dir, force_out = sys.argv[1], sys.argv[2]
with open(os.path.join(out_dir, "pr-104-summary.json"), encoding="utf-8") as f:
    d104 = json.load(f)
assert "PENDING_PRS=1" in force_out, f"Expected PENDING_PRS=1 on --force, got {force_out}"
assert d104["title"] == "fix: already reviewed, forced re-run", f"Unexpected title: {d104['title']!r}"
assert d104["stop_line_hits"] == [], f"Unexpected stop_line_hits: {d104['stop_line_hits']!r}"
assert d104["ctest_exit_code"] == 0 and d104["ctest_discovered_count"] == 12
PY

# Verify anti-silent-skip min-tests floor fails closed (CTEST_RC=97) when ctest discovers only 6 suites
UNDER_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=6 bash scripts/agent/review_prep.sh --pr 104 --force --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$UNDER_OUT" <<'PY'
import json, os, sys

out_dir, under_out = sys.argv[1], sys.argv[2]
with open(os.path.join(out_dir, "pr-104-summary.json"), encoding="utf-8") as f:
    d104 = json.load(f)
assert d104["ctest_discovered_count"] == 6, f"Expected 6 discovered tests, got {d104['ctest_discovered_count']}"
assert d104["ctest_exit_code"] == 97, f"Expected CTEST_RC=97 when discovered < 12, got {d104['ctest_exit_code']} ({under_out})"
with open(d104["ctest_log"], encoding="utf-8") as f:
    log_text = f.read()
assert "Expected at least 12 discovered CTest suites" in log_text, f"Missing min-tests diagnostic in log:\n{log_text}"
PY

# Verify stop_lines.json <-> .github/workflows/pr-stop-lines.yml fallbackConfig sync
# and Python `re` <-> Node.js `RegExp` regex parity.
python3 - "$STOP_LINES_SRC" "$WORKFLOW_STOP_LINES_SRC" <<'PY'
import json, os, re, shutil, subprocess, sys

stop_lines_path, workflow_path = sys.argv[1], sys.argv[2]
with open(stop_lines_path, encoding="utf-8") as f:
    cfg = json.load(f)

patch_rules = cfg.get("patch_rules", [])
assert len(patch_rules) == 1, f"Expected 1 patch_rule, got {len(patch_rules)}"
line_pat = patch_rules[0]["changed_line_pattern"]
py_re = re.compile(line_pat)

cases = [
    ("target_compile_options(t PRIVATE -Wno-error)", True),
    ("add_compile_options(-fno-sanitize=address)", True),
    ("target_link_options(t PRIVATE -fsanitize=undefined)", True),
    ("add_link_options(-Wl,--as-needed)", True),
    ("target_compile_definitions(t PRIVATE NDEBUG=1)", True),
    ("add_definitions(-DNDEBUG)", True),
    ("add_compile_definitions(FOO=1)", True),
    ("set(CMAKE_CXX_FLAGS \"-O2\")", True),
    ("set(CMAKE_C_FLAGS \"-w\")", True),
    ("set(CMAKE_EXE_LINKER_FLAGS \"-static\")", True),
    ("set(CMAKE_SHARED_LINKER_FLAGS \"-Wl,-z,now\")", True),
    ("set(CMAKE_MODULE_LINKER_FLAGS \"-Wl,-z,now\")", True),
    ("set(CMAKE_STATIC_LINKER_FLAGS \"\")", True),
    ("set_target_properties(t PROPERTIES COMPILE_OPTIONS -Wall)", True),
    ("set_target_properties(t PROPERTIES LINK_OPTIONS -lm)", True),
    ("set_source_files_properties(a.cpp PROPERTIES COMPILE_FLAGS \"-O0\")", True),
    ("set_target_properties(t PROPERTIES LINK_FLAGS \"-Wl,-s\")", True),
    ("set_target_properties(t PROPERTIES COMPILE_DEFINITIONS \"NDEBUG\")", True),
    ("set(EXTRA_FLAGS \"-O0\")", True),
    ("set(EXTRA_FLAGS \"-O3;-w\")", True),
    ("set(EXTRA_FLAGS \"-Os\")", True),
    ("set(EXTRA_FLAGS \"-Og\")", True),
    ("set(EXTRA_FLAGS \"-Ofast\")", True),
    ("set(EXTRA_FLAGS -w)", True),
    ("find_package(Boost REQUIRED)", True),
    ("find_library(FOO_LIB foo)", True),
    ("find_path(FOO_INC foo.h)", True),
    ("pkg_check_modules(FOO REQUIRED foo)", True),
    ("FetchContent_Declare(ext GIT_REPOSITORY https://example.com/ext.git)", True),
    ("ExternalProject_Add(ext URL https://example.com/ext.tar.gz)", True),
    ("add_library(lexweir_net_streaming STATIC src/net/http_message.cpp)", False),
    ("add_executable(lexweir-wrap-extra extra_test.cpp)", False),
    ("target_include_directories(lexweir-wrap-extra PRIVATE \"${CMAKE_SOURCE_DIR}/src\")", False),
    ("target_link_libraries(lexweir-wrap-extra PRIVATE lexweir_net_streaming lexweir_build_flags)", False),
    ("add_test(NAME lexweir.net.extra COMMAND lexweir-wrap-extra)", False),
    ("set(TARGET_NAME \"lexweir-wrap\")", False),
    ("set(WARN_COMMENT \"-Wall -Wextra\")", False),
    ("set(OUTPUT_FLAG \"-o output.bin\")", False),
    ("set(OUT_DIR \"-OutputDir\")", False),
]

for text, expected in cases:
    got = bool(py_re.search(text))
    assert got == expected, f"Python regex mismatch for {text!r}: expected {expected}, got {got}"

# Validate all path_rules compile in Python
for rule in cfg.get("path_rules", []):
    re.compile(rule["pattern"])
for rule in patch_rules:
    re.compile(rule["file_pattern"])
    re.compile(rule["changed_line_pattern"])

assert os.path.isfile(workflow_path), f"Missing workflow file: {workflow_path}"
with open(workflow_path, encoding="utf-8") as f:
    wf_text = f.read()

m = re.search(r"const fallbackConfig = (\{.*?\n            \});", wf_text, re.S)
assert m, f"Could not locate fallbackConfig in {workflow_path}"
fallback_js = m.group(1)

if shutil.which("node"):
    node_check = r"""
const vm = require('vm');
const { cfg, fallbackJs, cases } = JSON.parse(process.argv[1]);
const fallback = vm.runInNewContext('(' + fallbackJs + ')');
const expected = { path_rules: cfg.path_rules, patch_rules: cfg.patch_rules };
if (JSON.stringify(fallback) !== JSON.stringify(expected)) {
  console.error('fallbackConfig in pr-stop-lines.yml drifted from scripts/agent/stop_lines.json');
  console.error('Expected:', JSON.stringify(expected, null, 2));
  console.error('Actual:  ', JSON.stringify(fallback, null, 2));
  process.exit(1);
}
for (const r of cfg.path_rules) new RegExp(r.pattern);
for (const r of cfg.patch_rules) {
  new RegExp(r.file_pattern);
  const re = new RegExp(r.changed_line_pattern);
  for (const [text, exp] of cases) {
    const got = re.test(text);
    if (got !== exp) {
      console.error(`Node RegExp mismatch for ${JSON.stringify(text)}: expected ${exp}, got ${got}`);
      process.exit(1);
    }
  }
}
"""
    subprocess.run(
        ["node", "-e", node_check, json.dumps({"cfg": cfg, "fallbackJs": fallback_js, "cases": cases})],
        check=True,
    )
else:
    # Fallback text check when node is unavailable: verify every pattern & reason literal appears in fallbackConfig
    for r in cfg["path_rules"]:
        assert r["reason"] in fallback_js, f"Missing path_rule reason in fallbackConfig: {r['reason']}"
    for r in cfg["patch_rules"]:
        assert r["reason"] in fallback_js, f"Missing patch_rule reason in fallbackConfig: {r['reason']}"
PY

echo "[PASS] review_prep_test.sh verified stop_lines.json SSOT (path + patch rules + workflow sync + Python/Node regex parity), delimiter/FD isolation, --force, and --min-tests anti-silent-skip floor."
