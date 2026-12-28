#!/usr/bin/env bash
set -euo pipefail

# Nightly read-only PR preparation & deterministic guard verification.
# Usage:
#   bash scripts/agent/review_prep.sh [--pr <num>] [--force] [--out-dir <dir>] [--min-tests <n>]

TARGET_PR=""
FORCE=0
OUT_DIR="/tmp/lexweir-review-reports"
MIN_TESTS=12

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pr)
      TARGET_PR="${2:-}"
      shift 2
      ;;
    --force)
      FORCE=1
      shift
      ;;
    --out-dir)
      OUT_DIR="${2:-}"
      shift 2
      ;;
    --min-tests)
      MIN_TESTS="${2:-}"
      shift 2
      ;;
    -h|--help)
      echo "Usage: $0 [--pr <num>] [--force] [--out-dir <dir>] [--min-tests <n>]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [[ ! "$MIN_TESTS" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --min-tests must be a non-negative integer (got: $MIN_TESTS)" >&2
  exit 2
fi

for cmd in gh git python3 cmake ctest; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

REPO_ROOT="$(git rev-parse --show-toplevel)"
STOP_LINES_FILE="${REPO_ROOT}/scripts/agent/stop_lines.json"
if [[ ! -r "$STOP_LINES_FILE" ]]; then
  echo "ERROR: Trusted Stop-Line config not found or unreadable: $STOP_LINES_FILE" >&2
  exit 1
fi

cd "$REPO_ROOT"
mkdir -p "$OUT_DIR"

ACTIVE_WT=""
PENDING_FILES_JSON="${OUT_DIR}/.pending-files-$$.json"
cleanup_wt() {
  if [[ -n "$ACTIVE_WT" && -d "$ACTIVE_WT" ]]; then
    git -C "$REPO_ROOT" worktree remove --force "$ACTIVE_WT" >/dev/null 2>&1 || rm -rf "$ACTIVE_WT"
    ACTIVE_WT=""
  fi
}
cleanup_all() {
  cleanup_wt
  rm -f "$PENDING_FILES_JSON"
}
trap cleanup_all EXIT

if [[ -n "$TARGET_PR" ]]; then
  PRS_JSON="$(gh pr view "$TARGET_PR" --json number,title,isDraft,headRefOid,headRefName,baseRefName,comments,files | python3 -c 'import json,sys; print(json.dumps([json.load(sys.stdin)]))')"
else
  PRS_JSON="$(gh pr list --state open --limit 50 --json number,title,isDraft,headRefOid,headRefName,baseRefName,comments,files)"
fi

PENDING_LIST="$(PRS_JSON="$PRS_JSON" python3 - "$FORCE" "$PENDING_FILES_JSON" <<'PY'
import json, os, sys

force = sys.argv[1] == "1"
pending_files_path = sys.argv[2]
prs = json.loads(os.environ["PRS_JSON"])
sep = "\x1f"
files_by_pr = {}

for pr in sorted(prs, key=lambda x: int(x["number"])):
    if pr.get("isDraft"):
        continue
    num = int(pr["number"])
    sha = pr.get("headRefOid", "")
    base_ref = (pr.get("baseRefName") or "main").strip() or "main"
    marker = f"<!-- lexweir-nightly-review: {sha} -->"
    comments = pr.get("comments") or []
    already = any(marker in (c.get("body") or "") for c in comments)
    if already and not force:
        continue
    files = [f.get("path", "") for f in (pr.get("files") or []) if f.get("path")]
    files_by_pr[str(num)] = files
    title = (
        (pr.get("title") or "")
        .replace("\x1f", " ")
        .replace("\t", " ")
        .replace("\r", " ")
        .replace("\n", " ")
    )
    print(f"{num}{sep}{sha}{sep}{base_ref}{sep}{title}")

with open(pending_files_path, "w", encoding="utf-8") as f:
    json.dump(files_by_pr, f, ensure_ascii=False)
PY
)"

if [[ -z "$PENDING_LIST" ]]; then
  echo "PENDING_PRS=0"
  echo "No unreviewed open non-draft PRs found."
  exit 0
fi

