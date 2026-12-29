#!/usr/bin/env bash
set -euo pipefail

# Create a tracked GitHub Issue in LexWeir after enforcing mandatory Chinese (中文)
# on both --title and --body / --body-file.
# Usage:
#   bash scripts/agent/create_issue.sh --title <title> (--body-file <path> | --body <text>) [--label <label>...] [--validate-only] [--dry-run]

TITLE=""
HAS_TITLE=0
BODY_FILE=""
HAS_BODY_FILE=0
BODY_TEXT=""
HAS_BODY_TEXT=0
LABELS=()
VALIDATE_ONLY=0
DRY_RUN=0

usage() {
  echo "Usage: $0 --title <title> (--body-file <path> | --body <text>) [--label <label>...] [--validate-only] [--dry-run]"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --title)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --title requires a value." >&2
        exit 2
      fi
      TITLE="$2"
      HAS_TITLE=1
      shift 2
      ;;
    --body-file)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --body-file requires a file path." >&2
        exit 2
      fi
      BODY_FILE="$2"
      HAS_BODY_FILE=1
      shift 2
      ;;
    --body)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: --body requires text." >&2
        exit 2
      fi
      BODY_TEXT="$2"
      HAS_BODY_TEXT=1
      shift 2
      ;;
    --label)
      if [[ $# -lt 2 || -z "$2" ]]; then
        echo "ERROR: --label requires a non-empty label name." >&2
        exit 2
      fi
      LABELS+=("$2")
      shift 2
      ;;
    --validate-only)
      VALIDATE_ONLY=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [[ "$HAS_TITLE" -ne 1 || -z "$TITLE" ]]; then
  echo "ERROR: --title is required and must be non-empty." >&2
  exit 2
fi

if [[ "$HAS_BODY_FILE" -eq 1 && "$HAS_BODY_TEXT" -eq 1 ]]; then
  echo "ERROR: Pass either --body-file or --body, not both." >&2
  exit 2
fi

if [[ "$HAS_BODY_FILE" -eq 0 && "$HAS_BODY_TEXT" -eq 0 ]]; then
  echo "ERROR: Either --body-file <path> or --body <text> is required." >&2
  exit 2
fi

if [[ "$HAS_BODY_FILE" -eq 1 && ! -r "$BODY_FILE" ]]; then
  echo "ERROR: Cannot read --body-file: $BODY_FILE" >&2
  exit 2
fi

if ! command -v python3 >/dev/null 2>&1; then
  echo "ERROR: python3 is required to validate Chinese Issue title and body." >&2
  exit 1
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

TMP_BODY="$(mktemp /tmp/lexweir-create-issue.XXXXXX.md)"
if [[ "$HAS_BODY_FILE" -eq 1 ]]; then
  cp "$BODY_FILE" "$TMP_BODY"
else
  printf '%s\n' "$BODY_TEXT" >"$TMP_BODY"
fi

# Fail closed (exit 3, zero gh calls) unless:
# 1. --title (after stripping inline backticks and leading [...] prefixes) has >= 2 Chinese chars;
# 2. body (after stripping HTML comments, fenced code blocks, and inline backticks) has >= 8 Chinese chars.
if ! python3 - "$TITLE" "$TMP_BODY" <<'PY'
import re, sys

raw_title, body_path = sys.argv[1], sys.argv[2]
with open(body_path, "r", encoding="utf-8", errors="replace") as fh:
    raw_body = fh.read()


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


title_no_code = re.sub(r"(\x60+)(?:(?!\1)[\s\S])*?\1", "", raw_title)
title_prose = re.sub(r"^\s*(?:\[[^\]\r\n]*\]\s*)+", "", title_no_code)
title_cjk = len(re.findall(r"[\u4e00-\u9fff]", title_prose))

body_no_comments = re.sub(r"<!--[\s\S]*?-->", "", raw_body)
body_no_fences = strip_fenced_code_blocks(body_no_comments)
body_prose = re.sub(r"(\x60+)(?:(?!\1)[\s\S])*?\1", "", body_no_fences)
body_cjk = len(re.findall(r"[\u4e00-\u9fff]", body_prose))

problems = []
if title_cjk < 2:
    problems.append(
        f"--title has {title_cjk} Chinese character(s) (< 2 required outside [...] prefixes and inline backticks)"
    )
if body_cjk < 8:
    problems.append(
        f"issue body has {body_cjk} Chinese character(s) (< 8 required outside HTML comments, fenced code blocks, and inline backticks)"
    )

if problems:
    joined = "; ".join(problems)
    print(
        f"ERROR: Refusing to create non-Chinese GitHub Issue ({joined}). "
        "LexWeir Issue titles and bodies MUST be written in Chinese (中文).",
        file=sys.stderr,
    )
    sys.exit(3)
PY
then
  exit 3
fi

if [[ "$VALIDATE_ONLY" -eq 1 ]]; then
  echo "VALID_CHINESE_ISSUE=1"
  exit 0
fi

GH_ARGS=(issue create --title "$TITLE" --body-file "$TMP_BODY")
if [[ ${#LABELS[@]} -gt 0 ]]; then
  for lbl in "${LABELS[@]}"; do
    GH_ARGS+=(--label "$lbl")
  done
fi

if [[ "$DRY_RUN" -eq 1 ]]; then
  printf 'DRY_RUN=1 gh'
  for arg in "${GH_ARGS[@]}"; do
    printf ' %q' "$arg"
  done
  printf '\n'
  exit 0
fi

if ! command -v gh >/dev/null 2>&1; then
  echo "ERROR: gh CLI is required to create an Issue on GitHub." >&2
  exit 1
fi

GH_ERR_FILE="$(mktemp /tmp/lexweir-create-issue-gh.err.XXXXXX)"
if ! ISSUE_URL="$(gh "${GH_ARGS[@]}" 2>"$GH_ERR_FILE")"; then
  GH_ERR="$(cat "$GH_ERR_FILE" 2>/dev/null || true)"
  echo "ERROR: gh issue create failed: ${GH_ERR:-$ISSUE_URL}" >&2
  exit 1
fi

printf '%s\n' "$ISSUE_URL"
