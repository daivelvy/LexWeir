#!/usr/bin/env bash
set -euo pipefail

# Deterministic offline regression test suite for scripts/agent/merge_train.sh:
# 1. Static safety guards: zero `--admin` flags in merge_train.sh/merge_pr.sh,
#    FD-3 `\x1f` loop isolation, and zero `2>&1` merged into `gh --json`.
# 2. Five-gate fail-closed admission suite (with multi-line stderr `hint:` noise on gh exit 0):
#    - Draft PR, missing `auto-reviewed:low-risk`, every forbidden label
#      (`stop-line-hit`, `needs-human-review`, `blocked:p0`, `changes-requested`, `ready-for-manual-qa`),
#      CI `pending`/`fail`/`CANCELLED`/`none`, missing `lexweir-dual-review: <sha>`,
#      missing `lexweir-nightly-review: <sha>`, stale SHA markers, fenced-code-block-only markers,
#      and strict `FETCH_HEAD != headRefOid` SHA drift are 100% refused with zero merges/mutations.
# 3. Gate 5 trusted Stop-Line re-evaluation (`path_rules` + `patch_rules` from REPO_ROOT):
#    - Self-disabling PR touching `AGENTS.md` + `scripts/agent/stop_lines.json` and PR tampering
#      with `tests/net/CMakeLists.txt` (`-fno-sanitize=address`) are automatically intercepted,
#      labeled `stop-line-hit` + `needs-human-review` (removing `auto-reviewed:low-risk`), and
#      commented in Chinese; routine `add_test(...)` in `tests/net/CMakeLists.txt` merges cleanly.
# 4. Serial 3-PR Merge Train with conflict auto-demotion & continuation:
#    - PR #201 & PR #202 touch `shared.txt`, PR #203 touches independent file:
#      merges PR #201 (asserting temp verification worktree unmounted BEFORE `gh pr merge`),
#      detects PR #202 conflict against updated `origin/main` and demotes it to `changes-requested`
#      with a Chinese conflict-file comment, then runs merged-tree guards/CTest on PR #203
#      (seeing PR #201's commit) and merges PR #203 (`MERGED=2 DEMOTED_CONFLICT=1`).
# 5. Merged-tree secondary verification failure (`DEMOTED_GUARD=1`):
#    - 5a: Semantic regression when PR #302 coexists with merged PR #301 fails `ctest` -> demoted
#          to `changes-requested` with Chinese diagnostic comment (`DEMOTED_GUARD=1`), while PR #303 merges.
#    - 5b: Silent CTest suite drop below `--min-tests` fails closed (`CTEST_RC=97`, `DEMOTED_GUARD=1`).
# 6. `--always-verify-merged-tree`, `--pr <num>`, `--max-merges <n>`, & mid-flight TOCTOU defense:
#    - `--always-verify-merged-tree` verifies even the first PR (`MERGED_COUNT == 0`).
#    - `--max-merges 1` stops cleanly after 1 merge without touching remaining PRs.
#    - Mid-flight TOCTOU: if PR #402 gets `needs-human-review` while PR #401 merges, live re-check
#      refuses to merge PR #402.
# 7. `--dry-run`, `--lock-dir` contention (`exit 5`), `SIGTERM` cleanup (`exit 143`),
#    and fail-closed `gh` API / JSON errors (`exit 3`).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MERGE_TRAIN_SRC="${SCRIPT_DIR}/merge_train.sh"
MERGE_PR_SRC="${SCRIPT_DIR}/merge_pr.sh"
STOP_LINES_SRC="${SCRIPT_DIR}/stop_lines.json"

# ---------------------------------------------------------------------------
# Static safety guards
# ---------------------------------------------------------------------------
if grep -Eq -- '(^|[^a-zA-Z0-9_-])--admin([^a-zA-Z0-9_-]|$)' "$MERGE_TRAIN_SRC" "$MERGE_PR_SRC"; then
  echo "[FAIL] merge_train.sh / merge_pr.sh must NEVER pass --admin to gh pr merge!" >&2
  exit 1
fi
if ! grep -Fq 'read -r -u 3' "$MERGE_TRAIN_SRC"; then
  echo "[FAIL] merge_train.sh must isolate loop input on FD 3 (read -r -u 3)!" >&2
  exit 1
fi
if grep -Eq 'gh[[:space:]].*--json.*2>&1' "$MERGE_TRAIN_SRC"; then
  echo "[FAIL] merge_train.sh must never merge 2>&1 into gh --json stdout!" >&2
  exit 1
fi

TMP_ROOT="$(cd "$(mktemp -d /tmp/lexweir-merge-train-test.XXXXXX)" && pwd -P)"
ACTIVE_TERM_PID=""
cleanup_test() {
  if [[ -n "$ACTIVE_TERM_PID" ]]; then
    kill -TERM "$ACTIVE_TERM_PID" 2>/dev/null || true
    wait "$ACTIVE_TERM_PID" 2>/dev/null || true
  fi
  rm -rf "$TMP_ROOT"
}
trap cleanup_test EXIT

BARE_ORIGIN="${TMP_ROOT}/origin.git"
WORK_REPO="${TMP_ROOT}/lexweir"
STUB_BIN="${TMP_ROOT}/bin"
STATE_DIR="${TMP_ROOT}/state"
LOG_DIR="${TMP_ROOT}/logs"
mkdir -p "$BARE_ORIGIN" "$WORK_REPO" "$STUB_BIN" "$STATE_DIR" "$LOG_DIR"

# ---------------------------------------------------------------------------
# Stub `cmake` and `ctest` for deterministic fast offline merged-tree checks
# ---------------------------------------------------------------------------
cat >"${STUB_BIN}/cmake" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
cat >/dev/null || true
# Handle configure (`-S . -B build-guards ...`) and build (`--build build-guards`)
BUILD_DIR=""
prev=""
for arg in "$@"; do
  if [[ "$prev" == "-B" || "$prev" == "--build" ]]; then
    BUILD_DIR="$arg"
  fi
  prev="$arg"
done
if [[ -n "$BUILD_DIR" ]]; then
  mkdir -p "$BUILD_DIR"
  echo "built" >"${BUILD_DIR}/.built"
fi
echo "stub cmake ok: $*"
EOF
chmod +x "${STUB_BIN}/cmake"

cat >"${STUB_BIN}/ctest" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
cat >/dev/null || true
TEST_COUNT="${STUB_CTEST_COUNT:-12}"
if [[ "$*" == *" -N"* || "$*" == *"-N" ]]; then
  echo "Test project $(pwd)"
  echo "Total Tests: ${TEST_COUNT}"
  exit 0
fi
if [[ -f "pr301_invariant_a.txt" && -f "pr302_semantic_break.txt" ]]; then
  echo "FAIL: cross-PR semantic regression detected between pr301_invariant_a.txt and pr302_semantic_break.txt" >&2
  exit 1
fi
if [[ -f "pr400_always_verify_fail.txt" ]]; then
  echo "FAIL: --always-verify-merged-tree caught broken pr400_always_verify_fail.txt" >&2
  exit 1
fi
echo "100% tests passed, 0 tests failed out of ${TEST_COUNT}"
EOF
chmod +x "${STUB_BIN}/ctest"

