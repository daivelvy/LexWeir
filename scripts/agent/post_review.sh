#!/usr/bin/env bash
set -euo pipefail

# Post a SHA-tagged nightly review comment and update 4-state risk labels on a PR.
# Usage:
#   bash scripts/agent/post_review.sh --pr <num> --sha <sha> --risk <p0|p1-defect|p1-manual-qa|p2|p1> --body-file <path> [--allow-single-review] [--dry-run]

PR_NUM=""
HEAD_SHA=""
RISK=""
BODY_FILE=""
ALLOW_SINGLE_REVIEW=0
DRY_RUN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pr)
      PR_NUM="${2:-}"
      shift 2
      ;;
    --sha)
      HEAD_SHA="${2:-}"
      shift 2
      ;;
    --risk)
      RISK="${2:-}"
      shift 2
      ;;
    --body-file)
      BODY_FILE="${2:-}"
      shift 2
      ;;
    --allow-single-review)
      ALLOW_SINGLE_REVIEW=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      echo "Usage: $0 --pr <num> --sha <sha> --risk <p0|p1-defect|p1-manual-qa|p2|p1> --body-file <path> [--allow-single-review] [--dry-run]"
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [[ -z "$PR_NUM" || -z "$HEAD_SHA" || -z "$RISK" || -z "$BODY_FILE" ]]; then
  echo "ERROR: --pr, --sha, --risk, and --body-file are all required." >&2
  exit 2
fi

if [[ ! -r "$BODY_FILE" ]]; then
  echo "ERROR: Cannot read body file: $BODY_FILE" >&2
  exit 2
fi

ADD_LABELS=()
REMOVE_LABELS=()
REMOVES_HUMAN_REVIEW=0

case "$RISK" in
  p0)
    ADD_LABELS=("needs-human-review" "blocked:p0")
    REMOVE_LABELS=("changes-requested" "ready-for-manual-qa" "auto-reviewed:low-risk")
    REMOVES_HUMAN_REVIEW=0
    ;;
  p1-defect)
    ADD_LABELS=("changes-requested")
    REMOVE_LABELS=("needs-human-review" "blocked:p0" "ready-for-manual-qa" "auto-reviewed:low-risk")
    REMOVES_HUMAN_REVIEW=1
    ;;
  p1-manual-qa)
    ADD_LABELS=("ready-for-manual-qa")
    REMOVE_LABELS=("needs-human-review" "blocked:p0" "changes-requested" "auto-reviewed:low-risk")
    REMOVES_HUMAN_REVIEW=1
    ;;
  p2)
    ADD_LABELS=("auto-reviewed:low-risk")
    REMOVE_LABELS=("needs-human-review" "blocked:p0" "changes-requested" "ready-for-manual-qa")
    REMOVES_HUMAN_REVIEW=1
    ;;
  p1)
    # Backwards-compatible legacy alias: keep needs-human-review without blocked:p0
    ADD_LABELS=("needs-human-review")
    REMOVE_LABELS=("blocked:p0" "changes-requested" "ready-for-manual-qa" "auto-reviewed:low-risk")
    REMOVES_HUMAN_REVIEW=0
    ;;
  *)
    echo "ERROR: --risk must be one of p0, p1-defect, p1-manual-qa, p2 (or legacy p1); got: $RISK" >&2
    exit 2
    ;;
esac

if ! command -v python3 >/dev/null 2>&1; then
  echo "ERROR: python3 is required to validate review body SHA markers, Chinese prose, LESSONS.md assessment, and dual-review sections." >&2
  exit 1
fi

