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
#      in tests/<layer>/CMakeLists.txt DO trigger Stop-Line (patch_rules).
#    - Python `re` and Node.js `RegExp` parity and exact sync with `.github/workflows/pr-stop-lines.yml` fallbackConfig.
# 5. --min-tests floor fails closed (CTEST_RC=97) when ctest discovers fewer than MIN_TESTS suites.
# 6. Merge-conflict probe against origin/main fails closed (merge_conflict=true, rc=96) without running stale guards.
# 7. Clean merge with diverged origin/main runs guards on the merged tree (seeing both PR and main changes) and passes.
# 8. Strict SHA verification fails closed (sha_mismatch=true, rc=98) when FETCH_HEAD != headRefOid.
# 9. --skip-pending-ci skips PRs with QUEUED/IN_PROGRESS statusCheckRollup while default mode prepares them with ci_status="pending".
# 10. Per-PR `git worktree add --detach` failure fails closed (worktree_add_failed=true, rc=94) and continues processing remaining PRs.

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
SHA_MAP_FILE="${TMP_ROOT}/sha-map.env"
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
  cat >shared_conflict.txt <<'EOF'
line-1=base
EOF

  # Child guard script intentionally drains stdin to catch unisolated `while read` loops,
  # and checks that merged-tree files from main exist when testing a clean diverged PR.
  cat >tests/guards/ablation_verify.sh <<'EOF'
#!/usr/bin/env bash
cat >/dev/null || true
if [[ -f pr_clean_merge_only.txt ]]; then
  if [[ ! -f main_diverged_marker.txt ]]; then
    echo "ERROR: Expected merged tree to include main_diverged_marker.txt!" >&2
    exit 1
  fi
  echo "MERGED_TREE_VERIFIED=1"
fi
echo "stub ablation ok"
EOF
  chmod +x tests/guards/ablation_verify.sh

  git add .
  git commit -m "seed" >/dev/null 2>&1
  BASE_COMMIT="$(git rev-parse HEAD)"

  # Advance origin/main beyond BASE_COMMIT so PRs branched from BASE_COMMIT exercise
  # both clean merges (seeing main_diverged_marker.txt) and conflicts (shared_conflict.txt).
  git checkout -q -b main "$BASE_COMMIT"
  echo "line-1=from-main" >shared_conflict.txt
  echo "main-marker" >main_diverged_marker.txt
  git add shared_conflict.txt main_diverged_marker.txt
  git commit -m "main: advance base branch" >/dev/null 2>&1
  MAIN_COMMIT="$(git rev-parse HEAD)"
  git push origin "HEAD:refs/heads/main" >/dev/null 2>&1

  # Base PRs (no conflict with main)
  git push origin "${MAIN_COMMIT}:refs/pull/101/head" >/dev/null 2>&1
  git push origin "${MAIN_COMMIT}:refs/pull/102/head" >/dev/null 2>&1
  git push origin "${MAIN_COMMIT}:refs/pull/104/head" >/dev/null 2>&1

  record_sha() {
    echo "SHA_${1}=$(git rev-parse HEAD)" >>"$SHA_MAP_FILE"
  }
  echo "SHA_101=${MAIN_COMMIT}" >"$SHA_MAP_FILE"
  echo "SHA_102=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"
  echo "SHA_104=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"

  # PR #105: Normal test target addition in tests/net/CMakeLists.txt (must NOT trigger Stop-Line)
  git checkout -q -b pr-105 "$MAIN_COMMIT"
  cat >>tests/net/CMakeLists.txt <<'EOF'
