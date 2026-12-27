#!/usr/bin/env bash
set -euo pipefail

# Post a SHA-tagged nightly review comment and update risk labels on a PR.
# Usage:
#   bash scripts/agent/post_review.sh --pr <num> --sha <sha> --risk <p0|p1|p2> --body-file <path> [--dry-run]

PR_NUM=""
HEAD_SHA=""
RISK=""
BODY_FILE=""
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
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      echo "Usage: $0 --pr <num> --sha <sha> --risk <p0|p1|p2> --body-file <path> [--dry-run]"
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

case "$RISK" in
  p0|p1)
    ADD_LABEL="needs-human-review"
    REMOVE_LABEL="auto-reviewed:low-risk"
    ;;
  p2)
    ADD_LABEL="auto-reviewed:low-risk"
    REMOVE_LABEL="needs-human-review"
    ;;
  *)
    echo "ERROR: --risk must be one of p0, p1, p2 (got: $RISK)" >&2
    exit 2
    ;;
esac

# Defense-in-depth: refuse --risk p2 (which would drop needs-human-review) whenever
# the PR carries stop-line-hit or when PR labels cannot be verified (fail-closed).
if [[ "$RISK" == "p2" ]]; then
  for cmd in gh python3; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
      echo "ERROR: $cmd is required to verify stop-line-hit label before applying --risk p2." >&2
      exit 1
    fi
  done

  if ! PR_LABELS_JSON="$(gh pr view "$PR_NUM" --json labels 2>&1)"; then
    echo "ERROR: Failed to query labels for PR #${PR_NUM} (fail-closed for --risk p2): ${PR_LABELS_JSON}" >&2
    exit 3
  fi

  if ! PR_LABELS_JSON="$PR_LABELS_JSON" python3 - "$PR_NUM" <<'PY'
import json, os, sys

pr_num = sys.argv[1]
try:
    data = json.loads(os.environ["PR_LABELS_JSON"])
except Exception as exc:
    print(f"ERROR: Invalid JSON from gh pr view for PR #{pr_num} (fail-closed): {exc}", file=sys.stderr)
    sys.exit(3)

labels = {item.get("name", "") for item in (data.get("labels") or []) if isinstance(item, dict)}
if "stop-line-hit" in labels:
    print(
        f"ERROR: Refusing --risk p2 on PR #{pr_num}: label 'stop-line-hit' is present. "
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
TMP_BODY="$(mktemp /tmp/lexweir-post-review.XXXXXX.md)"
trap 'rm -f "$TMP_BODY"' EXIT

if grep -Fq "$MARKER" "$BODY_FILE"; then
  cp "$BODY_FILE" "$TMP_BODY"
else
  {
    echo "$MARKER"
    echo ""
    cat "$BODY_FILE"
  } >"$TMP_BODY"
fi

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "DRY_RUN=1 PR=#${PR_NUM} ADD_LABEL=${ADD_LABEL} REMOVE_LABEL=${REMOVE_LABEL}"
  cat "$TMP_BODY"
  exit 0
fi

if ! command -v gh >/dev/null 2>&1; then
  echo "ERROR: gh CLI is required but not installed." >&2
  exit 1
fi

gh pr comment "$PR_NUM" --body-file "$TMP_BODY"
gh pr edit "$PR_NUM" --add-label "$ADD_LABEL"
gh pr edit "$PR_NUM" --remove-label "$REMOVE_LABEL" >/dev/null 2>&1 || true

echo "Posted review for PR #${PR_NUM} (${HEAD_SHA}) with label '${ADD_LABEL}'."
