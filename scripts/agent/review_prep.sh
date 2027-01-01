#!/usr/bin/env bash
set -euo pipefail

# Nightly read-only PR preparation & deterministic guard verification.
# Usage:
#   bash scripts/agent/review_prep.sh [--pr <num>] [--force] [--skip-pending-ci] [--no-auto-rerun] [--out-dir <dir>] [--min-tests <n>]

TARGET_PR=""
FORCE=0
SKIP_PENDING_CI=0
NO_AUTO_RERUN=0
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
    --skip-pending-ci)
      SKIP_PENDING_CI=1
      shift
      ;;
    --no-auto-rerun)
      NO_AUTO_RERUN=1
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
      echo "Usage: $0 [--pr <num>] [--force] [--skip-pending-ci] [--no-auto-rerun] [--out-dir <dir>] [--min-tests <n>]"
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
PENDING_META_JSON="${OUT_DIR}/.pending-meta-$$.json"
GH_ERR_FILE="$(mktemp /tmp/lexweir-review-prep-gh.err.XXXXXX)"
RERUN_COMMENT_FILE=""

cleanup_wt() {
  if [[ -n "$ACTIVE_WT" && -d "$ACTIVE_WT" ]]; then
    git -C "$REPO_ROOT" worktree remove --force "$ACTIVE_WT" >/dev/null 2>&1 || rm -rf "$ACTIVE_WT"
    ACTIVE_WT=""
  fi
}
cleanup_all() {
  cleanup_wt
  rm -f "$PENDING_META_JSON" "$GH_ERR_FILE" 2>/dev/null || true
  if [[ -n "$RERUN_COMMENT_FILE" ]]; then
    rm -f "$RERUN_COMMENT_FILE" 2>/dev/null || true
  fi
}
trap cleanup_all EXIT

# Strictly isolate gh stderr into $GH_ERR_FILE (never merge 2>&1 into JSON stdout).
GH_LAST_OUT=""
run_gh_json() {
  : >"$GH_ERR_FILE"
  if ! GH_LAST_OUT="$(gh "$@" </dev/null 2>"$GH_ERR_FILE")"; then
    local gh_err=""
    gh_err="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "ERROR: gh $* failed (fail-closed): ${gh_err:-$GH_LAST_OUT}" >&2
    return 3
  fi
  return 0
}

GH_PR_FIELDS="number,title,isDraft,headRefOid,headRefName,baseRefName,comments,files,mergeable,mergeStateStatus,statusCheckRollup"
if [[ -n "$TARGET_PR" ]]; then
  run_gh_json pr view "$TARGET_PR" --json "$GH_PR_FIELDS" || exit $?
  PRS_JSON="$(GH_VIEW_RAW="$GH_LAST_OUT" python3 - <<'PY'