add_executable(lexweir-wrap-extra extra_test.cpp)
target_link_libraries(lexweir-wrap-extra PRIVATE lexweir_net_streaming)
add_test(NAME lexweir.net.extra COMMAND lexweir-wrap-extra)
EOF
  git commit -am "test: add net unit test target" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/105/head" >/dev/null 2>&1
  record_sha 105

  # PR #106: Compiler/sanitizer flag tampering in tests/net/CMakeLists.txt (MUST trigger Stop-Line patch_rules)
  git checkout -q -b pr-106 "$MAIN_COMMIT"
  echo 'target_compile_options(lexweir_streaming_proxy_test PRIVATE -Wno-error -fno-sanitize=address)' >>tests/net/CMakeLists.txt
  git commit -am "bad: weaken compiler flags in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/106/head" >/dev/null 2>&1
  record_sha 106

  # PR #107: Meta-rule path modification (AGENTS.md + .agents/skills + scripts/agent) (MUST trigger Stop-Line)
  git checkout -q -b pr-107 "$MAIN_COMMIT"
  echo '# weakened' >>AGENTS.md
  git commit -am "bad: touch AGENTS.md" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/107/head" >/dev/null 2>&1
  record_sha 107

  # PR #108: External dependency resolution (find_package) in tests/net/CMakeLists.txt
  git checkout -q -b pr-108 "$MAIN_COMMIT"
  echo 'find_package(Boost REQUIRED)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add find_package in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/108/head" >/dev/null 2>&1
  record_sha 108

  # PR #109: Compile definitions in tests/net/CMakeLists.txt
  git checkout -q -b pr-109 "$MAIN_COMMIT"
  echo 'target_compile_definitions(lexweir_streaming_proxy_test PRIVATE NDEBUG=1)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add target_compile_definitions in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/109/head" >/dev/null 2>&1
  record_sha 109

  # PR #110: Linker flags in tests/net/CMakeLists.txt
  git checkout -q -b pr-110 "$MAIN_COMMIT"
  echo 'set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add CMAKE_EXE_LINKER_FLAGS in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/110/head" >/dev/null 2>&1
  record_sha 110

  # PR #111: Optimization flag -O0 in tests/net/CMakeLists.txt
  git checkout -q -b pr-111 "$MAIN_COMMIT"
  echo 'set(TEST_OPT_FLAG "-O0")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add -O0 in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/111/head" >/dev/null 2>&1
  record_sha 111

  # PR #112: Warning suppression flag -w in tests/net/CMakeLists.txt
  git checkout -q -b pr-112 "$MAIN_COMMIT"
  echo 'set(TEST_WARN_FLAG "-w")' >>tests/net/CMakeLists.txt
  git commit -am "bad: add -w in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/112/head" >/dev/null 2>&1
  record_sha 112

  # PR #113: FetchContent_Declare in tests/net/CMakeLists.txt
  git checkout -q -b pr-113 "$MAIN_COMMIT"
  echo 'FetchContent_Declare(ext GIT_REPOSITORY https://example.com/ext.git)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add FetchContent_Declare in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/113/head" >/dev/null 2>&1
  record_sha 113

  # PR #114: pkg_check_modules in tests/net/CMakeLists.txt
  git checkout -q -b pr-114 "$MAIN_COMMIT"
  echo 'pkg_check_modules(FOO REQUIRED foo)' >>tests/net/CMakeLists.txt
  git commit -am "bad: add pkg_check_modules in tests/net/CMakeLists.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/114/head" >/dev/null 2>&1
  record_sha 114

  # PR #115: Conflicting PR branched from BASE_COMMIT modifying shared_conflict.txt
  git checkout -q -b pr-115 "$BASE_COMMIT"
  echo "line-1=from-pr-115-conflict" >shared_conflict.txt
  git commit -am "conflict: touch shared_conflict.txt" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/115/head" >/dev/null 2>&1
  record_sha 115

  # PR #116: Clean diverged PR branched from BASE_COMMIT modifying an independent file
  git checkout -q -b pr-116 "$BASE_COMMIT"
  echo "pr-116-change" >pr_clean_merge_only.txt
  git add pr_clean_merge_only.txt
  git commit -m "feat: diverged clean merge" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/116/head" >/dev/null 2>&1
  record_sha 116

  # PR #117: FETCH_HEAD != headRefOid (strict SHA mismatch test)
  git checkout -q -b pr-117 "$MAIN_COMMIT"
  echo "pr-117-actual" >pr_117.txt
  git add pr_117.txt
  git commit -m "feat: pr 117 actual commit" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/117/head" >/dev/null 2>&1
  record_sha 117

  # PR #118: Pending CI check (QUEUED/IN_PROGRESS)
  git checkout -q -b pr-118 "$MAIN_COMMIT"
  echo "pr-118-pending" >pr_118.txt
  git add pr_118.txt
  git commit -m "feat: pr 118 pending ci" >/dev/null 2>&1
  git push origin "HEAD:refs/pull/118/head" >/dev/null 2>&1
  record_sha 118

  # PR #119: Base ref fetch failure (even with a stale local refs/remotes/origin/stale-base ref!)
  git update-ref refs/remotes/origin/stale-base "$BASE_COMMIT"
  git push origin "${MAIN_COMMIT}:refs/pull/119/head" >/dev/null 2>&1
  echo "SHA_119=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"

  # PR #120: Failed + pending CI check (ci_status="fail"; --skip-pending-ci must NOT skip!)
  git push origin "${MAIN_COMMIT}:refs/pull/120/head" >/dev/null 2>&1
  echo "SHA_120=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"

  # PR #121 & #122: Multi-PR loop resilience when `git worktree add --detach` fails on PR #121
  git push origin "${MAIN_COMMIT}:refs/pull/121/head" >/dev/null 2>&1
  echo "SHA_121=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"
  git push origin "${MAIN_COMMIT}:refs/pull/122/head" >/dev/null 2>&1
  echo "SHA_122=${MAIN_COMMIT}" >>"$SHA_MAP_FILE"

  git checkout -q main
)