# Fail closed (exit 3, zero gh calls/mutations, including before --dry-run) if:
# 1. the draft body carries a nightly-review or dual-review SHA marker for a different commit than --sha;
# 2. the draft body prose (outside HTML comments, fenced code blocks, and inline code spans)
#    contains fewer than 8 Chinese characters ([\u4e00-\u9fff]);
# 3. the draft body omits the mandatory LESSONS.md assessment & explicit conclusion outside
#    HTML comments and fenced code blocks (inline backticks remain allowed);
# 4. --risk is p2 or p1-manual-qa (without --allow-single-review) and the draft body omits
#    Auditor A (规格与契约审计) or Auditor B (红队安全与跨层审计) outside HTML comments and fenced code blocks; or
# 5. the draft body pre-declares a matching lexweir-dual-review SHA marker without both Auditor A & Auditor B sections.
set +e
VALIDATION_OUT="$(python3 - "$BODY_FILE" "$HEAD_SHA" "$RISK" "$ALLOW_SINGLE_REVIEW" <<'PY'
import re, sys

body_path, expected_sha, risk, allow_single_str = sys.argv[1:5]
allow_single_review = allow_single_str == "1"

with open(body_path, "r", encoding="utf-8", errors="replace") as fh:
    content = fh.read()

nightly_pattern = re.compile(r"<!--\s*lexweir-nightly-review:\s*([^>]*?)\s*-->")
mismatched_nightly = []
for match in nightly_pattern.finditer(content):
    found_sha = match.group(1).strip()
    if found_sha != expected_sha:
        mismatched_nightly.append(found_sha or "<empty>")

if mismatched_nightly:
    found_list = ", ".join(dict.fromkeys(mismatched_nightly))
    print(
        f"ERROR: Refusing to post stale review draft '{body_path}': "
        f"contains lexweir-nightly-review marker SHA(s) [{found_list}] != expected --sha '{expected_sha}'.",
        file=sys.stderr,
    )
    sys.exit(3)

dual_pattern = re.compile(r"<!--\s*lexweir-dual-review:\s*([^>]*?)\s*-->")
mismatched_dual = []
has_matching_dual_marker = False
for match in dual_pattern.finditer(content):
    found_sha = match.group(1).strip()
    if found_sha != expected_sha:
        mismatched_dual.append(found_sha or "<empty>")
    else:
        has_matching_dual_marker = True

if mismatched_dual:
    found_list = ", ".join(dict.fromkeys(mismatched_dual))
    print(
        f"ERROR: Refusing to post stale review draft '{body_path}': "
        f"contains lexweir-dual-review marker SHA(s) [{found_list}] != expected --sha '{expected_sha}'.",
        file=sys.stderr,
    )
    sys.exit(3)


def strip_fenced_code_blocks(text: str) -> str:
    out = []
    fence_char = None
    fence_len = 0
    for line in text.splitlines():
        stripped = line.lstrip(" \t")
        if fence_char is None:
            m = re.match(r"^(\x60{3,}|~{3,})", stripped)
            if m:
                fence_char = m.group(1)[0]
                fence_len = len(m.group(1))
                continue
            out.append(line)
        else:
            trimmed_right = stripped.rstrip(" \t")
            if len(trimmed_right) >= fence_len and trimmed_right == fence_char * len(trimmed_right):
                fence_char = None
                fence_len = 0
    return "\n".join(out)


visible_content = re.sub(r"<!--[\s\S]*?-->", "", content)
prose_without_fences = strip_fenced_code_blocks(visible_content)
prose_only = re.sub(r"(\x60+)(?:(?!\1)[\s\S])*?\1", "", prose_without_fences)

cjk_count = len(re.findall(r"[\u4e00-\u9fff]", prose_only))
if cjk_count < 8:
    print(
        f"ERROR: Refusing to post non-Chinese review draft '{body_path}': "
        f"found {cjk_count} Chinese character(s) (< 8 required) in prose outside HTML comments and code blocks/spans. "
        "PR review reports MUST be written in Chinese (中文).",
        file=sys.stderr,
    )
    sys.exit(3)

if re.search(r"lessons\.md", prose_without_fences, re.IGNORECASE) is None:
    print(
        f"ERROR: Refusing to post review draft '{body_path}': omits mandatory LESSONS.md assessment & conclusion "
        "(must reference 'LESSONS.md' and state one of: 'Add New Lesson', 'Already Added in This PR', "
        "'Increment Existing Lesson', or 'No Lesson Needed' outside fenced code blocks).",
        file=sys.stderr,
    )
    sys.exit(3)