# ---------------------------------------------------------------------------
# Dynamic stub `gh` backed by JSON state file (emits multi-line stderr hints on exit 0)
# ---------------------------------------------------------------------------
cat >"${STUB_BIN}/gh" <<EOF
#!/usr/bin/env bash
set -euo pipefail

LOG_FILE="\${STUB_GH_LOG:?}"
printf '%s\n' "\$*" >>"\$LOG_FILE"

if [[ "\${STUB_GH_FAIL:-0}" == "1" ]]; then
  echo "HTTP 503: simulated GitHub API outage in merge_train_test" >&2
  exit 1
fi

if [[ "\${STUB_GH_BAD_JSON:-0}" == "1" ]]; then
  echo "{not-valid-json"
  exit 0
fi

# Always emit realistic multi-line stderr hint noise on exit 0 to verify stderr isolation.
printf 'hint: gh wrapper notice line 1\nhint: stderr must never corrupt --json stdout\n' >&2

STATE_FILE="\${STUB_STATE_FILE:?}"
BARE_ORIGIN="${BARE_ORIGIN}"
WORK_REPO="${WORK_REPO}"

if [[ "\${1:-}" == "pr" && "\${2:-}" == "merge" ]]; then
  PR_NUM="\${3:-}"
  # Verify temp verification worktrees were already unmounted BEFORE merge_pr.sh ran gh pr merge!
  if git -C "\$WORK_REPO" worktree list --porcelain | grep -Fq "lexweir-merge-train-wt"; then
    echo "ERROR: Temporary merge-train verification worktree still mounted during gh pr merge!" >&2
    exit 99
  fi
  if [[ "\$*" == *"--admin"* ]]; then
    echo "ERROR: Forbidden --admin flag passed to gh pr merge!" >&2
    exit 98
  fi
  # Advance bare origin/main by actually merging PR head commit into refs/heads/main
  # (using a tiny temporary commit-tree / worktree so subsequent PRs see real combined files).
  python3 - "\$STATE_FILE" "\$PR_NUM" "\$BARE_ORIGIN" "\$WORK_REPO" <<'PY'
import json, os, shutil, subprocess, sys, tempfile

state_file, pr_num_s, bare_origin, work_repo = sys.argv[1:5]
pr_num = int(pr_num_s)

with open(state_file, "r", encoding="utf-8") as fh:
    state = json.load(fh)

target_pr = None
for pr in state.get("prs", []):
    if int(pr["number"]) == pr_num:
        target_pr = pr
        break

if target_pr is None:
    print(f"ERROR: PR #{pr_num} not found in stub state", file=sys.stderr)
    sys.exit(1)

if target_pr.get("state", "OPEN").upper() != "OPEN":
    print(f"ERROR: PR #{pr_num} is not OPEN", file=sys.stderr)
    sys.exit(1)

base_ref = target_pr.get("baseRefName", "main")
pr_sha = target_pr["headRefOid"]