# shellcheck disable=SC1090
source "$SHA_MAP_FILE"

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

cat >"${STUB_BIN}/gh" <<EOF
#!/usr/bin/env bash
set -euo pipefail
if [[ "\${1:-}" == "pr" && "\${2:-}" == "list" ]]; then
  if [[ "\${STUB_GH_LIST_MODE:-default}" == "wt-fail" ]]; then
    cat <<'JSON'
[
  {
    "number": 121,
    "title": "fix: PR A whose worktree add fails",
    "isDraft": false,
    "headRefOid": "${SHA_121}",
    "headRefName": "fix/pr-121-wt-fail",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [{"path": "tests/net/CMakeLists.txt"}]
  },
  {
    "number": 122,
    "title": "feat: PR B processed cleanly after PR A worktree failure",
    "isDraft": false,
    "headRefOid": "${SHA_122}",
    "headRefName": "feat/pr-122-after-wt-fail",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"}
    ],
    "comments": [],
    "files": [{"path": "src/cli/main.cpp"}]
  }
]
JSON
    exit 0
  fi
  cat <<'JSON'
[
  {
    "number": 101,
    "title": "feat(cli,net): defaults, Firefox/cURL cookie sync, keep-alive decoupling",
    "isDraft": false,
    "headRefOid": "${SHA_101}",
    "headRefName": "feat/pr-101",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"},
      {"name": "Guards (macos-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"}
    ],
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
    "headRefOid": "${SHA_102}",
    "headRefName": "chore/pr-102",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "BLOCKED",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "FAILURE"}
    ],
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
    "headRefOid": "0000000000000000000000000000000000000103",
    "headRefName": "wip/pr-103",
    "baseRefName": "main",
    "mergeable": "UNKNOWN",
    "mergeStateStatus": "DRAFT",
    "statusCheckRollup": [],
    "comments": [],
    "files": [{"path": "src/cli/main.cpp"}]
  },
  {
    "number": 104,
    "title": "fix: already reviewed",
    "isDraft": false,
    "headRefOid": "${SHA_104}",
    "headRefName": "fix/pr-104",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [
      {"body": "<!-- lexweir-nightly-review: ${SHA_104} -->\nLGTM"}
    ],
    "files": [{"path": "src/cli/main.cpp"}]
  },
  {
    "number": 105,
    "title": "test(net): add unit test target in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_105}",
    "headRefName": "test/pr-105",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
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
    "headRefOid": "${SHA_106}",
    "headRefName": "bad/pr-106",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 107,
    "title": "chore(workflow): touch AGENTS.md, skills & agent scripts",
    "isDraft": false,
    "headRefOid": "${SHA_107}",
    "headRefName": "chore/pr-107",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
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
    "headRefOid": "${SHA_108}",
    "headRefName": "bad/pr-108",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 109,
    "title": "bad(net): add target_compile_definitions in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_109}",
    "headRefName": "bad/pr-109",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 110,
    "title": "bad(net): add CMAKE_EXE_LINKER_FLAGS in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_110}",
    "headRefName": "bad/pr-110",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 111,
    "title": "bad(net): add -O0 in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_111}",
    "headRefName": "bad/pr-111",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 112,
    "title": "bad(net): add -w in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_112}",
    "headRefName": "bad/pr-112",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 113,
    "title": "bad(net): add FetchContent_Declare in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_113}",
    "headRefName": "bad/pr-113",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 114,
    "title": "bad(net): add pkg_check_modules in tests/net/CMakeLists.txt",
    "isDraft": false,
    "headRefOid": "${SHA_114}",
    "headRefName": "bad/pr-114",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "tests/net/CMakeLists.txt"}
    ]
  },
  {
    "number": 115,
    "title": "fix(net): conflicting change against main",
    "isDraft": false,
    "headRefOid": "${SHA_115}",
    "headRefName": "fix/pr-115-conflict",
    "baseRefName": "main",
    "mergeable": "CONFLICTING",
    "mergeStateStatus": "DIRTY",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"}
    ],
    "comments": [],
    "files": [
      {"path": "shared_conflict.txt"}
    ]
  },
  {
    "number": 116,
    "title": "feat(net): diverged clean merge against main",
    "isDraft": false,
    "headRefOid": "${SHA_116}",
    "headRefName": "feat/pr-116-clean-merge",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "BEHIND",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"}
    ],
    "comments": [],
    "files": [
      {"path": "pr_clean_merge_only.txt"}
    ]
  },
  {
    "number": 117,
    "title": "fix: drifted headRefOid vs FETCH_HEAD",
    "isDraft": false,
    "headRefOid": "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef",
    "headRefName": "fix/pr-117-mismatch",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [],
    "comments": [],
    "files": [
      {"path": "pr_117.txt"}
    ]
  },
  {
    "number": 118,
    "title": "feat: pending macOS runner CI",
    "isDraft": false,
    "headRefOid": "${SHA_118}",
    "headRefName": "feat/pr-118-pending",
    "baseRefName": "main",
    "mergeable": "MERGEABLE",
    "mergeStateStatus": "CLEAN",
    "statusCheckRollup": [
      {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"},
      {"name": "Guards (macos-latest)", "status": "IN_PROGRESS", "conclusion": null}
    ],
    "comments": [],
    "files": [
      {"path": "pr_118.txt"}
    ]
  }
]
JSON
  exit 0