COUNT=0
while IFS=$'\x1f' read -r -u 3 PR_NUM HEAD_SHA BASE_REF PR_TITLE; do
  [[ -z "$PR_NUM" ]] && continue
  COUNT=$((COUNT + 1))

  WT_DIR="/tmp/lexweir-review-wt-pr-${PR_NUM}-$$"
  ACTIVE_WT="$WT_DIR"
  git fetch origin "refs/heads/${BASE_REF}:refs/remotes/origin/${BASE_REF}" </dev/null >/dev/null 2>&1 || true
  git fetch origin "pull/${PR_NUM}/head" </dev/null >/dev/null 2>&1
  git worktree add --detach "$WT_DIR" FETCH_HEAD </dev/null >/dev/null 2>&1

  ABLATION_LOG="${OUT_DIR}/pr-${PR_NUM}-ablation.log"
  CTEST_LOG="${OUT_DIR}/pr-${PR_NUM}-ctest.log"
  SUMMARY_JSON="${OUT_DIR}/pr-${PR_NUM}-summary.json"
  CTEST_DISCOVERED=0

  set +e
  (cd "$WT_DIR" && bash tests/guards/ablation_verify.sh </dev/null) >"$ABLATION_LOG" 2>&1
  ABLATION_RC=$?

  (cd "$WT_DIR" && cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON </dev/null && cmake --build build-guards </dev/null) >"$CTEST_LOG" 2>&1
  CTEST_RC=$?
  if [[ "$CTEST_RC" -eq 0 ]]; then
    CTEST_LIST_OUT="$(cd "$WT_DIR" && ctest --test-dir build-guards -N </dev/null 2>&1)"
    CTEST_LIST_RC=$?
    printf '%s\n' "$CTEST_LIST_OUT" >>"$CTEST_LOG"
    if [[ "$CTEST_LIST_RC" -ne 0 ]]; then
      CTEST_RC=$CTEST_LIST_RC
    else
      PARSED_COUNT="$(printf '%s\n' "$CTEST_LIST_OUT" | awk '/Total Tests:/ {print $3}' | tail -n 1)"
      if [[ "$PARSED_COUNT" =~ ^[0-9]+$ ]]; then
        CTEST_DISCOVERED="$PARSED_COUNT"
      fi
      if [[ "$MIN_TESTS" -gt 0 && "$CTEST_DISCOVERED" -lt "$MIN_TESTS" ]]; then
        echo "ERROR: Expected at least ${MIN_TESTS} discovered CTest suites (fail-closed against silent dep-skip), got ${CTEST_DISCOVERED}." >>"$CTEST_LOG"
        CTEST_RC=97
      else
        (cd "$WT_DIR" && ctest --test-dir build-guards --output-on-failure </dev/null) >>"$CTEST_LOG" 2>&1
        CTEST_RC=$?
      fi
    fi
  fi
  set -e

  # Evaluate Stop-Line path + patch rules from trusted REPO_ROOT stop_lines.json
  # while WT_DIR is still mounted so patch_rules can inspect git diff.
  STOP_HITS_DISPLAY="$(python3 - "$STOP_LINES_FILE" "$PENDING_FILES_JSON" "$WT_DIR" "$BASE_REF" "$PR_NUM" "$HEAD_SHA" "$PR_TITLE" "$ABLATION_RC" "$CTEST_RC" "$CTEST_DISCOVERED" "$MIN_TESTS" "$ABLATION_LOG" "$CTEST_LOG" "$SUMMARY_JSON" </dev/null <<'PY'
import json, re, subprocess, sys

(
    stop_lines_file,
    pending_files_json,
    wt_dir,
    base_ref,
    num,
    sha,
    title,
    abl_rc,
    ctest_rc,
    ctest_discovered,
    min_tests,
    abl_log,
    ctest_log,
    out_path,
) = sys.argv[1:]

with open(stop_lines_file, encoding="utf-8") as f:
    cfg = json.load(f)
with open(pending_files_json, encoding="utf-8") as f:
    files_by_pr = json.load(f)

pr_files = files_by_pr.get(str(num), [])
path_rules = [(re.compile(r["pattern"]), r["reason"]) for r in cfg.get("path_rules", [])]
patch_rules = [
    (re.compile(r["file_pattern"]), re.compile(r["changed_line_pattern"]), r["reason"])
    for r in cfg.get("patch_rules", [])
]

hits = []
reasons = []

for path in pr_files:
    matched_path = False
    for pat, reason in path_rules:
        if pat.search(path):
            hits.append(path)
            reasons.append({"file": path, "reason": reason})
            matched_path = True
            break
    if matched_path:
        continue

    for file_pat, line_pat, reason in patch_rules:
        if not file_pat.search(path):
            continue
        diff_proc = subprocess.run(
            ["git", "-C", wt_dir, "diff", f"refs/remotes/origin/{base_ref}...HEAD", "--", path],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        )
        if diff_proc.returncode != 0:
            hits.append(path)
            reasons.append({"file": path, "reason": f"{reason} (base ref or diff unavailable, fail-closed)"})
            break
        hit_patch = False
        for line in diff_proc.stdout.splitlines():
            if line.startswith("+++") or line.startswith("---"):
                continue
            if not (line.startswith("+") or line.startswith("-")):
                continue
            if line_pat.search(line[1:]):
                hit_patch = True
                break
        if hit_patch:
            hits.append(path)
            reasons.append({"file": path, "reason": reason})
            break

summary = {
    "pr": int(num),
    "head_sha": sha,
    "title": title,
    "stop_line_hits": hits,
    "stop_line_reasons": reasons,
    "ablation_exit_code": int(abl_rc),
    "ctest_exit_code": int(ctest_rc),
    "ctest_discovered_count": int(ctest_discovered),
    "min_tests_required": int(min_tests),
    "ablation_log": abl_log,
    "ctest_log": ctest_log,
}
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(summary, f, ensure_ascii=False, indent=2)

print(",".join(hits) if hits else "none")
PY
)"

  cleanup_wt

  echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ABLATION_RC=${ABLATION_RC} CTEST_RC=${CTEST_RC} CTESTS=${CTEST_DISCOVERED} STOP_HITS=${STOP_HITS_DISPLAY} SUMMARY=${SUMMARY_JSON}"
done 3<<< "$PENDING_LIST"

echo "PENDING_PRS=${COUNT}"