tmp_merge = tempfile.mkdtemp(prefix="lexweir-stub-merge-")
try:
    subprocess.run(
        ["git", "clone", "-q", "-b", base_ref, bare_origin, tmp_merge],
        check=True,
    )
    subprocess.run(["git", "-C", tmp_merge, "config", "user.email", "stub@lexweir.local"], check=True)
    subprocess.run(["git", "-C", tmp_merge, "config", "user.name", "Stub GitHub"], check=True)
    subprocess.run(["git", "-C", tmp_merge, "fetch", "-q", "origin", f"refs/pull/{pr_num}/head"], check=True)
    subprocess.run(
        ["git", "-C", tmp_merge, "merge", "--no-edit", "--no-ff", "FETCH_HEAD"],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    subprocess.run(
        ["git", "-C", tmp_merge, "push", "-q", "origin", f"HEAD:refs/heads/{base_ref}"],
        check=True,
    )
finally:
    shutil.rmtree(tmp_merge, ignore_errors=True)

target_pr["state"] = "MERGED"

# Optional TOCTOU hook: mutate another PR's labels mid-flight when a specific PR merges.
hooks = state.get("on_merge_hooks", {})
hook = hooks.get(str(pr_num))
if isinstance(hook, dict):
    hook_target = int(hook["target_pr"])
    add_lbl = hook.get("add_label")
    for other in state.get("prs", []):
        if int(other["number"]) == hook_target and add_lbl:
            cur = [l["name"] for l in other.get("labels", [])]
            if add_lbl not in cur:
                other.setdefault("labels", []).append({"name": add_lbl})

with open(state_file, "w", encoding="utf-8") as fh:
    json.dump(state, fh, ensure_ascii=False, indent=2)
PY
  exit 0
fi

if [[ "\${1:-}" == "issue" && "\${2:-}" == "edit" ]]; then
  exit 0
fi

python3 - "\$STATE_FILE" "\$@" <<'PY'
import json, sys

state_file = sys.argv[1]
args = sys.argv[2:]

with open(state_file, "r", encoding="utf-8") as fh:
    state = json.load(fh)

if len(args) >= 2 and args[0] == "pr" and args[1] == "list":
    prs = [pr for pr in state.get("prs", []) if pr.get("state", "OPEN").upper() == "OPEN"]
    print(json.dumps(prs, ensure_ascii=False))
    sys.exit(0)

if len(args) >= 3 and args[0] == "pr" and args[1] == "view":
    num = int(args[2])
    for pr in state.get("prs", []):
        if int(pr["number"]) == num:
            print(json.dumps(pr, ensure_ascii=False))
            sys.exit(0)
    print(f"PR #{num} not found", file=sys.stderr)
    sys.exit(1)

if len(args) >= 3 and args[0] == "pr" and args[1] == "edit":
    num = int(args[2])
    add_labels = []
    remove_labels = []
    i = 3
    while i < len(args):
        if args[i] == "--add-label" and i + 1 < len(args):
            add_labels.append(args[i + 1])
            i += 2
        elif args[i] == "--remove-label" and i + 1 < len(args):
            remove_labels.append(args[i + 1])
            i += 2
        else:
            i += 1
    for pr in state.get("prs", []):
        if int(pr["number"]) == num:
            cur = [l["name"] for l in pr.get("labels", [])]
            for lbl in add_labels:
                if lbl not in cur:
                    cur.append(lbl)
            cur = [lbl for lbl in cur if lbl not in remove_labels]
            pr["labels"] = [{"name": lbl} for lbl in cur]
            with open(state_file, "w", encoding="utf-8") as fh:
                json.dump(state, fh, ensure_ascii=False, indent=2)
            sys.exit(0)
    print(f"PR #{num} not found for edit", file=sys.stderr)
    sys.exit(1)

if len(args) >= 3 and args[0] == "pr" and args[1] == "comment":
    num = int(args[2])
    body = ""
    i = 3
    while i < len(args):
        if args[i] == "--body-file" and i + 1 < len(args):
            with open(args[i + 1], "r", encoding="utf-8") as bfh:
                body = bfh.read()
            i += 2
        elif args[i] == "--body" and i + 1 < len(args):
            body = args[i + 1]
            i += 2
        else:
            i += 1
    for pr in state.get("prs", []):
        if int(pr["number"]) == num:
            pr.setdefault("comments", []).append({"body": body})
            with open(state_file, "w", encoding="utf-8") as fh:
                json.dump(state, fh, ensure_ascii=False, indent=2)
            sys.exit(0)
    print(f"PR #{num} not found for comment", file=sys.stderr)
    sys.exit(1)

print(f"unexpected gh invocation: {args}", file=sys.stderr)
sys.exit(1)
PY
EOF
chmod +x "${STUB_BIN}/gh"

# ---------------------------------------------------------------------------
# Initialize bare origin & working repo with realistic files + ablation stub
# ---------------------------------------------------------------------------
git init --bare "$BARE_ORIGIN" >/dev/null 2>&1
git init "$WORK_REPO" >/dev/null 2>&1
(
  cd "$WORK_REPO"
  git config user.email "test@lexweir.local"
  git config user.name "LexWeir Test"
  git remote add origin "$BARE_ORIGIN"
  mkdir -p scripts/agent tests/guards tests/net
  cp "$MERGE_TRAIN_SRC" scripts/agent/merge_train.sh
  cp "$MERGE_PR_SRC" scripts/agent/merge_pr.sh
  cp "$STOP_LINES_SRC" scripts/agent/stop_lines.json
  chmod +x scripts/agent/merge_train.sh scripts/agent/merge_pr.sh

  cat >AGENTS.md <<'EOF'
# Baseline AGENTS
EOF
  cat >shared.txt <<'EOF'
line=base
EOF
  cat >tests/net/CMakeLists.txt <<'EOF'
add_test(NAME lexweir.net.base COMMAND true)
EOF

  cat >tests/guards/ablation_verify.sh <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
# Drain stdin to verify FD-3 isolation inside merge_train.sh!
cat >/dev/null || true
if [[ -n "${STUB_ABLATION_SLEEP_READY:-}" ]]; then
  printf '%s\n' "$$" >"${STUB_ABLATION_SLEEP_PID:?}"
  touch "${STUB_ABLATION_SLEEP_READY}"
  exec sleep 30
fi
if [[ -f "pr203_independent.txt" ]]; then
  # Confirm merged-tree verification actually contains PR #201's merged file!
  if [[ ! -f "pr201_first.txt" ]]; then
    echo "ERROR: Merged tree for PR #203 is missing pr201_first.txt from newly advanced main!" >&2
    exit 1
  fi
  echo "PR203_SAW_PR201_IN_MERGED_TREE=1"
fi
if [[ -f "pr305_ablation_break.txt" ]]; then
  echo "FAIL: merged-tree ablation_verify.sh caught pr305_ablation_break.txt" >&2
  exit 1
fi
echo "stub ablation ok"
EOF
  chmod +x tests/guards/ablation_verify.sh

  git add .
  git commit -m "seed repo" >/dev/null 2>&1
  git branch -M main
  git push -u origin main >/dev/null 2>&1
)

SEED_MAIN_SHA="$(git -C "$WORK_REPO" rev-parse HEAD)"

# Helper: create a PR branch from a given base ref, commit file changes, push branch + refs/pull/<num>/head
make_pr_commit() {
  local pr_num="$1"
  local branch="$2"
  local base_sha="$3"
  local script_body="$4"
  (
    cd "$WORK_REPO"
    git checkout -q -b "$branch" "$base_sha"
    bash -c "$script_body"
    git add -A
    git commit -q -m "feat: PR #${pr_num}"
    git push -q origin "HEAD:refs/heads/${branch}"
    git push -q origin "HEAD:refs/pull/${pr_num}/head"
    git rev-parse HEAD
    git checkout -q main
  )
}

PASS_CI='[{"status":"COMPLETED","conclusion":"SUCCESS"},{"status":"COMPLETED","conclusion":"SUCCESS"}]'
PENDING_CI='[{"status":"COMPLETED","conclusion":"SUCCESS"},{"status":"IN_PROGRESS","conclusion":""}]'
FAIL_CI='[{"status":"COMPLETED","conclusion":"SUCCESS"},{"status":"COMPLETED","conclusion":"FAILURE"}]'
CANCELLED_CI='[{"status":"COMPLETED","conclusion":"SUCCESS"},{"status":"COMPLETED","conclusion":"CANCELLED"}]'

dual_comments_json() {
  local sha="$1"
  printf '[{"body":"<!-- lexweir-nightly-review: %s -->\\n<!-- lexweir-dual-review: %s -->\\n中文双审通过。"}]' "$sha" "$sha"
}

# ===========================================================================
# Case 1: Five-gate fail-closed admission suite (16 rejected PRs, 0 merges/mutations)
# ===========================================================================
SHA_116_REAL="$(make_pr_commit 116 feat/pr-116-drift "$SEED_MAIN_SHA" 'echo drifted >pr116.txt')"
SHA_116_STALE="$SEED_MAIN_SHA"

# Push PR #101..#115 refs pointing to SEED_MAIN_SHA (clean commits)
for n in 101 102 103 104 105 106 107 108 109 110 111 112 113 114 115; do
  git -C "$WORK_REPO" push -q origin "${SEED_MAIN_SHA}:refs/pull/${n}/head"
done

STATE1="${STATE_DIR}/case1.json"
python3 - "$STATE1" "$SEED_MAIN_SHA" "$SHA_116_STALE" <<'PY'
import json, sys

state_path, sha, sha_116_stale = sys.argv[1:4]
pass_ci = [
    {"status": "COMPLETED", "conclusion": "SUCCESS"},
    {"status": "COMPLETED", "conclusion": "SUCCESS"},
]
dual_ok = [
    {"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n中文双审通过。"}
]

def mk(num, title, labels, ci=None, comments=None, draft=False, state="OPEN", head_sha=None):
    return {
        "number": num,
        "title": title,
        "state": state,
        "isDraft": draft,
        "headRefOid": head_sha or sha,
        "headRefName": f"feat/pr-{num}",
        "baseRefName": "main",
        "labels": [{"name": l} for l in labels],
        "comments": dual_ok if comments is None else comments,
        "files": [{"path": f"file_{num}.txt"}],
        "statusCheckRollup": pass_ci if ci is None else ci,
        "mergeable": "MERGEABLE",
        "mergeStateStatus": "CLEAN",
    }

prs = [
    mk(101, "Draft PR, With Comma", ["auto-reviewed:low-risk"], draft=True),
    mk(102, "Missing low-risk label", ["enhancement"]),
    mk(103, "Has stop-line-hit", ["auto-reviewed:low-risk", "stop-line-hit"]),
    mk(104, "Has needs-human-review", ["auto-reviewed:low-risk", "needs-human-review"]),
    mk(105, "Has blocked:p0", ["auto-reviewed:low-risk", "blocked:p0"]),
    mk(106, "Has changes-requested", ["auto-reviewed:low-risk", "changes-requested"]),
    mk(107, "Has ready-for-manual-qa", ["auto-reviewed:low-risk", "ready-for-manual-qa"]),
    mk(108, "CI pending", ["auto-reviewed:low-risk"], ci=[{"status": "IN_PROGRESS", "conclusion": ""}]),
    mk(109, "CI fail", ["auto-reviewed:low-risk"], ci=[{"status": "COMPLETED", "conclusion": "FAILURE"}]),
    mk(110, "CI cancelled", ["auto-reviewed:low-risk"], ci=[{"status": "COMPLETED", "conclusion": "CANCELLED"}]),
    mk(111, "CI empty", ["auto-reviewed:low-risk"], ci=[]),
    mk(112, "Missing dual-review marker", ["auto-reviewed:low-risk"], comments=[{"body": f"<!-- lexweir-nightly-review: {sha} -->\n单审记录"}]),
    mk(113, "Missing nightly-review marker", ["auto-reviewed:low-risk"], comments=[{"body": f"<!-- lexweir-dual-review: {sha} -->\n缺主标记"}]),
    mk(114, "Stale SHA review markers", ["auto-reviewed:low-risk"], comments=[{"body": "<!-- lexweir-nightly-review: 1111111111111111111111111111111111111111 -->\n<!-- lexweir-dual-review: 1111111111111111111111111111111111111111 -->"}]),
    mk(115, "Fenced-only markers", ["auto-reviewed:low-risk"], comments=[{"body": f"```md\n<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n```"}]),
    mk(116, "Strict SHA drift", ["auto-reviewed:low-risk"], head_sha=sha_116_stale, comments=[{"body": f"<!-- lexweir-nightly-review: {sha_116_stale} -->\n<!-- lexweir-dual-review: {sha_116_stale} -->"}]),
]

with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG1="${LOG_DIR}/case1.gh.log"
: >"$GH_LOG1"
OUT1="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE1" STUB_GH_LOG="$GH_LOG1" \
    bash scripts/agent/merge_train.sh --lock-dir "${TMP_ROOT}/lock1"
)"
if ! grep -Fq "MERGED=0 DEMOTED_CONFLICT=0 DEMOTED_GUARD=0 DEMOTED_STOP_LINE=0 SKIPPED=16 MERGE_FAILED=0" <<<"$OUT1"; then
  echo "[FAIL] Case 1 expected all 16 invalid PRs skipped with 0 merges. Got:" >&2
  printf '%s\n' "$OUT1" >&2
  exit 1