fi
if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" && "\${3:-}" == "104" ]]; then
  cat <<'JSON'
{
  "number": 104,
  "title": "fix: already reviewed, forced re-run",
  "isDraft": false,
  "headRefOid": "${SHA_104}",
  "headRefName": "fix/pr-104",
  "baseRefName": "main",
  "mergeable": "MERGEABLE",
  "mergeStateStatus": "CLEAN",
  "statusCheckRollup": [],
  "comments": [
    {"body": "<!-- lexweir-nightly-review: ${SHA_104} -->\nLGTM"}
  ],
  "files": [{"path": "src/cli/main.cpp"}]
}
JSON
  exit 0
fi
if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" && "\${3:-}" == "118" ]]; then
  cat <<'JSON'
{
  "number": 118,
  "title": "feat: pending macOS runner CI",
  "isDraft": false,
  "headRefOid": "${SHA_118}",
  "headRefName": "feat/pr-118-pending",
  "baseRefName": "main",
  "mergeable": "MERGEABLE",
  "mergeStateStatus": "CLEAN",
  "statusCheckRollup": [
    {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "SUCCESS"},
    {"name": "Guards (macos-latest)", "status": "QUEUED", "conclusion": null}
  ],
  "comments": [],
  "files": [{"path": "pr_118.txt"}]
}
JSON
  exit 0
fi
if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" && "\${3:-}" == "119" ]]; then
  cat <<'JSON'
{
  "number": 119,
  "title": "fix: missing remote base ref with stale local tracking ref",
  "isDraft": false,
  "headRefOid": "${SHA_119}",
  "headRefName": "fix/pr-119-base-fetch-fail",
  "baseRefName": "stale-base",
  "mergeable": "MERGEABLE",
  "mergeStateStatus": "CLEAN",
  "statusCheckRollup": [],
  "comments": [],
  "files": [{"path": "src/cli/main.cpp"}]
}
JSON
  exit 0
