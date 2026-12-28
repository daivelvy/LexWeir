#!/usr/bin/env bash
# Magpie-style "Break it on purpose" (Red-Green Ablation) verification runner.
# Verifies 7 C++20 physical/memory/security mutations + 2 multi-contributor doc/naming
# mutations all fail RED, then verifies the clean working tree passes GREEN.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

CXX_BIN="${CXX:-g++}"
PYTHON_BIN="${PYTHON:-python3}"
CXXFLAGS=(-std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror)

echo "[1/3] Compiling zero-dependency C++20 guard binaries & Header-First contracts..."
"${CXX_BIN}" "${CXXFLAGS[@]}" \
  -I"${REPO_ROOT}/src" -I"${REPO_ROOT}/tests/guards" \
  -DLEXWEIR_SOURCE_DIR="\"${REPO_ROOT}\"" \
  "${REPO_ROOT}/tests/guards/arch_guard_test.cpp" \
  -o "${TMP_WORK}/arch_guard_test"

"${CXX_BIN}" "${CXXFLAGS[@]}" \
  -I"${REPO_ROOT}/src" -I"${REPO_ROOT}/tests/guards" \
  "${REPO_ROOT}/src/core/arena.cpp" \
  "${REPO_ROOT}/src/pipeline/pipeline_types.cpp" \
  "${REPO_ROOT}/src/pipeline/pipeline_hook.cpp" \
  "${REPO_ROOT}/tests/guards/arena_budget_guard_test.cpp" \
  -o "${TMP_WORK}/arena_budget_guard_test"

reset_scratch_repo() {
  rm -rf "${TMP_WORK}/mutated"
  mkdir -p "${TMP_WORK}/mutated"
  cp -R "${REPO_ROOT}/src" "${TMP_WORK}/mutated/src"
  cp -R "${REPO_ROOT}/docs" "${TMP_WORK}/mutated/docs"
  cp -R "${REPO_ROOT}/tests" "${TMP_WORK}/mutated/tests"
  cp "${REPO_ROOT}/AGENTS.md" "${REPO_ROOT}/README.md" "${REPO_ROOT}/LESSONS.md" \
     "${REPO_ROOT}/CMakeLists.txt" "${REPO_ROOT}/vcpkg.json" "${TMP_WORK}/mutated/"
}

expect_cpp_red() {
  local label="$1"
  if "${TMP_WORK}/arch_guard_test" --repo-root "${TMP_WORK}/mutated" >/dev/null 2>&1; then
    echo "  [ABLATION FAIL] C++ Guard stayed FALSE-GREEN on injected violation: ${label}" >&2
    exit 1
  else
    echo "  [ABLATION RED OK] Caught injected violation: ${label}"
  fi
}

expect_doc_red() {
  local label="$1"
  if "${PYTHON_BIN}" "${REPO_ROOT}/tests/guards/doc_contract_guard.py" "${TMP_WORK}/mutated" >/dev/null 2>&1; then
    echo "  [ABLATION FAIL] Doc Guard stayed FALSE-GREEN on injected violation: ${label}" >&2
    exit 1
  else
    echo "  [ABLATION RED OK] Caught injected violation: ${label}"
  fi
}

echo "[2/3] Running 9 Break-It-On-Purpose (Red) ablation mutations..."

# Mutation 1: Upward physical layer dependency (L1 pipeline -> L3 net)
reset_scratch_repo
printf '\n#include "net/upstream_tier.hpp"\n' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
expect_cpp_red "L1 pipeline including L3 net header"

# Mutation 2: Banned backtracking <regex>
reset_scratch_repo
printf '\n#include <regex>\n' >> "${TMP_WORK}/mutated/src/policy/policy_snapshot.hpp"
expect_cpp_red "Banned <regex> header in src/policy"

# Mutation 3: Banned Boost component (<boost/asio.hpp> / <boost/regex.hpp>)
reset_scratch_repo
printf '\n#include <boost/asio.hpp>\n' >> "${TMP_WORK}/mutated/src/net/upstream_tier.hpp"
expect_cpp_red "Banned Boost component <boost/asio.hpp> header in src/net"

# Mutation 4: I/O header inside pure src/pipeline/
reset_scratch_repo
printf '\n#include <fstream>\n' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_hook.hpp"
expect_cpp_red "Forbidden <fstream> I/O header inside pure src/pipeline"

# Mutation 5: std::mutex on Shared-Nothing hot path
reset_scratch_repo
printf '\n#include <mutex>\n' >> "${TMP_WORK}/mutated/src/net/upstream_tier.hpp"
expect_cpp_red "Forbidden <mutex> on Shared-Nothing hot path src/net"

# Mutation 6: Namespace-scope eager RE2 compilation
reset_scratch_repo
cat << 'EOF' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
namespace lexweir::pipeline {
struct RE2 { explicit RE2(const char*) {} };
static const RE2 kEagerGlobalRegex("sk-[a-zA-Z0-9]{32}");
}
EOF
expect_cpp_red "Namespace-scope eager static RE2 compilation"

# Mutation 7: Wildcard bind literal ("0.0.0.0") in src/net/ (LOOPBACK_ONLY_BIND)
reset_scratch_repo
printf '\ninline constexpr const char* kWildcardBind = "0.0.0.0";\n' >> "${TMP_WORK}/mutated/src/net/upstream_tier.hpp"
expect_cpp_red "Wildcard bind literal \"0.0.0.0\" in src/net (LOOPBACK_ONLY_BIND)"

# Mutation 8: Proposal doc reintroduced under docs/rfcs/ instead of GitHub Issues
reset_scratch_repo
mkdir -p "${TMP_WORK}/mutated/docs/rfcs"
printf '# Stale Proposal\n' > "${TMP_WORK}/mutated/docs/rfcs/stale-proposal.md"
expect_doc_red "Proposal doc reintroduced under docs/rfcs/ instead of GitHub Issues"

# Mutation 9: Legacy 'aigw' naming drift reintroduced
reset_scratch_repo
printf '\n// legacy __AIGW_SEC_0001_ drift\n' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
expect_doc_red "Deprecated 'aigw' naming drift in source tree"

echo "[3/3] Running Clean-Tree (Green) architecture, arena zero-heap & doc contract verification..."
"${TMP_WORK}/arch_guard_test" --repo-root "${REPO_ROOT}"
"${TMP_WORK}/arena_budget_guard_test"
"${PYTHON_BIN}" "${REPO_ROOT}/tests/guards/doc_contract_guard.py" "${REPO_ROOT}"

echo "ALL MULTI-CONTRIBUTOR C++20 & DOC CONTRACT GUARDS VERIFIED (9 RED ABLATIONS + 3 GREEN SUITES)."
