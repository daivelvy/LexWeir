#!/usr/bin/env bash
# Magpie-style "Break it on purpose" (Red-Green Ablation) verification runner.
# Clones src/ into an isolated temp workspace, injects 5 distinct architectural
# and security violations one by one, asserts arch_guard_test turns RED on each,
# and asserts both arch_guard_test and arena_budget_guard_test pass GREEN on clean tree.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

CXX_BIN="${CXX:-g++}"
CXXFLAGS=(-std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror)

echo "[1/3] Compiling zero-dependency C++20 guard binaries..."
"${CXX_BIN}" "${CXXFLAGS[@]}" \
  -I"${REPO_ROOT}/src" -I"${REPO_ROOT}/tests/guards" \
  -DLEXWEIR_SOURCE_DIR="\"${REPO_ROOT}\"" \
  "${REPO_ROOT}/tests/guards/arch_guard_test.cpp" \
  -o "${TMP_WORK}/arch_guard_test"

"${CXX_BIN}" "${CXXFLAGS[@]}" \
  -I"${REPO_ROOT}/src" -I"${REPO_ROOT}/tests/guards" \
  "${REPO_ROOT}/src/core/arena.cpp" \
  "${REPO_ROOT}/tests/guards/arena_budget_guard_test.cpp" \
  -o "${TMP_WORK}/arena_budget_guard_test"

reset_scratch_repo() {
  rm -rf "${TMP_WORK}/mutated"
  mkdir -p "${TMP_WORK}/mutated"
  cp -R "${REPO_ROOT}/src" "${TMP_WORK}/mutated/src"
}

expect_red() {
  local label="$1"
  if "${TMP_WORK}/arch_guard_test" --repo-root "${TMP_WORK}/mutated" >/dev/null 2>&1; then
    echo "  [ABLATION FAIL] Guard stayed FALSE-GREEN on injected violation: ${label}" >&2
    exit 1
  else
    echo "  [ABLATION RED OK] Caught injected violation: ${label}"
  fi
}

echo "[2/3] Running Break-It-On-Purpose (Red) ablation mutations..."

# Mutation 1: Upward physical layer dependency (L1 pipeline -> L3 net)
reset_scratch_repo
printf '\n#include "net/upstream_tier.hpp"\n' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
expect_red "L1 pipeline including L3 net header"

# Mutation 2: Banned backtracking <regex>
reset_scratch_repo
printf '\n#include <regex>\n' >> "${TMP_WORK}/mutated/src/policy/policy_snapshot.hpp"
expect_red "Banned <regex> header in src/policy"

# Mutation 3: Banned <boost/...>
reset_scratch_repo
printf '\n#include <boost/asio.hpp>\n' >> "${TMP_WORK}/mutated/src/net/upstream_tier.hpp"
expect_red "Banned <boost/asio.hpp> header in src/net"

# Mutation 4: I/O header inside pure src/pipeline/
reset_scratch_repo
printf '\n#include <fstream>\n' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
expect_red "Forbidden <fstream> I/O header inside pure src/pipeline"

# Mutation 5: std::mutex on Shared-Nothing hot path
reset_scratch_repo
printf '\n#include <mutex>\n' >> "${TMP_WORK}/mutated/src/net/upstream_tier.hpp"
expect_red "Forbidden <mutex> on Shared-Nothing hot path src/net"

# Mutation 6: Namespace-scope eager RE2 compilation
reset_scratch_repo
cat << 'EOF' >> "${TMP_WORK}/mutated/src/pipeline/pipeline_types.hpp"
namespace lexweir::pipeline {
struct RE2 { explicit RE2(const char*) {} };
static const RE2 kEagerGlobalRegex("sk-[a-zA-Z0-9]{32}");
}
EOF
expect_red "Namespace-scope eager static RE2 compilation"

echo "[3/3] Running Clean-Tree (Green) architecture & arena zero-heap verification..."
"${TMP_WORK}/arch_guard_test" --repo-root "${REPO_ROOT}"
"${TMP_WORK}/arena_budget_guard_test"

echo "ALL C++20 ARCHITECTURE & ARENA BUDGET GUARDS VERIFIED (6 RED ABLATIONS + 2 GREEN SUITES)."