fi
if [[ "\${1:-}" == "pr" && "\${2:-}" == "view" && "\${3:-}" == "120" ]]; then
  cat <<'JSON'
{
  "number": 120,
  "title": "fix: one CI job already failed while another is still running",
  "isDraft": false,
  "headRefOid": "${SHA_120}",
  "headRefName": "fix/pr-120-fail-and-pending",
  "baseRefName": "main",
  "mergeable": "MERGEABLE",
  "mergeStateStatus": "CLEAN",
  "statusCheckRollup": [
    {"name": "Guards (ubuntu-latest)", "status": "COMPLETED", "conclusion": "FAILURE"},
    {"name": "Guards (macos-latest)", "status": "IN_PROGRESS", "conclusion": null}
  ],
  "comments": [],
  "files": [{"path": "src/cli/main.cpp"}]
}
JSON
  exit 0
fi
echo "unexpected gh invocation: \$*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

RUN_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$RUN_OUT" "$SHA_101" <<'PY'
import json, os, sys

out_dir, run_out, sha_101 = sys.argv[1], sys.argv[2], sys.argv[3]
errors = []

if "PENDING_PRS=16" not in run_out:
    errors.append(f"Expected PENDING_PRS=16 in stdout, got:\n{run_out}")
expected_101_line = f"PR=#101 SHA={sha_101} CONFLICT=0 CI=pass ABLATION_RC=0 CTEST_RC=0 CTESTS=12 STOP_HITS=none"
if expected_101_line not in run_out:
    errors.append(f"Expected '{expected_101_line}' for PR #101, got:\n{run_out}")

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
    if d101.get("merge_conflict") is not False or d101.get("sha_mismatch") is not False or d101.get("worktree_add_failed") is not False:
        errors.append(f"PR #101 conflict/sha/wt flags mismatch: {d101}")
    if d101.get("ci_status") != "pass" or d101.get("github_mergeable") != "MERGEABLE":
        errors.append(f"PR #101 CI/mergeable metadata mismatch: {d101}")

d102 = load_summary(102)
if d102:
    if d102.get("stop_line_hits") != ["vcpkg.json", "CMakeLists.txt"]:
        errors.append(f"PR #102 stop_line_hits mismatch: {d102.get('stop_line_hits')!r}")
    if d102.get("ci_status") != "fail":
        errors.append(f"PR #102 expected ci_status='fail', got: {d102.get('ci_status')!r}")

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

# PR #115: Merge conflict against origin/main -> merge_conflict=true, rc=96, stale ablation NOT executed
d115 = load_summary(115)
if d115:
    if d115.get("merge_conflict") is not True or d115.get("sha_mismatch") is not False:
        errors.append(f"PR #115 expected merge_conflict=true, sha_mismatch=false, got: {d115}")
    if d115.get("ablation_exit_code") != 96 or d115.get("ctest_exit_code") != 96:
        errors.append(f"PR #115 expected rc=96 on merge conflict, got: {d115}")
    if "CONFLICT=1" not in run_out:
        errors.append(f"Expected CONFLICT=1 in stdout for PR #115, got:\n{run_out}")
    with open(d115["ablation_log"], encoding="utf-8") as f:
        log115 = f.read()
    if "stub ablation ok" in log115:
        errors.append("PR #115 ran stale ablation_verify.sh despite merge conflict!")

# PR #116: Clean diverged merge against origin/main -> runs guards on merged tree and passes
d116 = load_summary(116)
if d116:
    if d116.get("merge_conflict") is not False or d116.get("ablation_exit_code") != 0 or d116.get("ctest_exit_code") != 0:
        errors.append(f"PR #116 clean diverged merge should pass, got: {d116}")
    with open(d116["ablation_log"], encoding="utf-8") as f:
        log116 = f.read()
    if "MERGED_TREE_VERIFIED=1" not in log116:
        errors.append(f"PR #116 guards did not see merged origin/main tree! Log:\n{log116}")

