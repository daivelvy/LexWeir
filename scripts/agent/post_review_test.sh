#!/usr/bin/env bash
set -euo pipefail

# Deterministic regression test for scripts/agent/post_review.sh:
# 1. Refuses --risk p2 (exit 3, zero mutations) when PR carries 'stop-line-hit' label.
# 2. Fails closed (exit 3, zero mutations) when gh pr view fails on --risk p2.
# 3. Allows --risk p0 on a 'stop-line-hit' PR, prepends SHA marker, keeps 'needs-human-review'.
# 4. Allows --risk p2 on a clean PR, swaps 'needs-human-review' -> 'auto-reviewed:low-risk',
#    and does not duplicate an existing SHA marker.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
POST_REVIEW_SRC="${SCRIPT_DIR}/post_review.sh"

TMP_ROOT="$(mktemp -d /tmp/lexweir-post-review-test.XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

STUB_BIN="${TMP_ROOT}/bin"
LOG_FILE="${TMP_ROOT}/gh-calls.log"
BODY_FILE="${TMP_ROOT}/body.md"
BODY_WITH_MARKER="${TMP_ROOT}/body-marker.md"
mkdir -p "$STUB_BIN"

cat >"$BODY_FILE" <<'EOF'
## Review Summary
Looks good.
EOF

cat >"$BODY_WITH_MARKER" <<'EOF'
<!-- lexweir-nightly-review: deadbeef1234 -->

## Review Summary
Already tagged.
EOF

cat >"${STUB_BIN}/gh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
LOG_FILE="${STUB_GH_LOG:?}"
echo "$*" >>"$LOG_FILE"

if [[ "${1:-}" == "pr" && "${2:-}" == "view" ]]; then
  PR_NUM="${3:-}"
  case "$PR_NUM" in
    201)
      echo '{"labels":[{"name":"stop-line-hit"},{"name":"needs-human-review"}]}'
      exit 0
      ;;
    202)
      echo '{"labels":[{"name":"needs-human-review"}]}'
      exit 0
      ;;
    203)
      echo "HTTP 500: GitHub API unavailable" >&2
      exit 1
      ;;
    *)
      echo '{"labels":[]}'
      exit 0
      ;;
  esac
fi

if [[ "${1:-}" == "pr" && "${2:-}" == "comment" ]]; then
  shift 3
  while [[ $# -gt 0 ]]; do
    if [[ "$1" == "--body-file" ]]; then
      if [[ -n "${STUB_CAPTURED_BODY:-}" ]]; then
        cp "$2" "$STUB_CAPTURED_BODY"
      fi
      shift 2
    else
      shift
    fi
  done
  exit 0
fi

if [[ "${1:-}" == "pr" && "${2:-}" == "edit" ]]; then
  exit 0
fi

echo "unexpected gh invocation: $*" >&2
exit 1
EOF
chmod +x "${STUB_BIN}/gh"

# Case 1: stop-line-hit PR + --risk p2 MUST fail closed (exit 3) with zero comment/edit calls
: >"$LOG_FILE"
set +e
ERR_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$POST_REVIEW_SRC" --pr 201 --sha abcdef01 --risk p2 --body-file "$BODY_FILE" 2>&1
)"
RC=$?
set -e
if [[ "$RC" -ne 3 ]]; then
  echo "[FAIL] Case 1 expected exit 3 for --risk p2 on stop-line-hit PR, got rc=$RC out=$ERR_OUT" >&2
  exit 1
fi
if grep -Eq "^pr (comment|edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 1 mutated PR despite stop-line-hit block! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 2: gh pr view API failure + --risk p2 MUST fail closed (exit 3) with zero mutations
: >"$LOG_FILE"
set +e
ERR_OUT="$(
  PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" \
    bash "$POST_REVIEW_SRC" --pr 203 --sha abcdef02 --risk p2 --body-file "$BODY_FILE" 2>&1
)"
RC=$?
set -e
if [[ "$RC" -ne 3 ]]; then
  echo "[FAIL] Case 2 expected exit 3 when gh pr view fails on --risk p2, got rc=$RC out=$ERR_OUT" >&2
  exit 1
fi
if grep -Eq "^pr (comment|edit) " "$LOG_FILE"; then
  echo "[FAIL] Case 2 mutated PR despite gh pr view failure! Calls:" >&2
  cat "$LOG_FILE" >&2
  exit 1
fi

# Case 3: stop-line-hit PR + --risk p0 succeeds, injects SHA marker, sets needs-human-review
: >"$LOG_FILE"
CAP_P0="${TMP_ROOT}/captured-p0.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P0" \
  bash "$POST_REVIEW_SRC" --pr 201 --sha abcdef03 --risk p0 --body-file "$BODY_FILE" >/dev/null
if ! grep -Fq "<!-- lexweir-nightly-review: abcdef03 -->" "$CAP_P0"; then
  echo "[FAIL] Case 3 missing injected SHA marker in posted body." >&2
  exit 1
fi
if ! grep -Fq "pr edit 201 --add-label needs-human-review" "$LOG_FILE"; then
  echo "[FAIL] Case 3 did not add needs-human-review label." >&2
  exit 1
fi

# Case 4: clean PR + --risk p2 succeeds, swaps labels, and avoids duplicating existing SHA marker
: >"$LOG_FILE"
CAP_P2="${TMP_ROOT}/captured-p2.md"
PATH="${STUB_BIN}:${PATH}" STUB_GH_LOG="$LOG_FILE" STUB_CAPTURED_BODY="$CAP_P2" \
  bash "$POST_REVIEW_SRC" --pr 202 --sha deadbeef1234 --risk p2 --body-file "$BODY_WITH_MARKER" >/dev/null
MARKER_COUNT="$(grep -Fc "<!-- lexweir-nightly-review: deadbeef1234 -->" "$CAP_P2")"
if [[ "$MARKER_COUNT" -ne 1 ]]; then
  echo "[FAIL] Case 4 expected exactly 1 SHA marker, got ${MARKER_COUNT}" >&2
  exit 1
fi
if ! grep -Fq "pr edit 202 --add-label auto-reviewed:low-risk" "$LOG_FILE"; then
  echo "[FAIL] Case 4 did not add auto-reviewed:low-risk label." >&2
  exit 1
fi
if ! grep -Fq "pr edit 202 --remove-label needs-human-review" "$LOG_FILE"; then
  echo "[FAIL] Case 4 did not remove needs-human-review label on clean PR." >&2
  exit 1
fi

echo "[PASS] post_review_test.sh verified fail-closed stop-line-hit guard, API error fail-closed, p0/p2 label swaps, and SHA marker idempotency."