fi
if ! grep -Fq "PR=#103 SHA=${SEED_MAIN_SHA} ACTION=SKIPPED REASON=forbidden_label:stop-line-hit" <<<"$OUT1" || \
   ! grep -Fq "PR=#112 SHA=${SEED_MAIN_SHA} ACTION=SKIPPED REASON=missing_dual_review_marker" <<<"$OUT1" || \
   ! grep -Fq "PR=#116 SHA=${SHA_116_STALE} ACTION=SKIPPED REASON=sha_mismatch" <<<"$OUT1"; then
  echo "[FAIL] Case 1 missing expected rejection reasons for #103/#112/#116. Got:" >&2
  printf '%s\n' "$OUT1" >&2
  exit 1
fi
if grep -Eq "^pr (merge|edit|comment) " "$GH_LOG1"; then
  echo "[FAIL] Case 1 performed remote mutations on skipped PRs! Calls:" >&2
  cat "$GH_LOG1" >&2
  exit 1
fi

# ===========================================================================
# Case 2: Gate 5 trusted Stop-Line re-evaluation (path_rules + patch_rules + safe test CMake)
# ===========================================================================
SHA_120="$(make_pr_commit 120 feat/pr-120-self-disable "$SEED_MAIN_SHA" 'echo "# tamper" >>AGENTS.md; echo "{\"schema_version\":1,\"path_rules\":[],\"patch_rules\":[]}" >scripts/agent/stop_lines.json')"
SHA_121="$(make_pr_commit 121 feat/pr-121-cmake-flag "$SEED_MAIN_SHA" 'echo "target_compile_options(lexweir_net_test PRIVATE -fno-sanitize=address)" >>tests/net/CMakeLists.txt')"
SHA_122="$(make_pr_commit 122 feat/pr-122-safe-test "$SEED_MAIN_SHA" 'echo "add_test(NAME lexweir.net.extra COMMAND true)" >>tests/net/CMakeLists.txt')"

STATE2="${STATE_DIR}/case2.json"
python3 - "$STATE2" "$SHA_120" "$SHA_121" "$SHA_122" <<'PY'
import json, sys

state_path, s120, s121, s122 = sys.argv[1:5]
pass_ci = [{"status": "COMPLETED", "conclusion": "SUCCESS"}]

def mk(num, branch, sha, files):
    return {
        "number": num,
        "title": f"PR #{num}",
        "state": "OPEN",
        "isDraft": False,
        "headRefOid": sha,
        "headRefName": branch,
        "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n通过"}],
        "files": [{"path": p} for p in files],
        "statusCheckRollup": pass_ci,
        "mergeable": "MERGEABLE",
        "mergeStateStatus": "CLEAN",
    }

prs = [
    # Deliberately omit files from gh JSON on #120 to verify git diff catches it even if gh files is stale/empty!
    mk(120, "feat/pr-120-self-disable", s120, []),
    mk(121, "feat/pr-121-cmake-flag", s121, ["tests/net/CMakeLists.txt"]),
    mk(122, "feat/pr-122-safe-test", s122, ["tests/net/CMakeLists.txt"]),
]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG2="${LOG_DIR}/case2.gh.log"
: >"$GH_LOG2"
OUT2="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE2" STUB_GH_LOG="$GH_LOG2" \
    bash scripts/agent/merge_train.sh --lock-dir "${TMP_ROOT}/lock2"
)"
if ! grep -Fq "MERGED=1 DEMOTED_CONFLICT=0 DEMOTED_GUARD=0 DEMOTED_STOP_LINE=2 SKIPPED=0 MERGE_FAILED=0" <<<"$OUT2"; then
  echo "[FAIL] Case 2 expected MERGED=1 DEMOTED_STOP_LINE=2. Got:" >&2
  printf '%s\n' "$OUT2" >&2
  exit 1
fi
python3 - "$STATE2" <<'PY'
import json, sys
with open(sys.argv[1], encoding="utf-8") as fh:
    st = json.load(fh)
by_num = {int(p["number"]): p for p in st["prs"]}
for num in (120, 121):
    pr = by_num[num]
    labels = {l["name"] for l in pr["labels"]}
    assert pr["state"] == "OPEN", f"PR #{num} should NOT be merged"
    assert "stop-line-hit" in labels and "needs-human-review" in labels, f"PR #{num} missing stop-line labels: {labels}"
    assert "auto-reviewed:low-risk" not in labels, f"PR #{num} kept auto-reviewed:low-risk"
    assert any("Stop-Line" in c["body"] and "严禁自动合入" in c["body"] for c in pr["comments"]), f"PR #{num} missing Chinese Stop-Line comment"
assert by_num[122]["state"] == "MERGED", "PR #122 routine add_test should have merged"
PY

# ===========================================================================
# Case 3: Serial 3-PR Merge Train (PR 201 & PR 202 conflict on shared.txt, PR 203 independent)
# ===========================================================================
BASE_CASE3="$(git -C "$WORK_REPO" rev-parse origin/main)"
# Also create a clean sibling worktree for PR #201 to verify merge_pr.sh full closure!
WT_201="${TMP_ROOT}/lexweir-issue-201"
git -C "$WORK_REPO" worktree add -q "$WT_201" -b feat/issue-201-first "$BASE_CASE3"
(
  cd "$WT_201"
  echo "line=from-pr-201" >shared.txt
  echo "pr201-marker" >pr201_first.txt
  git add shared.txt pr201_first.txt
  git commit -q -m "feat: PR #201"
  git push -q origin "HEAD:refs/heads/feat/issue-201-first"
  git push -q origin "HEAD:refs/pull/201/head"
)
SHA_201="$(git -C "$WT_201" rev-parse HEAD)"