# PR #117: FETCH_HEAD != headRefOid -> sha_mismatch=true, fail-closed rc=98
d117 = load_summary(117)
if d117:
    if d117.get("sha_mismatch") is not True or d117.get("merge_conflict") is not False:
        errors.append(f"PR #117 expected sha_mismatch=true, got: {d117}")
    if d117.get("ablation_exit_code") != 98 or d117.get("ctest_exit_code") != 98:
        errors.append(f"PR #117 expected rc=98 on SHA mismatch, got: {d117}")
    with open(d117["ablation_log"], encoding="utf-8") as f:
        log117 = f.read()
    if "stub ablation ok" in log117:
        errors.append("PR #117 ran guards despite SHA mismatch!")

# PR #118: Pending CI is still prepared in default mode with ci_status="pending"
d118 = load_summary(118)
if d118:
    if d118.get("ci_status") != "pending" or d118.get("ablation_exit_code") != 0:
        errors.append(f"PR #118 default mode should prepare with ci_status='pending', got: {d118}")
    if "CI=pending" not in run_out:
        errors.append(f"Expected CI=pending in stdout for PR #118, got:\n{run_out}")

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

# Verify --skip-pending-ci skips PR #118 (ci_status="pending"), but STILL prepares PR #120 (ci_status="fail" with 1 FAILURE + 1 IN_PROGRESS)
SKIP_CI_DIR="${TMP_ROOT}/reports-skip-ci"
mkdir -p "$SKIP_CI_DIR"
SKIP_CI_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --pr 118 --skip-pending-ci --out-dir "$SKIP_CI_DIR"
)"
python3 - "$SKIP_CI_DIR" "$SKIP_CI_OUT" <<'PY'
import os, sys
skip_dir, skip_out = sys.argv[1], sys.argv[2]
assert "PENDING_PRS=0" in skip_out, f"Expected PENDING_PRS=0 with --skip-pending-ci on PR #118, got:\n{skip_out}"
assert not os.path.exists(os.path.join(skip_dir, "pr-118-summary.json")), "PR #118 should be skipped with --skip-pending-ci"
PY

FAIL_PENDING_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --pr 120 --skip-pending-ci --out-dir "$SKIP_CI_DIR"
)"
python3 - "$SKIP_CI_DIR" "$FAIL_PENDING_OUT" <<'PY'
import json, os, sys
skip_dir, out = sys.argv[1], sys.argv[2]
assert "PENDING_PRS=1" in out, f"Expected PR #120 (fail + in_progress) NOT to be skipped by --skip-pending-ci, got:\n{out}"
with open(os.path.join(skip_dir, "pr-120-summary.json"), encoding="utf-8") as f:
    d120 = json.load(f)
assert d120["ci_status"] == "fail", f"Expected ci_status='fail' for PR #120, got {d120['ci_status']!r}"
assert d120["base_fetch_failed"] is False
PY

# Verify base ref fetch failure fails closed (base_fetch_failed=true, rc=95) even when a stale local refs/remotes/origin/<base> exists
BASE_FAIL_DIR="${TMP_ROOT}/reports-base-fail"
mkdir -p "$BASE_FAIL_DIR"
BASE_FAIL_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_CTEST_COUNT=12 bash scripts/agent/review_prep.sh --pr 119 --out-dir "$BASE_FAIL_DIR"
)"
python3 - "$BASE_FAIL_DIR" "$BASE_FAIL_OUT" <<'PY'
import json, os, sys
out_dir, out = sys.argv[1], sys.argv[2]
assert "PENDING_PRS=1" in out, f"Expected PENDING_PRS=1 for PR #119, got:\n{out}"
with open(os.path.join(out_dir, "pr-119-summary.json"), encoding="utf-8") as f:
    d119 = json.load(f)
assert d119["base_fetch_failed"] is True, f"Expected base_fetch_failed=true, got {d119}"
assert d119["ablation_exit_code"] == 95 and d119["ctest_exit_code"] == 95, f"Expected rc=95 on base ref fetch failure, got {d119}"
with open(d119["ablation_log"], encoding="utf-8") as f:
    log119 = f.read()
assert "stub ablation ok" not in log119, "PR #119 ran stale guards despite base ref fetch failure!"
assert "Failed to fetch base ref" in log119, f"Missing base fetch failure diagnostic:\n{log119}"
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
    for r in cfg["path_rules"]:
        assert r["reason"] in fallback_js, f"Missing path_rule reason in fallbackConfig: {r['reason']}"
    for r in cfg["patch_rules"]:
        assert r["reason"] in fallback_js, f"Missing patch_rule reason in fallbackConfig: {r['reason']}"
