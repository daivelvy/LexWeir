#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/review_prep.sh:
# 1. Empty STOP_HITS must NOT collapse tab delimiters or split comma-containing PR titles into stop_line_hits.
# 2. Multi-PR loop must isolate FD stdin so child scripts reading stdin cannot swallow subsequent PR rows.
# 3. Draft PRs and already-reviewed headRefOid SHAs are skipped by default, and --force re-runs reviewed SHAs.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REVIEW_PREP_SRC="${SCRIPT_DIR}/review_prep.sh"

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
  mkdir -p scripts/agent tests/guards
  cp "$REVIEW_PREP_SRC" scripts/agent/review_prep.sh
  chmod +x scripts/agent/review_prep.sh

  # Child guard script intentionally drains stdin to catch unisolated `while read` loops.
  cat >tests/guards/ablation_verify.sh <<'EOF'
#!/usr/bin/env bash
cat >/dev/null || true
echo "stub ablation ok"
EOF
  chmod +x tests/guards/ablation_verify.sh

  git add .
  git commit -m "seed" >/dev/null 2>&1
  HEAD_COMMIT="$(git rev-parse HEAD)"
  git push origin "HEAD:refs/heads/main" >/dev/null 2>&1
  git push origin "${HEAD_COMMIT}:refs/pull/101/head" >/dev/null 2>&1
  git push origin "${HEAD_COMMIT}:refs/pull/102/head" >/dev/null 2>&1
  git push origin "${HEAD_COMMIT}:refs/pull/104/head" >/dev/null 2>&1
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
    "comments": [],
    "files": [
      {"path": "vcpkg.json"},
      {"path": "src/net/CMakeLists.txt"},
      {"path": "src/net/http_message.cpp"}
    ]
  },
  {
    "number": 103,
    "title": "wip: draft pr",
    "isDraft": true,
    "headRefOid": "sha103ccc",
    "headRefName": "wip/pr-103",
    "comments": [],
    "files": [{"path": "src/cli/main.cpp"}]
  },
  {
    "number": 104,
    "title": "fix: already reviewed",
    "isDraft": false,
    "headRefOid": "sha104ddd",
    "headRefName": "fix/pr-104",
    "comments": [
      {"body": "<!-- lexweir-nightly-review: sha104ddd -->\nLGTM"}
    ],
    "files": [{"path": "src/cli/main.cpp"}]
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
  PATH="${STUB_BIN}:${PATH}" bash scripts/agent/review_prep.sh --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$RUN_OUT" <<'PY'
import json, os, sys

out_dir, run_out = sys.argv[1], sys.argv[2]
errors = []

if "PENDING_PRS=2" not in run_out:
    errors.append(f"Expected PENDING_PRS=2 in stdout, got:\n{run_out}")
if "PR=#101 SHA=sha101aaa ABLATION_RC=0 CTEST_RC=0 STOP_HITS=none" not in run_out:
    errors.append(f"Expected STOP_HITS=none for PR #101, got:\n{run_out}")

p101 = os.path.join(out_dir, "pr-101-summary.json")
if not os.path.isfile(p101):
    errors.append("Missing pr-101-summary.json")
else:
    with open(p101, encoding="utf-8") as f:
        d101 = json.load(f)
    exp_title_101 = "feat(cli,net): defaults, Firefox/cURL cookie sync, keep-alive decoupling"
    if d101.get("title") != exp_title_101:
        errors.append(f"PR #101 title mismatch: expected {exp_title_101!r}, got {d101.get('title')!r}")
    if d101.get("stop_line_hits") != []:
        errors.append(f"PR #101 stop_line_hits mismatch: expected [], got {d101.get('stop_line_hits')!r}")

p102 = os.path.join(out_dir, "pr-102-summary.json")
if not os.path.isfile(p102):
    errors.append("Missing pr-102-summary.json (swallowed by child stdin drain or loop abort)")
else:
    with open(p102, encoding="utf-8") as f:
        d102 = json.load(f)
    exp_title_102 = "chore(build): update CMakeLists, vcpkg"
    if d102.get("title") != exp_title_102:
        errors.append(f"PR #102 title mismatch: expected {exp_title_102!r}, got {d102.get('title')!r}")
    if d102.get("stop_line_hits") != ["vcpkg.json", "src/net/CMakeLists.txt"]:
        errors.append(
            f"PR #102 stop_line_hits mismatch: expected ['vcpkg.json', 'src/net/CMakeLists.txt'], got {d102.get('stop_line_hits')!r}"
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
  PATH="${STUB_BIN}:${PATH}" bash scripts/agent/review_prep.sh --pr 104 --force --out-dir "$OUT_DIR"
)"

python3 - "$OUT_DIR" "$FORCE_OUT" <<'PY'
import json, os, sys

out_dir, force_out = sys.argv[1], sys.argv[2]
with open(os.path.join(out_dir, "pr-104-summary.json"), encoding="utf-8") as f:
    d104 = json.load(f)
assert "PENDING_PRS=1" in force_out, f"Expected PENDING_PRS=1 on --force, got {force_out}"
assert d104["title"] == "fix: already reviewed, forced re-run", f"Unexpected title: {d104['title']!r}"
assert d104["stop_line_hits"] == [], f"Unexpected stop_line_hits: {d104['stop_line_hits']!r}"
PY

echo "[PASS] review_prep_test.sh verified empty STOP_HITS delimiter safety, stdin FD isolation, and --force filtering."