SHA_202="$(make_pr_commit 202 feat/issue-202-conflict "$BASE_CASE3" 'echo "line=from-pr-202-conflict" >shared.txt')"
SHA_203="$(make_pr_commit 203 feat/issue-203-indep "$BASE_CASE3" 'echo "pr203-indep" >pr203_independent.txt')"

STATE3="${STATE_DIR}/case3.json"
python3 - "$STATE3" "$SHA_201" "$SHA_202" "$SHA_203" <<'PY'
import json, sys

state_path, s201, s202, s203 = sys.argv[1:5]
pass_ci = [{"status": "COMPLETED", "conclusion": "SUCCESS"}]

def mk(num, branch, sha, files):
    return {
        "number": num,
        "title": f"Serial PR #{num}",
        "state": "OPEN",
        "isDraft": False,
        "headRefOid": sha,
        "headRefName": branch,
        "baseRefName": "main",
        "body": f"Closes #{num}",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n双审通过"}],
        "files": [{"path": p} for p in files],
        "statusCheckRollup": pass_ci,
        "mergeable": "MERGEABLE",
        "mergeStateStatus": "CLEAN",
    }

prs = [
    # Deliberately out of order in JSON to verify ascending PR number sorting!
    mk(203, "feat/issue-203-indep", s203, ["pr203_independent.txt"]),
    mk(201, "feat/issue-201-first", s201, ["shared.txt", "pr201_first.txt"]),
    mk(202, "feat/issue-202-conflict", s202, ["shared.txt"]),
]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG3="${LOG_DIR}/case3.gh.log"
: >"$GH_LOG3"
OUT3="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE3" STUB_GH_LOG="$GH_LOG3" \
    bash scripts/agent/merge_train.sh --lock-dir "${TMP_ROOT}/lock3"
)"
if ! grep -Fq "MERGED=2 DEMOTED_CONFLICT=1" <<<"$OUT3"; then
  echo "[FAIL] Case 3 expected MERGED=2 DEMOTED_CONFLICT=1. Got:" >&2
  printf '%s\n' "$OUT3" >&2
  exit 1
fi
if [[ -e "$WT_201" ]]; then
  echo "[FAIL] Case 3 merge_pr.sh did not clean up sibling worktree ${WT_201}!" >&2
  exit 1
fi
python3 - "$STATE3" <<'PY'
import json, sys
with open(sys.argv[1], encoding="utf-8") as fh:
    st = json.load(fh)
by_num = {int(p["number"]): p for p in st["prs"]}
assert by_num[201]["state"] == "MERGED", "PR #201 must merge"
assert by_num[202]["state"] == "OPEN", "Conflicting PR #202 must NOT merge"
assert by_num[203]["state"] == "MERGED", "Conflict-free PR #203 must continue and merge"

lbls_202 = {l["name"] for l in by_num[202]["labels"]}
assert "changes-requested" in lbls_202, f"PR #202 missing changes-requested: {lbls_202}"
assert "auto-reviewed:low-risk" not in lbls_202, f"PR #202 retained auto-reviewed:low-risk: {lbls_202}"
assert any(
    "合并冲突" in c["body"] and "shared.txt" in c["body"] and "rebase" in c["body"].lower()
    for c in by_num[202]["comments"]
), f"PR #202 missing Chinese conflict comment with shared.txt: {by_num[202]['comments']}"
PY
# Verify origin/main now contains BOTH pr201_first.txt and pr203_independent.txt!
git -C "$WORK_REPO" fetch -q origin main
if ! git -C "$WORK_REPO" cat-file -e origin/main:pr201_first.txt || \
   ! git -C "$WORK_REPO" cat-file -e origin/main:pr203_independent.txt; then
  echo "[FAIL] Case 3 origin/main missing pr201_first.txt or pr203_independent.txt after serial merge!" >&2
  exit 1
fi

# ===========================================================================
# Case 4a: Semantic regression caught by merged-tree secondary verification (DEMOTED_GUARD=1)
# ===========================================================================
BASE_CASE4="$(git -C "$WORK_REPO" rev-parse origin/main)"
SHA_301="$(make_pr_commit 301 feat/pr-301-inv-a "$BASE_CASE4" 'echo a >pr301_invariant_a.txt')"
SHA_302="$(make_pr_commit 302 feat/pr-302-break "$BASE_CASE4" 'echo b >pr302_semantic_break.txt')"
SHA_303="$(make_pr_commit 303 feat/pr-303-ok "$BASE_CASE4" 'echo c >pr303_ok.txt')"

STATE4A="${STATE_DIR}/case4a.json"
python3 - "$STATE4A" "$SHA_301" "$SHA_302" "$SHA_303" <<'PY'
import json, sys
state_path, s301, s302, s303 = sys.argv[1:5]
pass_ci = [{"status": "COMPLETED", "conclusion": "SUCCESS"}]
def mk(num, branch, sha, path):
    return {
        "number": num, "title": f"PR #{num}", "state": "OPEN", "isDraft": False,
        "headRefOid": sha, "headRefName": branch, "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n通过"}],
        "files": [{"path": path}], "statusCheckRollup": pass_ci,
        "mergeable": "MERGEABLE", "mergeStateStatus": "CLEAN",
    }
prs = [
    mk(301, "feat/pr-301-inv-a", s301, "pr301_invariant_a.txt"),
    mk(302, "feat/pr-302-break", s302, "pr302_semantic_break.txt"),
    mk(303, "feat/pr-303-ok", s303, "pr303_ok.txt"),
]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG4A="${LOG_DIR}/case4a.gh.log"
: >"$GH_LOG4A"
OUT4A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE4A" STUB_GH_LOG="$GH_LOG4A" \
    bash scripts/agent/merge_train.sh --lock-dir "${TMP_ROOT}/lock4a"
)"
if ! grep -Fq "MERGED=2 DEMOTED_CONFLICT=0 DEMOTED_GUARD=1" <<<"$OUT4A"; then
  echo "[FAIL] Case 4a expected MERGED=2 DEMOTED_CONFLICT=0 DEMOTED_GUARD=1. Got:" >&2
  printf '%s\n' "$OUT4A" >&2
  exit 1
fi
python3 - "$STATE4A" <<'PY'
import json, sys
with open(sys.argv[1], encoding="utf-8") as fh:
    st = json.load(fh)
by_num = {int(p["number"]): p for p in st["prs"]}
assert by_num[301]["state"] == "MERGED"
assert by_num[302]["state"] == "OPEN"
assert by_num[303]["state"] == "MERGED"
lbls = {l["name"] for l in by_num[302]["labels"]}
assert "changes-requested" in lbls and "auto-reviewed:low-risk" not in lbls
assert any("合并树二次快检失败" in c["body"] and "cross-PR semantic regression" in c["body"] for c in by_num[302]["comments"])
PY