PY

# Verify per-PR `git worktree add --detach` failure on PR #121 fails closed (worktree_add_failed=true, rc=94)
# AND continues processing PR #122 cleanly without aborting the loop.
WT_FAIL_BIN="${TMP_ROOT}/wt-fail-bin"
WT_FAIL_DIR="${TMP_ROOT}/reports-wt-fail"
REAL_GIT="$(command -v git)"
mkdir -p "$WT_FAIL_BIN" "$WT_FAIL_DIR"
cat >"${WT_FAIL_BIN}/git" <<EOF
#!/usr/bin/env bash
if [[ "\${1:-}" == "worktree" && "\${2:-}" == "add" && "\$*" == *"pr-121-"* ]]; then
  echo "fatal: simulated git worktree add failure for PR 121" >&2
  exit 128
fi
exec "${REAL_GIT}" "\$@"
EOF
chmod +x "${WT_FAIL_BIN}/git"

set +e
WT_FAIL_OUT="$(
  cd "$WORK_REPO" &&
  PATH="${WT_FAIL_BIN}:${STUB_BIN}:${PATH}" STUB_GH_LIST_MODE="wt-fail" STUB_CTEST_COUNT=12 \
    bash scripts/agent/review_prep.sh --out-dir "$WT_FAIL_DIR" 2>&1
)"
WT_FAIL_RC=$?
set -e
if [[ "$WT_FAIL_RC" -ne 0 ]]; then
  echo "[FAIL] review_prep.sh aborted multi-PR loop (rc=${WT_FAIL_RC}) when git worktree add failed on PR #121! Output:" >&2
  printf '%s\n' "$WT_FAIL_OUT" >&2
  exit 1
fi
python3 - "$WT_FAIL_DIR" "$WT_FAIL_OUT" <<'PY'
import json, os, sys

out_dir, out = sys.argv[1], sys.argv[2]
assert "PENDING_PRS=2" in out, f"Expected PENDING_PRS=2 after PR #121 worktree failure + PR #122 success, got:\n{out}"
assert "PR=#121 " in out and "ABLATION_RC=94 CTEST_RC=94" in out, f"Missing rc=94 status line for PR #121:\n{out}"
assert "PR=#122 " in out and "ABLATION_RC=0 CTEST_RC=0 CTESTS=12" in out, f"Missing clean pass status line for PR #122:\n{out}"

with open(os.path.join(out_dir, "pr-121-summary.json"), encoding="utf-8") as f:
    d121 = json.load(f)
assert d121["worktree_add_failed"] is True, f"Expected worktree_add_failed=true for PR #121, got {d121}"
assert d121["base_fetch_failed"] is False and d121["sha_mismatch"] is False and d121["merge_conflict"] is False
assert d121["ablation_exit_code"] == 94 and d121["ctest_exit_code"] == 94
assert d121["stop_line_hits"] == ["tests/net/CMakeLists.txt"], f"Expected fail-closed patch_rule Stop-Line hit when worktree add fails: {d121}"
assert any("worktree add failed" in r.get("reason", "") for r in d121["stop_line_reasons"]), f"Expected 'worktree add failed' reason: {d121}"
with open(d121["ablation_log"], encoding="utf-8") as f:
    log121 = f.read()
assert "simulated git worktree add failure for PR 121" in log121, f"Missing captured worktree stderr in log:\n{log121}"
assert "stub ablation ok" not in log121, "PR #121 should not have run ablation after worktree add failure!"

with open(os.path.join(out_dir, "pr-122-summary.json"), encoding="utf-8") as f:
    d122 = json.load(f)
assert d122["worktree_add_failed"] is False, f"Expected worktree_add_failed=false for PR #122, got {d122}"
assert d122["ablation_exit_code"] == 0 and d122["ctest_exit_code"] == 0 and d122["ctest_discovered_count"] == 12
assert d122["stop_line_hits"] == []
PY

echo "[PASS] review_prep_test.sh verified stop_lines.json SSOT, merge-conflict probe, merged-tree guard execution, strict SHA verification, per-PR worktree-add fail-closed isolation, --skip-pending-ci, delimiter/FD isolation, --force, and --min-tests floor."
