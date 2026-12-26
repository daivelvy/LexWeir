#!/usr/bin/env bash
set -euo pipefail

# Nightly read-only PR preparation & deterministic guard verification.
# Usage:
#   bash scripts/agent/review_prep.sh [--pr <num>] [--force] [--out-dir <dir>]

TARGET_PR=""
FORCE=0
OUT_DIR="/tmp/lexweir-review-reports"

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
    -h|--help)
      echo "Usage: $0 [--pr <num>] [--force] [--out-dir <dir>]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

for cmd in gh git python3 cmake ctest; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "ERROR: Required command not found: $cmd" >&2
    exit 1
  fi
done

REPO_ROOT="$(git rev-parse --show-toplevel)"
cd "$REPO_ROOT"
mkdir -p "$OUT_DIR"

ACTIVE_WT=""
cleanup() {
  if [[ -n "$ACTIVE_WT" && -d "$ACTIVE_WT" ]]; then
    git -C "$REPO_ROOT" worktree remove --force "$ACTIVE_WT" >/dev/null 2>&1 || rm -rf "$ACTIVE_WT"
    ACTIVE_WT=""
  fi
}
trap cleanup EXIT

if [[ -n "$TARGET_PR" ]]; then
  PRS_JSON="$(gh pr view "$TARGET_PR" --json number,title,isDraft,headRefOid,headRefName,comments,files | python3 -c 'import json,sys; print(json.dumps([json.load(sys.stdin)]))')"
else
  PRS_JSON="$(gh pr list --state open --limit 50 --json number,title,isDraft,headRefOid,headRefName,comments,files)"
fi

PENDING_LIST="$(PRS_JSON="$PRS_JSON" python3 - "$FORCE" <<'PY'
import json, os, re, sys

force = sys.argv[1] == "1"
prs = json.loads(os.environ["PRS_JSON"])
stop_patterns = [
    re.compile(r"^vcpkg\.json$"),
    re.compile(r"(^|/)CMakeLists\.txt$"),
    re.compile(r"^\.github/workflows/"),
    re.compile(r"^tests/guards/"),
    re.compile(r"^docs/rfcs/"),
    re.compile(r"^docs/code-standards\.md$"),
]
sep = "\x1f"

for pr in sorted(prs, key=lambda x: int(x["number"])):
    if pr.get("isDraft"):
        continue
    num = int(pr["number"])
    sha = pr.get("headRefOid", "")
    marker = f"<!-- lexweir-nightly-review: {sha} -->"
    comments = pr.get("comments") or []
    already = any(marker in (c.get("body") or "") for c in comments)
    if already and not force:
        continue
    files = [f.get("path", "") for f in (pr.get("files") or [])]
    hits = [p for p in files if any(pat.search(p) for pat in stop_patterns)]
    title = (
        (pr.get("title") or "")
        .replace("\x1f", " ")
        .replace("\t", " ")
        .replace("\r", " ")
        .replace("\n", " ")
    )
    print(f"{num}{sep}{sha}{sep}{','.join(hits)}{sep}{title}")
PY
)"

if [[ -z "$PENDING_LIST" ]]; then
  echo "PENDING_PRS=0"
  echo "No unreviewed open non-draft PRs found."
  exit 0
fi

COUNT=0
while IFS=$'\x1f' read -r -u 3 PR_NUM HEAD_SHA STOP_HITS PR_TITLE; do
  [[ -z "$PR_NUM" ]] && continue
  COUNT=$((COUNT + 1))

  WT_DIR="/tmp/lexweir-review-wt-pr-${PR_NUM}-$$"
  ACTIVE_WT="$WT_DIR"
  git fetch origin "pull/${PR_NUM}/head" </dev/null >/dev/null 2>&1
  git worktree add --detach "$WT_DIR" FETCH_HEAD </dev/null >/dev/null 2>&1

  ABLATION_LOG="${OUT_DIR}/pr-${PR_NUM}-ablation.log"
  CTEST_LOG="${OUT_DIR}/pr-${PR_NUM}-ctest.log"
  SUMMARY_JSON="${OUT_DIR}/pr-${PR_NUM}-summary.json"

  set +e
  (cd "$WT_DIR" && bash tests/guards/ablation_verify.sh </dev/null) >"$ABLATION_LOG" 2>&1
  ABLATION_RC=$?

  (cd "$WT_DIR" && cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON </dev/null && cmake --build build-guards </dev/null && ctest --test-dir build-guards --output-on-failure </dev/null) >"$CTEST_LOG" 2>&1
  CTEST_RC=$?
  set -e

  cleanup

  python3 - "$PR_NUM" "$HEAD_SHA" "$PR_TITLE" "$STOP_HITS" "$ABLATION_RC" "$CTEST_RC" "$ABLATION_LOG" "$CTEST_LOG" "$SUMMARY_JSON" <<'PY'
import json, sys

num, sha, title, stop_hits, abl_rc, ctest_rc, abl_log, ctest_log, out_path = sys.argv[1:]
summary = {
    "pr": int(num),
    "head_sha": sha,
    "title": title,
    "stop_line_hits": [x for x in stop_hits.split(",") if x],
    "ablation_exit_code": int(abl_rc),
    "ctest_exit_code": int(ctest_rc),
    "ablation_log": abl_log,
    "ctest_log": ctest_log,
}
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(summary, f, ensure_ascii=False, indent=2)
PY

  echo "PR=#${PR_NUM} SHA=${HEAD_SHA} ABLATION_RC=${ABLATION_RC} CTEST_RC=${CTEST_RC} STOP_HITS=${STOP_HITS:-none} SUMMARY=${SUMMARY_JSON}"
done 3<<< "$PENDING_LIST"

echo "PENDING_PRS=${COUNT}"