import json, os, sys
try:
    obj = json.loads(os.environ["GH_VIEW_RAW"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr view (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)
if not isinstance(obj, dict):
    print("ERROR: Expected JSON object from gh pr view (fail-closed).", file=sys.stderr)
    sys.exit(3)
print(json.dumps([obj]))
PY
  )"
else
  run_gh_json pr list --state open --limit 50 --json "$GH_PR_FIELDS" || exit $?
  PRS_JSON="$GH_LAST_OUT"
fi

PENDING_LIST="$(PRS_JSON="$PRS_JSON" python3 - "$FORCE" "$SKIP_PENDING_CI" "$NO_AUTO_RERUN" "$PENDING_META_JSON" <<'PY'
import json, os, re, sys

force = sys.argv[1] == "1"
skip_pending_ci = sys.argv[2] == "1"
no_auto_rerun = sys.argv[3] == "1"
pending_meta_path = sys.argv[4]

try:
    prs = json.loads(os.environ["PRS_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr list (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(prs, list):
    print("ERROR: Expected JSON list of PRs (fail-closed).", file=sys.stderr)
    sys.exit(3)

sep = "\x1f"
meta_by_pr = {}
run_id_re = re.compile(r"/actions/runs/(\d+)")


def summarize_ci(rollup, comments, sha):
    items = rollup if isinstance(rollup, list) else []
    if not items:
        return "none", "no checks", []

    passed = 0
    failed = 0
    pending = 0
    cancelled = 0
    cancelled_run_ids = []
    seen_run_ids = set()
    pending_run_ids = set()

    for item in items:
        if not isinstance(item, dict):
            continue
        run_id = None
        for url_key in ("detailsUrl", "url", "targetUrl"):
            raw_url = item.get(url_key) or ""
            if isinstance(raw_url, str):
                m = run_id_re.search(raw_url)
                if m:
                    run_id = m.group(1)
                    break

        if "status" in item or "conclusion" in item:
            status = (item.get("status") or "").upper()
            conclusion = (item.get("conclusion") or "").upper()
            if status in ("IN_PROGRESS", "QUEUED", "PENDING", "WAITING", "REQUESTED") or (
                status != "COMPLETED" and not conclusion
            ):
                pending += 1
                if run_id:
                    pending_run_ids.add(run_id)
            elif conclusion in ("SUCCESS", "NEUTRAL", "SKIPPED"):
                passed += 1
            elif conclusion in ("CANCELLED", "TIMED_OUT"):
                cancelled += 1
                if run_id and run_id not in seen_run_ids:
                    seen_run_ids.add(run_id)
                    cancelled_run_ids.append(run_id)
            else:
                failed += 1
        else:
            state = (item.get("state") or "").upper()
            if state in ("PENDING", "EXPECTED"):
                pending += 1
            elif state == "SUCCESS":
                passed += 1
            else:
                failed += 1

    already_rerun = False
    if sha:
        rerun_marker_re = re.compile(rf"<!--\s*lexweir-ci-auto-rerun:\s*{re.escape(sha)}\s*-->")
        already_rerun = any(
            isinstance(c, dict) and rerun_marker_re.search(c.get("body") or "")
            for c in (comments or [])
        )

    eligible_run_ids = [rid for rid in cancelled_run_ids if rid not in pending_run_ids]
    rerun_candidates = []
    if failed > 0:
        ci_status = "fail"
    elif cancelled > 0:
        if not no_auto_rerun and not already_rerun and eligible_run_ids:
            ci_status = "auto-rerun-candidate"
            rerun_candidates = eligible_run_ids
        else:
            ci_status = "fail"
    elif pending > 0:
        ci_status = "pending"
    elif passed > 0:
        ci_status = "pass"
    else:
        ci_status = "none"

    if cancelled > 0:
        summary = f"pass={passed}, fail={failed}, pending={pending}, cancelled={cancelled}"
    else:
        summary = f"pass={passed}, fail={failed}, pending={pending}"
    return ci_status, summary, rerun_candidates


for pr in sorted(prs, key=lambda x: int(x["number"])):
    if pr.get("isDraft"):
        continue
    num = int(pr["number"])
    sha = pr.get("headRefOid", "")
    base_ref = (pr.get("baseRefName") or "main").strip() or "main"
    marker = f"<!-- lexweir-nightly-review: {sha} -->"
    comments = pr.get("comments") or []
    already = any(isinstance(c, dict) and marker in (c.get("body") or "") for c in comments)
    if already and not force:
        continue

    ci_status, ci_summary, rerun_candidates = summarize_ci(
        pr.get("statusCheckRollup"),
        comments,
        sha,
    )
    if skip_pending_ci and ci_status == "pending":
        continue

    files = [f.get("path", "") for f in (pr.get("files") or []) if isinstance(f, dict) and f.get("path")]
    meta_by_pr[str(num)] = {
        "files": files,
        "github_mergeable": pr.get("mergeable") or "UNKNOWN",
        "github_merge_state": pr.get("mergeStateStatus") or "UNKNOWN",
        "ci_status": ci_status,
        "ci_summary": ci_summary,
        "rerun_candidates": rerun_candidates,
    }
    title = (
        (pr.get("title") or "")
        .replace("\x1f", " ")
        .replace("\t", " ")
        .replace("\r", " ")
        .replace("\n", " ")
    )
    rerun_csv = ",".join(rerun_candidates) if rerun_candidates else "none"
    print(f"{num}{sep}{sha}{sep}{base_ref}{sep}{ci_status}{sep}{rerun_csv}{sep}{title}")

with open(pending_meta_path, "w", encoding="utf-8") as f:
    json.dump(meta_by_pr, f, ensure_ascii=False)
PY
)"

if [[ -z "$PENDING_LIST" ]]; then
  echo "PENDING_PRS=0"
  echo "No unreviewed open non-draft PRs found."
  exit 0
fi

COUNT=0
while IFS=$'\x1f' read -r -u 3 PR_NUM HEAD_SHA BASE_REF CI_STATUS RERUN_IDS_CSV PR_TITLE; do
  [[ -z "$PR_NUM" ]] && continue
  COUNT=$((COUNT + 1))

  WT_DIR="/tmp/lexweir-review-wt-pr-${PR_NUM}-$$"
  ABLATION_LOG="${OUT_DIR}/pr-${PR_NUM}-ablation.log"
  CTEST_LOG="${OUT_DIR}/pr-${PR_NUM}-ctest.log"
  SUMMARY_JSON="${OUT_DIR}/pr-${PR_NUM}-summary.json"
  CTEST_DISCOVERED=0
  BASE_FETCH_FAILED=0
  WORKTREE_ADD_FAILED=0
  SHA_MISMATCH=0
  MERGE_CONFLICT=0
  CONFLICT_FILES_RAW=""
  CI_AUTO_RERUN_TRIGGERED=0
  TRIGGERED_RUN_IDS_CSV="none"
  ABLATION_RC=0
  CTEST_RC=0
  WT_MOUNTED=0

  set +e
  BASE_FETCH_OUT="$(git fetch origin "refs/heads/${BASE_REF}:refs/remotes/origin/${BASE_REF}" </dev/null 2>&1)"
  BASE_FETCH_RC=$?
  set -e

  if [[ "$BASE_FETCH_RC" -ne 0 ]]; then
    BASE_FETCH_FAILED=1
    ABLATION_RC=95
    CTEST_RC=95
    {
      echo "ERROR: Failed to fetch base ref 'refs/heads/${BASE_REF}' from origin (rc=${BASE_FETCH_RC}, fail-closed; refusing to verify against stale origin/${BASE_REF})."
      printf '%s\n' "$BASE_FETCH_OUT"
    } >"$ABLATION_LOG"
    cp "$ABLATION_LOG" "$CTEST_LOG"
  else
    set +e
    git fetch origin "pull/${PR_NUM}/head" </dev/null >/dev/null 2>&1
    FETCH_RC=$?
    FETCHED_SHA=""
    if [[ "$FETCH_RC" -eq 0 ]]; then
      FETCHED_SHA="$(git rev-parse FETCH_HEAD </dev/null 2>/dev/null || true)"
    fi
    set -e

    if [[ "$FETCH_RC" -ne 0 || -z "$FETCHED_SHA" || "$FETCHED_SHA" != "$HEAD_SHA" ]]; then
      SHA_MISMATCH=1
      ABLATION_RC=98
      CTEST_RC=98
      {
        echo "ERROR: Strict SHA verification failed for PR #${PR_NUM} (fail-closed)."
        echo "  expected headRefOid: ${HEAD_SHA}"
        echo "  fetched  FETCH_HEAD: ${FETCHED_SHA:-<fetch failed rc=${FETCH_RC}>}"
      } >"$ABLATION_LOG"
      cp "$ABLATION_LOG" "$CTEST_LOG"
    else
      set +e
      WT_ADD_OUT="$(git worktree add --detach "$WT_DIR" "$HEAD_SHA" </dev/null 2>&1)"
      WT_ADD_RC=$?
      set -e

      if [[ "$WT_ADD_RC" -ne 0 ]]; then
        WORKTREE_ADD_FAILED=1
        ABLATION_RC=94
        CTEST_RC=94
        if [[ -d "$WT_DIR" ]]; then
          rm -rf "$WT_DIR"
        fi
        {
          echo "ERROR: Failed to create detached worktree for PR #${PR_NUM} at ${HEAD_SHA} (rc=${WT_ADD_RC}, fail-closed)."
          printf '%s\n' "$WT_ADD_OUT"
        } >"$ABLATION_LOG"
        cp "$ABLATION_LOG" "$CTEST_LOG"
      else
        ACTIVE_WT="$WT_DIR"
        WT_MOUNTED=1

        if ! git -C "$WT_DIR" rev-parse --verify "refs/remotes/origin/${BASE_REF}" </dev/null >/dev/null 2>&1; then
          MERGE_CONFLICT=1
          ABLATION_RC=96
          CTEST_RC=96
          echo "ERROR: Base ref refs/remotes/origin/${BASE_REF} unavailable for merge-conflict probe (fail-closed)." >"$ABLATION_LOG"
          cp "$ABLATION_LOG" "$CTEST_LOG"
        else
          set +e
          MERGE_OUT="$(
            git -C "$WT_DIR" \
              -c user.name="LexWeir Review" \
              -c user.email="review@lexweir.local" \
              merge --no-commit --no-ff "refs/remotes/origin/${BASE_REF}" </dev/null 2>&1
          )"
          MERGE_RC=$?
          set -e

          if [[ "$MERGE_RC" -ne 0 ]]; then
            CONFLICT_FILES_RAW="$(git -C "$WT_DIR" -c core.quotepath=false diff --name-only --diff-filter=U </dev/null 2>/dev/null || true)"
            git -C "$WT_DIR" merge --abort </dev/null >/dev/null 2>&1 || true
            MERGE_CONFLICT=1
            ABLATION_RC=96
            CTEST_RC=96
            {
              echo "ERROR: Merge conflict detected against refs/remotes/origin/${BASE_REF} (fail-closed; skipping stale guard run)."
              printf '%s\n' "$MERGE_OUT"
            } >"$ABLATION_LOG"
            cp "$ABLATION_LOG" "$CTEST_LOG"
          else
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
          fi
        fi
      fi
    fi
  fi

  # Single-shot idempotent CI auto-rerun for zero-code-failure CANCELLED / TIMED_OUT runs.
  if [[ "$CI_STATUS" == "auto-rerun-candidate" ]]; then
    if [[ "$BASE_FETCH_FAILED" -eq 1 || "$SHA_MISMATCH" -eq 1 || "$RERUN_IDS_CSV" == "none" || -z "$RERUN_IDS_CSV" ]]; then
      CI_STATUS="fail"
    else
      SUCCEEDED_CSV=""
      FAILED_CSV=""
      IFS=',' read -r -a RERUN_ID_ARR <<< "$RERUN_IDS_CSV"
      for rid in "${RERUN_ID_ARR[@]}"; do
        [[ -z "$rid" ]] && continue
        : >"$GH_ERR_FILE"
        if gh run rerun "$rid" --failed </dev/null >/dev/null 2>"$GH_ERR_FILE"; then
          if [[ -n "$SUCCEEDED_CSV" ]]; then
            SUCCEEDED_CSV="${SUCCEEDED_CSV},${rid}"
          else
            SUCCEEDED_CSV="${rid}"
          fi
        else
          GH_ERR="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
          echo "WARNING: Failed to auto-rerun cancelled CI run ${rid} for PR #${PR_NUM} (fail-closed): ${GH_ERR}" >&2
          if [[ -n "$FAILED_CSV" ]]; then
            FAILED_CSV="${FAILED_CSV},${rid}"
          else
            FAILED_CSV="${rid}"
          fi
        fi
      done

      if [[ -n "$SUCCEEDED_CSV" ]]; then
        RERUN_COMMENT_FILE="$(mktemp /tmp/lexweir-review-prep-rerun.XXXXXX.md)"
        {
          echo "<!-- lexweir-ci-auto-rerun: ${HEAD_SHA} -->"
          echo ""
          echo "### 🔁 CI 偶发取消/超时单次自动重跑"
          echo ""
          echo "检测到提交 \`${HEAD_SHA}\` 的远端 CI 检查存在零代码失败的 \`CANCELLED\` / \`TIMED_OUT\` 记录，已自动触发 **1 次**失败任务重跑（\`gh run rerun <run_id> --failed\`）："
          echo ""
          echo "- 已触发重跑 Run IDs: \`${SUCCEEDED_CSV}\`"
          if [[ -n "$FAILED_CSV" ]]; then
            echo "- 触发失败 Run IDs（按 fail-closed 维持失败态）: \`${FAILED_CSV}\`"
          fi
          echo ""
          echo "本轮跳过最终风险打标并等待重跑完成；若同一提交 \`${HEAD_SHA}\` 重跑后仍出现 \`CANCELLED\` / \`TIMED_OUT\`，将不再二次重跑并直接判定为 \`ci_status: \"fail\"\`。"
        } >"$RERUN_COMMENT_FILE"
        : >"$GH_ERR_FILE"
        if gh pr comment "$PR_NUM" --body-file "$RERUN_COMMENT_FILE" </dev/null >/dev/null 2>"$GH_ERR_FILE"; then
          CI_AUTO_RERUN_TRIGGERED=1
          TRIGGERED_RUN_IDS_CSV="$SUCCEEDED_CSV"
          if [[ -z "$FAILED_CSV" ]]; then
            CI_STATUS="auto-rerun"
          else
            CI_STATUS="fail"
          fi
        else
          GH_ERR="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
          echo "WARNING: Failed to write lexweir-ci-auto-rerun marker comment for PR #${PR_NUM} (fail-closed): ${GH_ERR}" >&2
          CI_STATUS="fail"
        fi
        rm -f "$RERUN_COMMENT_FILE"
      else
        CI_STATUS="fail"
      fi
    fi
  fi

  # Evaluate Stop-Line path + patch rules from trusted REPO_ROOT stop_lines.json
  # while WT_DIR is still mounted so patch_rules can inspect exact base...HEAD_SHA diff.
  STOP_HITS_DISPLAY="$(CONFLICT_FILES_RAW="$CONFLICT_FILES_RAW" python3 - "$STOP_LINES_FILE" "$PENDING_META_JSON" "$WT_DIR" "$WT_MOUNTED" "$BASE_REF" "$PR_NUM" "$HEAD_SHA" "$PR_TITLE" "$BASE_FETCH_FAILED" "$WORKTREE_ADD_FAILED" "$MERGE_CONFLICT" "$SHA_MISMATCH" "$CI_STATUS" "$CI_AUTO_RERUN_TRIGGERED" "$TRIGGERED_RUN_IDS_CSV" "$ABLATION_RC" "$CTEST_RC" "$CTEST_DISCOVERED" "$MIN_TESTS" "$ABLATION_LOG" "$CTEST_LOG" "$SUMMARY_JSON" </dev/null <<'PY'
import json, os, re, subprocess, sys

(
    stop_lines_file,
    pending_meta_json,
    wt_dir,
    wt_mounted_str,
    base_ref,
    num,
    sha,
    title,
    base_fetch_failed_str,
    worktree_add_failed_str,
    merge_conflict_str,
    sha_mismatch_str,
    final_ci_status,
    ci_auto_rerun_str,
    triggered_run_ids_csv,
    abl_rc,
    ctest_rc,
    ctest_discovered,
    min_tests,
    abl_log,
    ctest_log,
    out_path,
) = sys.argv[1:]

wt_mounted = wt_mounted_str == "1"
base_fetch_failed = base_fetch_failed_str == "1"
worktree_add_failed = worktree_add_failed_str == "1"
merge_conflict = merge_conflict_str == "1"
sha_mismatch = sha_mismatch_str == "1"
ci_auto_rerun_triggered = ci_auto_rerun_str == "1"

conflict_files = sorted(
    {
        line.strip()
        for line in os.environ.get("CONFLICT_FILES_RAW", "").splitlines()
        if line.strip()
    }
)
rerun_run_ids = (
    [rid.strip() for rid in triggered_run_ids_csv.split(",") if rid.strip()]
    if triggered_run_ids_csv and triggered_run_ids_csv != "none"
    else []
)

with open(stop_lines_file, encoding="utf-8") as f:
    cfg = json.load(f)
with open(pending_meta_json, encoding="utf-8") as f:
    meta_by_pr = json.load(f)

pr_meta = meta_by_pr.get(str(num), {})
pr_files = pr_meta.get("files", [])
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
        if not wt_mounted:
            if base_fetch_failed:
                why = "base ref fetch failed"
            elif worktree_add_failed:
                why = "worktree add failed"
            else:
                why = "SHA mismatch"
            hits.append(path)
            reasons.append({"file": path, "reason": f"{reason} (worktree unavailable due to {why}, fail-closed)"})
            break
        diff_proc = subprocess.run(
            ["git", "-C", wt_dir, "diff", f"refs/remotes/origin/{base_ref}...{sha}", "--", path],
            capture_output=True,
            text=True,
            stdin=subprocess.DEVNULL,
        )
        if diff_proc.returncode != 0:
            hits.append(path)
            reasons.append({"file": path, "reason": f"{reason} (base ref or diff unavailable, fail-closed)"})
            break
        diff_lines = diff_proc.stdout.splitlines()
        if any(l.startswith("Binary files ") or l.startswith("GIT binary patch") for l in diff_lines):
            hits.append(path)
            reasons.append({"file": path, "reason": f"{reason} (binary diff uninspectable, fail-closed)"})
            break
        hit_patch = False
        for line in diff_lines:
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

ci_summary = pr_meta.get("ci_summary", "no checks")
if ci_auto_rerun_triggered and rerun_run_ids:
    ci_summary = f"{ci_summary} (auto-rerun: {','.join(rerun_run_ids)})"

summary = {
    "pr": int(num),
    "head_sha": sha,
    "title": title,
    "base_fetch_failed": base_fetch_failed,
    "worktree_add_failed": worktree_add_failed,
    "merge_conflict": merge_conflict,
    "conflict_files": conflict_files,
    "sha_mismatch": sha_mismatch,
    "github_mergeable": pr_meta.get("github_mergeable", "UNKNOWN"),
    "github_merge_state": pr_meta.get("github_merge_state", "UNKNOWN"),
    "ci_status": final_ci_status,
    "ci_summary": ci_summary,
    "ci_auto_rerun_triggered": ci_auto_rerun_triggered,
    "ci_auto_rerun_run_ids": rerun_run_ids,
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

  echo "PR=#${PR_NUM} SHA=${HEAD_SHA} CONFLICT=${MERGE_CONFLICT} CI=${CI_STATUS} ABLATION_RC=${ABLATION_RC} CTEST_RC=${CTEST_RC} CTESTS=${CTEST_DISCOVERED} STOP_HITS=${STOP_HITS_DISPLAY} SUMMARY=${SUMMARY_JSON}"
done 3<<< "$PENDING_LIST"

echo "PENDING_PRS=${COUNT}"