# ===========================================================================
# Case 4b: --min-tests floor fails closed during merged-tree verification (DEMOTED_GUARD=1)
# ===========================================================================
BASE_CASE4B="$(git -C "$WORK_REPO" rev-parse origin/main)"
SHA_304="$(make_pr_commit 304 feat/pr-304-min-tests "$BASE_CASE4B" 'echo d >pr304_min_tests.txt')"
STATE4B="${STATE_DIR}/case4b.json"
python3 - "$STATE4B" "$SHA_304" <<'PY'
import json, sys
state_path, s304 = sys.argv[1:3]
prs = [{
    "number": 304, "title": "PR #304", "state": "OPEN", "isDraft": False,
    "headRefOid": s304, "headRefName": "feat/pr-304-min-tests", "baseRefName": "main",
    "labels": [{"name": "auto-reviewed:low-risk"}],
    "comments": [{"body": f"<!-- lexweir-nightly-review: {s304} -->\n<!-- lexweir-dual-review: {s304} -->\n通过"}],
    "files": [{"path": "pr304_min_tests.txt"}],
    "statusCheckRollup": [{"status": "COMPLETED", "conclusion": "SUCCESS"}],
    "mergeable": "MERGEABLE", "mergeStateStatus": "CLEAN",
}]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG4B="${LOG_DIR}/case4b.gh.log"
: >"$GH_LOG4B"
OUT4B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE4B" STUB_GH_LOG="$GH_LOG4B" STUB_CTEST_COUNT=3 \
    bash scripts/agent/merge_train.sh --always-verify-merged-tree --min-tests 12 --lock-dir "${TMP_ROOT}/lock4b"
)"
if ! grep -Fq "MERGED=0 DEMOTED_CONFLICT=0 DEMOTED_GUARD=1" <<<"$OUT4B" || \
   ! grep -Fq "CTEST_RC=97" <<<"$OUT4B"; then
  echo "[FAIL] Case 4b expected CTEST_RC=97 and DEMOTED_GUARD=1 on --min-tests violation. Got:" >&2
  printf '%s\n' "$OUT4B" >&2
  exit 1
fi

# Case 4c: ablation_verify.sh failure during merged-tree verification demotes with DEMOTED_GUARD=1
SHA_305="$(make_pr_commit 305 feat/pr-305-ablation "$BASE_CASE4B" 'echo e >pr305_ablation_break.txt')"
STATE4C="${STATE_DIR}/case4c.json"
python3 - "$STATE4C" "$SHA_305" <<'PY'
import json, sys
state_path, s305 = sys.argv[1:3]
prs = [{
    "number": 305, "title": "PR #305", "state": "OPEN", "isDraft": False,
    "headRefOid": s305, "headRefName": "feat/pr-305-ablation", "baseRefName": "main",
    "labels": [{"name": "auto-reviewed:low-risk"}],
    "comments": [{"body": f"<!-- lexweir-nightly-review: {s305} -->\n<!-- lexweir-dual-review: {s305} -->\n通过"}],
    "files": [{"path": "pr305_ablation_break.txt"}],
    "statusCheckRollup": [{"status": "COMPLETED", "conclusion": "SUCCESS"}],
    "mergeable": "MERGEABLE", "mergeStateStatus": "CLEAN",
}]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

GH_LOG4C="${LOG_DIR}/case4c.gh.log"
: >"$GH_LOG4C"
OUT4C="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE4C" STUB_GH_LOG="$GH_LOG4C" \
    bash scripts/agent/merge_train.sh --always-verify-merged-tree --lock-dir "${TMP_ROOT}/lock4c"
)"
if ! grep -Fq "MERGED=0 DEMOTED_CONFLICT=0 DEMOTED_GUARD=1" <<<"$OUT4C" || \
   ! grep -Fq "ABLATION_RC=1" <<<"$OUT4C"; then
  echo "[FAIL] Case 4c expected ABLATION_RC=1 and DEMOTED_GUARD=1 on ablation_verify.sh failure. Got:" >&2
  printf '%s\n' "$OUT4C" >&2
  exit 1
fi

# ===========================================================================
# Case 5: --always-verify-merged-tree, --pr, --max-merges 1, & mid-flight TOCTOU defense
# ===========================================================================
BASE_CASE5="$(git -C "$WORK_REPO" rev-parse origin/main)"
SHA_400="$(make_pr_commit 400 feat/pr-400-always "$BASE_CASE5" 'echo x >pr400_always_verify_fail.txt')"
SHA_401="$(make_pr_commit 401 feat/pr-401-ok "$BASE_CASE5" 'echo y >pr401_ok.txt')"
SHA_402="$(make_pr_commit 402 feat/pr-402-toctou "$BASE_CASE5" 'echo z >pr402_toctou.txt')"
SHA_403="$(make_pr_commit 403 feat/pr-403-maxcap "$BASE_CASE5" 'echo w >pr403_maxcap.txt')"

STATE5="${STATE_DIR}/case5.json"
python3 - "$STATE5" "$SHA_400" "$SHA_401" "$SHA_402" "$SHA_403" <<'PY'
import json, sys
state_path, s400, s401, s402, s403 = sys.argv[1:6]
pass_ci = [{"status": "COMPLETED", "conclusion": "SUCCESS"}]
def mk(num, branch, sha, path):
    return {
        "number": num, "title": f"PR #{num}", "state": "OPEN", "isDraft": False,
        "headRefOid": sha, "headRefName": branch, "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n通过"}],
        "files": [{"path": path}], "statusCheckRollup": pass_ci,
        "mergeable": "MERGEABLE", "mergeStateStatus": "CLEAN",
    }
data = {
    "prs": [
        mk(400, "feat/pr-400-always", s400, "pr400_always_verify_fail.txt"),
        mk(401, "feat/pr-401-ok", s401, "pr401_ok.txt"),
        mk(402, "feat/pr-402-toctou", s402, "pr402_toctou.txt"),
        mk(403, "feat/pr-403-maxcap", s403, "pr403_maxcap.txt"),
    ],
    # When PR #401 merges, simulate a Maintainer adding `needs-human-review` to PR #402 mid-flight!
    "on_merge_hooks": {
        "401": {"target_pr": 402, "add_label": "needs-human-review"}
    },
}
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump(data, fh, ensure_ascii=False, indent=2)
PY

# 5a: --pr 400 --always-verify-merged-tree demotes PR #400 on first candidate without touching #401-#403
GH_LOG5A="${LOG_DIR}/case5a.gh.log"
: >"$GH_LOG5A"
OUT5A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE5" STUB_GH_LOG="$GH_LOG5A" \
    bash scripts/agent/merge_train.sh --pr 400 --always-verify-merged-tree --lock-dir "${TMP_ROOT}/lock5a"
)"
if ! grep -Fq "MERGED=0 DEMOTED_CONFLICT=0 DEMOTED_GUARD=1" <<<"$OUT5A"; then
  echo "[FAIL] Case 5a expected --pr 400 --always-verify-merged-tree to demote #400. Got:" >&2
  printf '%s\n' "$OUT5A" >&2
  exit 1
fi