conclusion_re = re.compile(
    r"(?:(?<![a-z])(?:add new lesson|already added in this pr|increment existing lesson|no lesson needed)(?![a-z])"
    r"|新增经验教训|本\s*PR\s*已(?:补充|新增)|递增已有经验教训|无需新增经验教训)",
    re.IGNORECASE,
)
if conclusion_re.search(prose_without_fences) is None:
    print(
        f"ERROR: Refusing to post review draft '{body_path}': references LESSONS.md without an explicit conclusion "
        "outside fenced code blocks (must state one of: 'Add New Lesson', 'Already Added in This PR', "
        "'Increment Existing Lesson', or 'No Lesson Needed').",
        file=sys.stderr,
    )
    sys.exit(3)

auditor_a_re = re.compile(
    r"(?:(?<![a-z0-9])auditor(?:\s+|-)a(?![a-z0-9])|规格与契约审计)",
    re.IGNORECASE,
)
auditor_b_re = re.compile(
    r"(?:(?<![a-z0-9])auditor(?:\s+|-)b(?![a-z0-9])|红队安全与跨层(?:断链)?审计)",
    re.IGNORECASE,
)
has_auditor_a = auditor_a_re.search(prose_without_fences) is not None
has_auditor_b = auditor_b_re.search(prose_without_fences) is not None

missing_perspectives = []
if not has_auditor_a:
    missing_perspectives.append("Auditor A (规格与契约审计)")
if not has_auditor_b:
    missing_perspectives.append("Auditor B (红队安全与跨层审计)")

if risk in ("p2", "p1-manual-qa") and not allow_single_review and missing_perspectives:
    missing_str = " and ".join(missing_perspectives)
    print(
        f"ERROR: Refusing --risk {risk} on '{body_path}': dual-perspective review gate failed "
        f"(missing {missing_str} outside HTML comments and fenced code blocks). "
        "Both Auditor A (规格与契约审计) and Auditor B (红队安全与跨层审计) sections are required "
        "(pass --allow-single-review only for explicit emergency compatibility).",
        file=sys.stderr,
    )
    sys.exit(3)

has_dual_review = has_auditor_a and has_auditor_b
if has_matching_dual_marker and not has_dual_review:
    missing_str = " and ".join(missing_perspectives)
    print(
        f"ERROR: Refusing review draft '{body_path}': contains lexweir-dual-review marker for "
        f"'{expected_sha}' but omits dual-perspective audit sections "
        f"(missing {missing_str} outside HTML comments and fenced code blocks).",
        file=sys.stderr,
    )
    sys.exit(3)

print("DUAL_REVIEW=1" if has_dual_review else "DUAL_REVIEW=0")
PY
)"
VALIDATION_RC=$?
set -e

if [[ "$VALIDATION_RC" -ne 0 ]]; then
  exit "$VALIDATION_RC"
fi

HAS_DUAL_REVIEW=0
if [[ "$VALIDATION_OUT" == "DUAL_REVIEW=1" ]]; then
  HAS_DUAL_REVIEW=1
fi

TMP_BODY=""
GH_ERR_FILE=""
cleanup_tmp() {
  if [[ -n "$TMP_BODY" ]]; then
    rm -f "$TMP_BODY"
  fi
  if [[ -n "$GH_ERR_FILE" ]]; then
    rm -f "$GH_ERR_FILE"
  fi
}
trap cleanup_tmp EXIT

