#!/usr/bin/env bash
set -euo pipefail

# Initialize GitHub labels used by LexWeir's asynchronous agent workflow.
# Safe to re-run (uses --force).

if ! command -v gh >/dev/null 2>&1; then
  echo "ERROR: gh CLI is required but not installed." >&2
  exit 1
fi

gh label create "ready" --color "0E8A16" --description "Ready for coding agent pickup" --force
gh label create "in-progress" --color "FBCA04" --description "Claimed in an isolated worktree" --force
gh label create "stop-line-hit" --color "B60205" --description "Touches Maintainer Stop-Line protected path" --force
gh label create "needs-human-review" --color "D93F0B" --description "Flagged by nightly review for maintainer audit" --force
gh label create "auto-reviewed:low-risk" --color "1D76DB" --description "Passed nightly review & guards with no P0/P1 risks" --force

echo "Labels initialized successfully."