# 5b: --max-merges 1 merges #401 ONLY (skips already-demoted #400), stops before #402/#403
GH_LOG5B="${LOG_DIR}/case5b.gh.log"
: >"$GH_LOG5B"
OUT5B="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE5" STUB_GH_LOG="$GH_LOG5B" \
    bash scripts/agent/merge_train.sh --max-merges 1 --method rebase --lock-dir "${TMP_ROOT}/lock5b"
)"
if ! grep -Fq "MERGED=1 DEMOTED_CONFLICT=0 DEMOTED_GUARD=0" <<<"$OUT5B" || \
   ! grep -Fq "pr merge 401 --rebase --match-head-commit ${SHA_401}" "$GH_LOG5B"; then
  echo "[FAIL] Case 5b expected --max-merges 1 --method rebase to merge exactly PR #401 via --rebase. Got:" >&2
  printf '%s\n' "$OUT5B" >&2
  cat "$GH_LOG5B" >&2
  exit 1
fi

# 5c: Re-run train on remaining PRs -> #402 was tagged needs-human-review mid-flight, so ONLY #403 merges!
# Also verify live TOCTOU directly in a single train run with 404 (merges) -> hooks 405 (adds needs-human-review) -> 405 skipped -> 406 merges!
BASE_CASE5C="$(git -C "$WORK_REPO" rev-parse origin/main)"
SHA_404="$(make_pr_commit 404 feat/pr-404-t1 "$BASE_CASE5C" 'echo t1 >pr404.txt')"
SHA_405="$(make_pr_commit 405 feat/pr-405-t2 "$BASE_CASE5C" 'echo t2 >pr405.txt')"
SHA_406="$(make_pr_commit 406 feat/pr-406-t3 "$BASE_CASE5C" 'echo t3 >pr406.txt')"
STATE5C="${STATE_DIR}/case5c.json"
python3 - "$STATE5C" "$SHA_404" "$SHA_405" "$SHA_406" <<'PY'
import json, sys
state_path, s404, s405, s406 = sys.argv[1:5]
pass_ci = [{"status": "COMPLETED", "conclusion": "SUCCESS"}]
def mk(num, branch, sha, path):
    return {
        "number": num, "title": f"PR #{num}", "state": "OPEN", "isDraft": False,
        "headRefOid": sha, "headRefName": branch, "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {sha} -->\n<!-- lexweir-dual-review: {sha} -->\n通过"}],
        "files": [{"path": path}], "statusCheckRollup": pass_ci,
        "mergeable": "MERGEABLE", "mergeStateStatus": "CLEAN",
    }
data = {
    "prs": [
        mk(404, "feat/pr-404-t1", s404, "pr404.txt"),
        mk(405, "feat/pr-405-t2", s405, "pr405.txt"),
        mk(406, "feat/pr-406-t3", s406, "pr406.txt"),
    ],
    "on_merge_hooks": {
        "404": {"target_pr": 405, "add_label": "needs-human-review"}
    },
}
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump(data, fh, ensure_ascii=False, indent=2)
PY

GH_LOG5C="${LOG_DIR}/case5c.gh.log"
: >"$GH_LOG5C"
OUT5C="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE5C" STUB_GH_LOG="$GH_LOG5C" \
    bash scripts/agent/merge_train.sh --lock-dir "${TMP_ROOT}/lock5c"
)"
if ! grep -Fq "PR=#405 SHA=${SHA_405} ACTION=SKIPPED REASON=live_recheck:forbidden_label:needs-human-review" <<<"$OUT5C" || \
   ! grep -Fq "MERGED=2 DEMOTED_CONFLICT=0 DEMOTED_GUARD=0 DEMOTED_STOP_LINE=0 SKIPPED=1 MERGE_FAILED=0" <<<"$OUT5C"; then
  echo "[FAIL] Case 5c mid-flight TOCTOU live recheck did not skip #405 and merge #404/#406. Got:" >&2
  printf '%s\n' "$OUT5C" >&2
  exit 1
fi

# ===========================================================================
# Case 6: --dry-run (zero lock / zero remote / zero local git state changes)
# ===========================================================================
DRY_LOCK="${TMP_ROOT}/preexisting-dry.lock"
mkdir -p "$DRY_LOCK"
echo "99999" >"${DRY_LOCK}/pid"

BASE_CASE6="$(git -C "$WORK_REPO" rev-parse origin/main)"
SHA_501="$(make_pr_commit 501 feat/pr-501-dry "$BASE_CASE6" 'echo dry >pr501.txt')"
STATE6="${STATE_DIR}/case6.json"
python3 - "$STATE6" "$SHA_501" <<'PY'
import json, sys
state_path, s501 = sys.argv[1:3]
prs = [
    {
        "number": 500, "title": "Skip stop-line", "state": "OPEN", "isDraft": False,
        "headRefOid": s501, "headRefName": "feat/pr-500", "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}, {"name": "stop-line-hit"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {s501} -->\n<!-- lexweir-dual-review: {s501} -->"}],
        "files": [{"path": "AGENTS.md"}],
        "statusCheckRollup": [{"status": "COMPLETED", "conclusion": "SUCCESS"}],
    },
    {
        "number": 501, "title": "Ready candidate", "state": "OPEN", "isDraft": False,
        "headRefOid": s501, "headRefName": "feat/pr-501-dry", "baseRefName": "main",
        "labels": [{"name": "auto-reviewed:low-risk"}],
        "comments": [{"body": f"<!-- lexweir-nightly-review: {s501} -->\n<!-- lexweir-dual-review: {s501} -->"}],
        "files": [{"path": "pr501.txt"}],
        "statusCheckRollup": [{"status": "COMPLETED", "conclusion": "SUCCESS"}],
    },
]
with open(state_path, "w", encoding="utf-8") as fh:
    json.dump({"prs": prs}, fh, ensure_ascii=False, indent=2)
PY

BEFORE_REFS="$(git -C "$WORK_REPO" show-ref)"
BEFORE_WT="$(git -C "$WORK_REPO" worktree list --porcelain)"
GH_LOG6="${LOG_DIR}/case6.gh.log"
: >"$GH_LOG6"
OUT6="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG6" \
    bash scripts/agent/merge_train.sh --dry-run --lock-dir "$DRY_LOCK"
)"
AFTER_REFS="$(git -C "$WORK_REPO" show-ref)"
AFTER_WT="$(git -C "$WORK_REPO" worktree list --porcelain)"

if ! grep -Fqx "DRY_RUN=1" <<<"$OUT6" || \
   ! grep -Fqx "PLANNED_MERGES=501" <<<"$OUT6" || \
   ! grep -Fqx "PLANNED_COUNT=1 SKIPPED=1" <<<"$OUT6"; then
  echo "[FAIL] Case 6 --dry-run unexpected output:" >&2
  printf '%s\n' "$OUT6" >&2
  exit 1
fi
if [[ ! -f "${DRY_LOCK}/pid" || "$(cat "${DRY_LOCK}/pid")" != "99999" ]]; then
  echo "[FAIL] Case 6 --dry-run disturbed pre-existing lock directory!" >&2
  exit 1
fi
if grep -Eq "^pr (merge|edit|comment) " "$GH_LOG6"; then
  echo "[FAIL] Case 6 --dry-run executed remote mutations!" >&2
  cat "$GH_LOG6" >&2
  exit 1