# Defense-in-depth: refuse any --risk that removes needs-human-review
# (p1-defect, p1-manual-qa, p2) whenever the PR carries stop-line-hit or when
# PR labels cannot be verified (fail-closed, exit 3, zero mutations).
if [[ "$REMOVES_HUMAN_REVIEW" -eq 1 ]]; then
  for cmd in gh python3; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
      echo "ERROR: $cmd is required to verify stop-line-hit label before applying --risk ${RISK}." >&2
      exit 1
    fi
  done

  GH_ERR_FILE="$(mktemp /tmp/lexweir-post-review-gh.err.XXXXXX)"
  if ! PR_LABELS_JSON="$(gh pr view "$PR_NUM" --json labels 2>"$GH_ERR_FILE")"; then
    GH_ERR="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
    echo "ERROR: Failed to query labels for PR #${PR_NUM} (fail-closed for --risk ${RISK}): ${GH_ERR:-$PR_LABELS_JSON}" >&2
    exit 3
  fi

  if ! PR_LABELS_JSON="$PR_LABELS_JSON" python3 - "$PR_NUM" "$RISK" <<'PY'
import json, os, sys

pr_num = sys.argv[1]
risk = sys.argv[2]
try:
    data = json.loads(os.environ["PR_LABELS_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr view for PR #{pr_num} (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

if not isinstance(data, dict) or not isinstance(data.get("labels"), list):
    print(f"ERROR: Unexpected label payload from gh pr view for PR #{pr_num} (fail-closed).", file=sys.stderr)
    sys.exit(3)

labels = {item.get("name", "") for item in data["labels"] if isinstance(item, dict)}
if "stop-line-hit" in labels:
    print(
        f"ERROR: Refusing --risk {risk} on PR #{pr_num}: label 'stop-line-hit' is present. "
        "Maintainer Stop-Line PRs must be triaged as p0 and retain 'needs-human-review'.",
        file=sys.stderr,
    )
    sys.exit(3)
PY
  then
    exit 3
  fi
fi

MARKER="<!-- lexweir-nightly-review: ${HEAD_SHA} -->"
DUAL_MARKER="<!-- lexweir-dual-review: ${HEAD_SHA} -->"
TMP_BODY="$(mktemp /tmp/lexweir-post-review.XXXXXX.md)"

MISSING_MARKERS=()
if ! grep -Fq "$MARKER" "$BODY_FILE"; then
  MISSING_MARKERS+=("$MARKER")
fi
if [[ "$HAS_DUAL_REVIEW" -eq 1 ]] && ! grep -Fq "$DUAL_MARKER" "$BODY_FILE"; then
  MISSING_MARKERS+=("$DUAL_MARKER")
fi

if [[ "${#MISSING_MARKERS[@]}" -eq 0 ]]; then
  cp "$BODY_FILE" "$TMP_BODY"
else
  FIRST_LINE="$(head -n 1 "$BODY_FILE" || true)"
  {
    for m in "${MISSING_MARKERS[@]}"; do
      echo "$m"
    done
    if [[ "$FIRST_LINE" != "<!-- lexweir-"* ]]; then
      echo ""
    fi
    cat "$BODY_FILE"
  } >"$TMP_BODY"
fi

ADD_CSV="$(IFS=,; echo "${ADD_LABELS[*]}")"
REMOVE_CSV="$(IFS=,; echo "${REMOVE_LABELS[*]}")"

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1 PR=#${PR_NUM} RISK=${RISK} ADD_LABELS=${ADD_CSV} REMOVE_LABELS=${REMOVE_CSV}"
  cat "$TMP_BODY"
  exit 0
fi

if ! command -v gh >/dev/null 2>&1; then
  echo "ERROR: gh CLI is required but not installed." >&2
  exit 1
fi

gh pr comment "$PR_NUM" --body-file "$TMP_BODY"
for lbl in "${ADD_LABELS[@]}"; do
  gh pr edit "$PR_NUM" --add-label "$lbl"
done
for lbl in "${REMOVE_LABELS[@]}"; do
  gh pr edit "$PR_NUM" --remove-label "$lbl" >/dev/null 2>&1 || true
done

echo "Posted review for PR #${PR_NUM} (${HEAD_SHA}) with risk '${RISK}' (added: ${ADD_CSV})."
