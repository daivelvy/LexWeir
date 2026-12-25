#!/usr/bin/env bash
# End-to-end live terminal demo of LexWeir serving ZCode & Claude Code -> Gemini Web Sidecar!
# Builds `./build/lexweir`, starts a mock Gemini Web sidecar on 127.0.0.1:4982 (if nothing is
# listening on :4982 yet), launches `lexweir serve` on 127.0.0.1:3425, and verifies:
#   1. ZCode (`/agent/zcode/v1/chat/completions`) receiving native OpenAI `tool_calls` from XML!
#   2. Claude Code (`/agent/claude/v1/messages`) receiving native Anthropic `tool_use` from XML!
#   3. `@confidential` code getting blocked 403 `fail_closed` before reaching the Web Sidecar!
set -euo pipefail

export PATH="/opt/homebrew/bin:$PATH"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

echo "=== [1/4] Building native C++20 ./build/lexweir binary ==="
cmake -S . -B build -DLEXWEIR_GUARDS_ONLY=ON >/dev/null
cmake --build build --target lexweir
./build/lexweir --version

SIDECAR_PID=""
GATEWAY_PID=""
cleanup() {
  [[ -n "${GATEWAY_PID}" ]] && kill "${GATEWAY_PID}" >/dev/null 2>&1 || true
  [[ -n "${SIDECAR_PID}" ]] && kill "${SIDECAR_PID}" >/dev/null 2>&1 || true
}
trap cleanup EXIT

if ! lsof -iTCP:4982 -sTCP:LISTEN >/dev/null 2>&1; then
  echo "=== [2/4] Starting local Mock Gemini Web Sidecar on 127.0.0.1:4982 ==="
  python3 scripts/mock_gemini_web_sidecar.py 4982 &
  SIDECAR_PID="$!"
  sleep 0.4
else
  echo "=== [2/4] Detected existing live Gemini Web Sidecar on 127.0.0.1:4982! ==="
fi

echo "=== [3/4] Starting ./build/lexweir serve -c config/policy.gemini-web.yaml (127.0.0.1:3425) ==="
./build/lexweir serve -c config/policy.gemini-web.yaml &
GATEWAY_PID="$!"
sleep 0.4

echo ""
echo "--- Test A: ZCode -> LexWeir (/agent/zcode/v1/chat/completions) -> Gemini Web Sidecar ---"
curl -sS -N -X POST "127.0.0.1:3425/agent/zcode/v1/chat/completions" \
  -H "Content-Type: application/json" \
  -H "Authorization: Bearer sk-zcode-paid-token-must-not-leak" \
  -d '{
    "model": "gemini-2.5-pro",
    "stream": true,
    "messages": [{"role": "user", "content": "Read AGENTS.md"}],
    "tools": [{"type": "function", "function": {"name": "read_file", "parameters": {"type": "object"}}}]
  }'
echo ""

echo "--- Test B: Claude Code -> LexWeir (/agent/claude/v1/messages) -> Gemini Web Sidecar ---"
curl -sS -N -X POST "127.0.0.1:3425/agent/claude/v1/messages" \
  -H "Content-Type: application/json" \
  -H "x-api-key: sk-ant-paid-token-must-not-leak" \
  -d '{
    "model": "claude-sonnet-4-5",
    "max_tokens": 1024,
    "stream": true,
    "messages": [{"role": "user", "content": "Read AGENTS.md"}],
    "tools": [{"name": "read_file", "input_schema": {"type": "object"}}]
  }'
echo ""

echo "--- Test C: Security Fence (@confidential code blocked 403 fail_closed on Web Sidecar!) ---"
curl -sS -i -X POST "127.0.0.1:3425/agent/zcode/v1/chat/completions" \
  -H "Content-Type: application/json" \
  -d '{"messages":[{"role":"user","content":"// @confidential\nfloat ComputeDropRate();"}]}'
echo ""

echo "--- Test D: Gateway Health & Live Shimmed Metrics (/healthz) ---"
curl -sS "127.0.0.1:3425/healthz"
echo ""