fi
if [[ "$BEFORE_REFS" != "$AFTER_REFS" || "$BEFORE_WT" != "$AFTER_WT" ]]; then
  echo "[FAIL] Case 6 --dry-run mutated local git refs or worktrees!" >&2
  exit 1
fi

# ===========================================================================
# Case 7a: --lock-dir concurrency contention returns exit 5 without harming holder lock
# ===========================================================================
ACTIVE_LOCK="${TMP_ROOT}/active-train.lock"
mkdir -p "$ACTIVE_LOCK"
echo "54321" >"${ACTIVE_LOCK}/pid"
GH_LOG7A="${LOG_DIR}/case7a.gh.log"
: >"$GH_LOG7A"

set +e
OUT7A="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG7A" \
    bash scripts/agent/merge_train.sh --lock-dir "$ACTIVE_LOCK" 2>&1
)"
RC7A=$?
set -e
if [[ "$RC7A" -ne 5 ]]; then
  echo "[FAIL] Case 7a expected exit 5 on --lock-dir contention, got rc=${RC7A} out=${OUT7A}" >&2
  exit 1
fi
if [[ ! -f "${ACTIVE_LOCK}/pid" || "$(cat "${ACTIVE_LOCK}/pid")" != "54321" ]]; then
  echo "[FAIL] Case 7a damaged or removed active holder's lock file!" >&2
  exit 1
fi
if [[ -s "$GH_LOG7A" ]]; then
  echo "[FAIL] Case 7a invoked gh despite active lock contention!" >&2
  cat "$GH_LOG7A" >&2
  exit 1
fi

# ===========================================================================
# Case 7b: SIGTERM during active merged-tree verification cleans lock, temp worktree & child (exit 143)
# ===========================================================================
TERM_LOCK="${TMP_ROOT}/sigterm-train.lock"
SLEEP_READY="${TMP_ROOT}/sigterm-ablation.ready"
SLEEP_PID_FILE="${TMP_ROOT}/sigterm-ablation.pid"
GH_LOG7B="${LOG_DIR}/case7b.gh.log"
: >"$GH_LOG7B"

(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG7B" \
  STUB_ABLATION_SLEEP_READY="$SLEEP_READY" STUB_ABLATION_SLEEP_PID="$SLEEP_PID_FILE" \
    exec bash scripts/agent/merge_train.sh --pr 501 --always-verify-merged-tree --lock-dir "$TERM_LOCK"
) >"${LOG_DIR}/case7b.out" 2>&1 &
ACTIVE_TERM_PID=$!

WAITED=0
while [[ ! -f "$SLEEP_READY" || ! -d "$TERM_LOCK" ]]; do
  if ! kill -0 "$ACTIVE_TERM_PID" 2>/dev/null; then
    echo "[FAIL] Case 7b merge_train exited early before sleep stub started. Output:" >&2
    cat "${LOG_DIR}/case7b.out" >&2
    exit 1
  fi
  if [[ "$WAITED" -ge 120 ]]; then
    echo "[FAIL] Case 7b timed out waiting for temp worktree & lock creation." >&2
    exit 1
  fi
  sleep 0.05
  WAITED=$((WAITED + 1))
done

kill -TERM "$ACTIVE_TERM_PID"
set +e
wait "$ACTIVE_TERM_PID"
RC7B=$?
set -e
ACTIVE_TERM_PID=""

if [[ "$RC7B" -ne 143 ]]; then
  echo "[FAIL] Case 7b expected exit 143 on SIGTERM, got rc=${RC7B}. Output:" >&2
  cat "${LOG_DIR}/case7b.out" >&2
  exit 1
fi
if [[ -e "$TERM_LOCK" ]]; then
  echo "[FAIL] Case 7b left lock dir behind after SIGTERM: ${TERM_LOCK}" >&2
  exit 1
fi
if git -C "$WORK_REPO" worktree list --porcelain | grep -Fq "lexweir-merge-train-wt"; then
  echo "[FAIL] Case 7b left temporary verification worktree behind after SIGTERM!" >&2
  git -C "$WORK_REPO" worktree list --porcelain >&2
  exit 1
fi
CHILD_PID="$(cat "$SLEEP_PID_FILE" 2>/dev/null || true)"
if [[ -z "$CHILD_PID" ]] || kill -0 "$CHILD_PID" 2>/dev/null; then
  echo "[FAIL] Case 7b left active child process (${CHILD_PID}) alive after SIGTERM!" >&2
  exit 1
fi

# ===========================================================================
# Case 7c: Fail-closed gh API error & malformed JSON return exit 3 with stderr diagnostic
# ===========================================================================
GH_LOG7C="${LOG_DIR}/case7c.gh.log"
: >"$GH_LOG7C"
LOCK7C="${TMP_ROOT}/lock7c"
set +e
OUT7C="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG7C" STUB_GH_FAIL=1 \
    bash scripts/agent/merge_train.sh --lock-dir "$LOCK7C" 2>&1
)"
RC7C=$?
set -e
if [[ "$RC7C" -ne 3 ]] || ! grep -Fq "simulated GitHub API outage in merge_train_test" <<<"$OUT7C"; then
  echo "[FAIL] Case 7c expected exit 3 with captured stderr diagnostic on gh API failure. rc=${RC7C} out=${OUT7C}" >&2
  exit 1
fi
if [[ -e "$LOCK7C" ]]; then
  echo "[FAIL] Case 7c leaked lock dir on exit 3!" >&2
  exit 1
fi

set +e
OUT7D="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG7C" STUB_GH_BAD_JSON=1 \
    bash scripts/agent/merge_train.sh --dry-run 2>&1
)"
RC7D=$?
set -e
if [[ "$RC7D" -ne 3 ]] || ! grep -Fq "Invalid JSON" <<<"$OUT7D"; then
  echo "[FAIL] Case 7d expected exit 3 on malformed JSON. rc=${RC7D} out=${OUT7D}" >&2
  exit 1
fi

# Case 7e: Empty --pr "" must fail closed with exit 2 (never fall back to scanning all PRs)
set +e
OUT7E="$(
  cd "$WORK_REPO" &&
  PATH="${STUB_BIN}:${PATH}" STUB_STATE_FILE="$STATE6" STUB_GH_LOG="$GH_LOG7C" \
    bash scripts/agent/merge_train.sh --pr "" --dry-run 2>&1
)"
RC7E=$?
set -e
if [[ "$RC7E" -ne 2 ]]; then
  echo "[FAIL] Case 7e expected exit 2 on empty --pr '', got rc=${RC7E} out=${OUT7E}" >&2
  exit 1
fi

echo "[PASS] merge_train_test.sh verified 5-gate fail-closed admission (stop-line-hit/dual-review/SHA-drift/CI/fenced markers), trusted Stop-Line path+patch re-evaluation, 3-PR serial merge train with conflict demotion (MERGED=2 DEMOTED_CONFLICT=1), merged-tree semantic/min-tests guard demotion (DEMOTED_GUARD=1), mid-flight TOCTOU defense, --always-verify-merged-tree/--pr/--max-merges/--dry-run, --lock-dir contention (exit 5), SIGTERM cleanup (exit 143), and fail-closed gh API/JSON error isolation (exit 3)."
