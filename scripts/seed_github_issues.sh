#!/usr/bin/env bash
# Seed LexWeir's Phase 1 task cards and Phase 2 backlog into GitHub Issues.
# Usage:
#   bash scripts/seed_github_issues.sh
#
# Notes:
#   - Safe to re-run for labels (--force).
#   - Checks existing issue titles before creating so duplicate cards are skipped.
set -euo pipefail

GH_BIN="${GH_BIN:-$(command -v gh || echo /opt/homebrew/bin/gh)}"
if [[ ! -x "${GH_BIN}" ]]; then
  echo "Error: gh CLI not found. Install via 'brew install gh' and run 'gh auth login'." >&2
  exit 1
fi

"${GH_BIN}" auth status >/dev/null

ensure_label() {
  local name="$1" color="$2" desc="$3"
  "${GH_BIN}" label create "${name}" --color "${color}" --description "${desc}" --force >/dev/null
}

echo "[1/3] Ensuring GitHub labels..."
ensure_label "ready" "0E8A16" "Card interface locked and ready for parallel worktree pickup"
ensure_label "in-progress" "FBCA04" "Actively claimed in an isolated git worktree"
ensure_label "phase:1" "1D76DB" "Phase 1: Multi-Agent Local Streaming Gateway Proxy"
ensure_label "phase:2" "5319E7" "Phase 2+: Security Vault, AST Slimming & Compliance Routing"
ensure_label "layer:L1A-pipeline" "BFD4F2" "Pure I/O-free data plane (src/pipeline/)"
ensure_label "layer:L1B-policy" "C2E0C6" "Lock-free RCU policy engine (src/policy/)"
ensure_label "layer:L2-audit" "FEF2C0" "Tamper-evident audit metadata (src/audit/)"
ensure_label "layer:L3-net" "F9D0C4" "Shared-Nothing Asio HTTP/TLS proxy (src/net/)"
ensure_label "layer:L4-cli" "D4C5F9" "CLI wrap/serve entrypoints (src/cli/)"
ensure_label "area:security" "B60205" "Security fence, credential scrubbing, or DNS-rebinding guard"
ensure_label "area:protocol-bridge" "006B75" "Cross-protocol streaming translation FSM"
ensure_label "area:web-sidecar" "E99695" "External local Gemini Web sidecar & PromptToolShim"

EXISTING_TITLES="$("${GH_BIN}" issue list --state all --limit 200 --json title --jq '.[].title')"

create_issue() {
  local title="$1" labels="$2" body="$3"
  if printf '%s\n' "${EXISTING_TITLES}" | grep -Fxq "${title}"; then
    echo "  [SKIP] Already exists: ${title}"
    return 0
  fi
  local url
  url="$("${GH_BIN}" issue create --title "${title}" --label "${labels}" --body "${body}")"
  echo "  [CREATED] ${title} -> ${url}"
}

echo "[2/3] Seeding Phase 1 ready task cards (6 cards)..."

create_issue \
  "[Phase 1 / Card 1] Dual-Mode HTTP/TLS Streaming Proxy Core & Backpressure Pool" \
  "ready,phase:1,layer:L3-net" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layer**: `L3 src/net/` (`http_message`, `upstream_pool`, `proxy_session`, `gateway_server`)
- **Decoupled Contract**: Depends on locked [`src/pipeline/pipeline_hook.hpp`](src/pipeline/pipeline_hook.hpp) (`PassThroughHook` fast-path)
- **Target Runtime Doc**: Create `docs/subsystems/streaming-proxy-core.md` in the same PR

## Key Requirements
1. **Dual-Mode Upstream Pool**: Worker-private Keep-Alive pool supporting both cloud TLS 1.3 (OpenSSL with mandatory SNI + cert verification) and local loopback plaintext HTTP (`127.0.0.1` for `Gemini Web` sidecar / intranet `vLLM`).
2. **Header Hygiene & Rewrite**:
   - Rewrite `Host` header to upstream target `host[:port]` and match TLS SNI verbatim.
   - Strip Hop-by-Hop headers (`Connection`, `Keep-Alive`, `Proxy-Authenticate`, `Proxy-Authorization`, `TE`, `Trailer`, `Transfer-Encoding`, `Upgrade`) plus any header nominated by `Connection`.
   - Force `Accept-Encoding: identity` upstream so `L1A` always inspects uncompressed UTF-8 JSON/SSE.
3. **32KB `ChunkArena` Zero-Buffering Backpressure**: Stream response headers immediately (record TTFT), loop `async_read_some` -> `PipelineHook::on_response_chunk` -> `async_write` -> `reset_chunk()`. Zero unbounded write queues or full-body buffering.
4. **Anti Pool-Poisoning**: Return an upstream socket to the pool **only** when `llhttp` fires `on_message_complete` and server did not declare `Connection: close`. On client `Ctrl+C`/abort (`EPIPE`/`ECONNRESET`/`eof`) or mid-stream error, immediately close and discard the upstream socket.
5. **Fail-Closed Upstream Errors**: Return protocol-compatible `502 Bad Gateway` JSON for `IngressProto` on `ECONNREFUSED`/timeout; never fall back to an untrusted endpoint.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Streaming + Zero-Heap: 50 SSE frames >64KB streamed live with 0 global heap allocations inside `ScopedHeapBudgetGuard`.
- [ ] Keep-Alive Reuse: 5 consecutive full requests trigger exactly 1 upstream TCP/TLS handshake.
- [ ] Red #1 (Anti-Poisoning): Comment out mid-stream socket discard; abort after 2 frames and confirm next request fails RED by seeing residual bytes.
- [ ] Red #2 (`Host` Rewrite): Skip `Host` rewrite and confirm mock upstream assertion fails RED.
EOF
)"

create_issue \
  "[Phase 1 / Card 2] Multi-Agent Prefix Router, Auth Stripping & Sidecar Fence" \
  "ready,phase:1,layer:L1B-policy,layer:L2-audit,layer:L3-net,area:security" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layers**: `L1B src/policy/`, `L2 src/audit/`, `L3 src/net/` (routing & auth fence)
- **Target Runtime Doc**: Create/update `docs/subsystems/agent-wiring-and-routing.md` in the same PR

## Key Requirements
1. **Explicit `/agent/<id>` Prefix + Sniffing Fallback**:
   - `zcode` (`/agent/zcode/v1/chat/completions` or `/messages`), `claude` (`/agent/claude/v1/messages`), `codex` (`/agent/codex/v1/responses` or `/chat/completions`), `gemini` (`/agent/gemini/v1beta/models/{m}:streamGenerateContent?alt=sse`), and generic `/v1/...`.
   - Strip `/agent/<id>` prefix for upstream forwarding while preserving **query strings verbatim** (e.g. `?alt=sse`, `?beta=true`).
2. **Cross-Channel Credential Stripping**:
   - `auth_mode: passthrough`: preserve client `Authorization`, `x-api-key`, `anthropic-beta`, `anthropic-version` for same-protocol official upstreams.
   - `auth_mode: replace` / `none` (or any cross-protocol / `web_session_sidecar` route): **unconditionally strip** downstream `Authorization`, `x-api-key`, `x-goog-api-key`, and `anthropic-beta` before injecting upstream credentials (if any).
3. **Trust Tier & `web_session_sidecar` Confidential Fence**:
   - Enforce `kInternalTrusted`, `kEnterpriseZdr`, `kPublicCloud`, and `kWebSessionSidecar`.
   - Hard `fail_closed` block whenever a request marked `@confidential` targets `kWebSessionSidecar`.
4. **Loopback DNS-Rebinding Guard**: When bound to `127.0.0.1`, reject requests with non-local `Host` or external web `Origin` headers.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Red #1 (Auth Isolation): Disable `Authorization` stripping on `local_gemini_web` route and confirm leak test fails RED.
- [ ] Red #2 (DNS Rebinding): Disable `Host`/`Origin` check and confirm cross-origin rebind test fails RED.
- [ ] Red #3 (Confidential Fence): Allow `@confidential` through `kWebSessionSidecar` and confirm fence test fails RED.
EOF
)"

create_issue \
  "[Phase 1 / Card 3] Pure I/O-Free ProtocolBridge FSM (Anthropic <-> OpenAI)" \
  "ready,phase:1,layer:L1A-pipeline,area:protocol-bridge" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layer**: `L1A src/pipeline/protocol_bridge.{hpp,cpp}` (**100% pure I/O-free**, implements `PipelineHook`)
- **Depends On**: Locked [`src/pipeline/pipeline_hook.hpp`](src/pipeline/pipeline_hook.hpp) (can run in parallel with Card 1!)
- **Target Runtime Doc**: Create `docs/subsystems/protocol-bridge.md` in the same PR

## Key Requirements
1. **Zero-Parse Fast-Path**: Bypass completely when `IngressProto == EgressProto` and `tool_mode == native`.
2. **Request Rewrite (Anthropic -> OpenAI)**:
   - Normalize `system` (string or block array) into `messages[0]`, strip `cache_control`.
   - Strip historical `thinking` / `redacted_thinking` blocks (and `signature`) from prior `assistant` turns; emit `content: ""` if empty.
   - Flatten `assistant` mixed `text` + `tool_use` into `content` + `tool_calls` (stringify `input` object into `arguments`).
   - Split `1-to-N` Anthropic `user` `tool_result` blocks into individual `role: "tool"` messages (prefix `"[Tool Error] "` when `is_error == true`), appending remaining `text`/`image` as trailing `role: "user"`.
   - Map `tools` & `tool_choice` (`auto`/`any`->`required`/`none`/`tool`).
3. **Downstream `OpenAiToAnthropicStreamFsm`**:
   - Fixed-size state (no dynamic growth): `SseLineAssembler`, `active_kind` (`kNone`/`kThinking`/`kText`/`kToolUse`), `tool_slots[16]`.
   - Ignore empty initial `delta.content == ""`.
   - Map `reasoning_content` -> `thinking_delta` (+ placeholder `signature_delta` on close).
   - Map `tool_calls[k]` -> `tool_use` + streaming `input_json_delta`; auto-emit `"{}"` if closing a tool call with zero args.
   - **Red-line mapping**: `finish_reason: "tool_calls"` -> `stop_reason: "tool_use"`. Emit clean `message_delta` + `message_stop` on `[DONE]`/EOF.
4. **Symmetric Reverse Bridge**: Support OpenAI request/stream <-> Anthropic upstream.
5. **Arena Allocation**: Build output JSON using `yyjson_mut_doc` backed by `core::ChunkArena` (`yyjson_alc`) — 0 steady-state global heap allocations.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Chunk-split equivalence: Feed mixed `reasoning_content` + `content` + 2 parallel `tool_calls` (with `\"` & UTF-8) + 1 empty-arg `tool_call` in 1, 7, 13, 17 byte chunks.
- [ ] Red #1: Flip `"tool_calls"` -> `"end_turn"` and confirm test fails RED.
- [ ] Red #2: Remove empty-arg `"{}"` fallback and confirm test fails RED.
- [ ] Red #3: Disable `1-to-N` `tool_result` splitting or historical `thinking` stripping and confirm test fails RED.
EOF
)"

create_issue \
  "[Phase 1 / Card 4] Gemini Web PromptToolShim & XmlToolTagInterceptFsm" \
  "ready,phase:1,layer:L1A-pipeline,area:web-sidecar,area:security" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layer**: `L1A src/pipeline/tool_prompt_shim.{hpp,cpp}` (**100% pure I/O-free**, no cookie/browser code in C++)
- **Target Runtime Doc**: Create `docs/subsystems/web-llm-tool-shim.md` in the same PR

## Key Requirements
1. **Process Isolation**: External local plaintext HTTP sidecar (e.g. `gemini-web2api-go` / `gemini-webapi-proxy` at `127.0.0.1:4982/v1`) handles cookies/BotGuard; LexWeir only handles pure text-to-tool shimming.
2. **Request Injection (`rewrite_request`)**:
   - Generate per-request 4-hex random nonce (`<lexw_call_xxxx>` / `</lexw_call_xxxx>` / `<lexw_result_xxxx>`).
   - Inject compact tool schemas into `system` prompt instructing JSON output inside nonce tags.
   - Strip top-level `tools`, `tool_choice`, `parallel_tool_calls`.
   - Fold prior `tool_calls` and `role: "tool"` history into plain-text nonce XML blocks.
3. **4-State `XmlToolTagInterceptFsm`**:
   - `kStreamingText`: fast-path when no `<`; on mismatch (e.g. C++ `#include <iostream>`, `std::vector<std::pair<int, std::string>>`), flush prefix verbatim with zero dropped characters.
   - `kMatchingOpenTag`: 24-byte `hold_buf_` for split `<lexw_ca` + `ll_xxxx>` boundaries.
   - `kCapturingToolPayload`: 64KB cap; on `</lexw_call_xxxx>`, validate `"name"` and `"arguments"` via `simdjson::ondemand` and emit `delta.tool_calls` (chains directly into Card 3 for Claude Code). Fall back to plain text on malformed JSON or >64KB overflow.
   - `on_stream_end()`: flush any dangling `hold_buf_` or unclosed payload; **red-line rewrite**: if `emitted_any_tool_call`, rewrite `"finish_reason": "stop"` -> `"tool_calls"`.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Mixed C++ template angle brackets + tool call across 1..17 byte chunk splits with 0 steady-state heap allocations.
- [ ] Red #1: Remove `finish_reason: "stop" -> "tool_calls"` rewrite and confirm test fails RED.
- [ ] Red #2: Comment out `on_stream_end()` EOF flush on truncated `<lexw_ca` stream and confirm test fails RED.
- [ ] Red #3: Skip `simdjson` validation on broken JSON payload and confirm fallback test fails RED.
EOF
)"

create_issue \
  "[Phase 1 / Card 5] lexweir wrap Zero-Invasion Subprocess Proxy" \
  "ready,phase:1,layer:L4-cli" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layer**: `L4 src/cli/`
- **Target Runtime Doc**: Update `docs/subsystems/agent-wiring-and-routing.md` in the same PR

## Key Requirements
1. **Zero Disk Mutation**: Bind `127.0.0.1:0` (ephemeral port via `getsockname`), construct in-memory env overrides only — **never** modify `~/.claude`, `~/.codex`, or `~/.zcode` files.
2. **Exact Env Prefix Rules**:
   - `claude`: `ANTHROPIC_BASE_URL` pointing to `127.0.0.1:<port>/agent/claude` (**NO** trailing `/v1`).
   - `codex`: `OPENAI_BASE_URL` pointing to `127.0.0.1:<port>/agent/codex/v1` (**WITH** trailing `/v1`).
   - `zcode`: `OPENAI_BASE_URL` pointing to `.../agent/zcode/v1` (plus `ANTHROPIC_BASE_URL` pointing to `.../agent/zcode` for Anthropic mode).
   - `gemini`: `GEMINI_API_BASE_URL` pointing to `.../agent/gemini`.
3. **Native TTY & Signal Forwarding**: Launch via `posix_spawn` preserving full TTY (`SIGWINCH`, colors, keybindings), forward `SIGINT`/`SIGTERM`, flush session summary (requests, bridged count, avg TTFT, bytes) to `stderr` on exit, and propagate child exit code.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Red #1: Add trailing `/v1` to `claude`'s `ANTHROPIC_BASE_URL` and confirm end-to-end test catches `/v1/v1/messages` and fails RED.
EOF
)"

create_issue \
  "[Phase 1 / Card 6] lexweir serve Daemon, rapidyaml Policy & SIGHUP RCU Hot-Reload" \
  "ready,phase:1,layer:L1B-policy,layer:L3-net,layer:L4-cli" \
  "$(cat <<'EOF'
## Scope & Layer
- **Physical Layers**: `L1B src/policy/`, `L3 src/net/`, `L4 src/cli/`
- **Target Runtime Doc**: Update `docs/subsystems/agent-wiring-and-routing.md` in the same PR

## Key Requirements
1. **Config Parsing (`rapidyaml`)**: Parse `policy.yaml` (`listen`, `upstreams` with `protocol`/`tool_mode`/`trust_tier`/`auth_mode`/`base_path_prefix`, `routes` mapping `agent` -> `default_upstream`).
2. **Atomic RCU Hot-Reload on `SIGHUP` (Magpie `TestBrokenFileIsKept`)**:
   - Validate all enum fields and route upstream reference IDs off-thread.
   - On any invalid field or missing reference, log exact line error and **keep the previous immutable `PolicySnapshot`**; in-flight SSE sessions hold their existing `std::shared_ptr<const PolicySnapshot>` until completion.
3. **ZCode Desktop Integration Verification**: Document and verify connecting ZCode Desktop (`~/.zcode/v2/config.json`) to `127.0.0.1:3425/agent/zcode/v1`.

## Break-It-On-Purpose (Red-Green Ablation) Checklist
- [ ] Red #1: Write a broken `policy.yaml` referencing a non-existent upstream ID, disable reference integrity check, and confirm reload guard fails RED.
EOF
)"

echo "[3/3] Seeding Phase 2+ backlog issues (2 epic issues)..."

create_issue \
  "[Phase 2] L1A Security Vault, Two-Layer SSE HoldBackRestorer & Context Slimming" \
  "phase:2,layer:L1A-pipeline,area:security" \
  "$(cat <<'EOF'
## Scope (Backlog — activates after Phase 1 dogfooding closes)
Implement the 5 pure I/O-free data-plane algorithms on top of `PipelineHook`:
1. **`simdjson::ondemand` single-pass zero-copy inspector (`json_inspector.hpp`)** with Copy-on-Write fast-path when no rewrite/compaction/secret is triggered.
2. **3-stage Secret Vault (`secret_vault.hpp`)**: keyword prefilter -> `re2::RE2` capture group -> allowlist + charset-aware Shannon entropy (Hex >= 3.0, Base64/mixed >= 3.6), mapped to fixed 16-byte `__LEXW_SEC_XXXX_` tokens inside `SessionArena` (wiped via `core::secure_zero`).
3. **Two-Layer SSE `HoldBackRestorer` (`sse_restorer.hpp`)**: SSE frame splitter + per-channel 24B `hold_buf_` supporting `text_delta`, `input_json_delta`, `delta.content`, `function.arguments` with JSON quote/backslash re-escaping inside tool-arg streams.
4. **Opt-In `tree-sitter` 1-Hop AST Folder (`ast_folder.hpp`)**: keep focus + 1-hop callers/callees + short getters; fold unrelated functions with line-preserving `[lexweir: line N]` comments.
5. **Diagnostic-Anchor Log Compactor (`log_compactor.hpp`)**: default-on compaction for >4KB `tool_result` outputs keeping head 15, tail 25, and ±12 lines around compiler/test error anchors.

Target runtime docs on merge: `docs/subsystems/secret-vault-sse.md`, `docs/subsystems/context-slimming.md`.
EOF
)"

create_issue \
  "[Phase 2/3] Four-Tier Compliance Routing, HMAC Hash-Chained Audit & 4 Verification Gates" \
  "phase:2,layer:L1B-policy,layer:L2-audit,area:security" \
  "$(cat <<'EOF'
## Scope (Backlog — activates after Phase 2 core operators)
1. **Four-Tier Compliance Routing Matrix**: `kPublicCloud` (Tier 1), `kInternalTrusted` (Tier 2 `vLLM` fail-closed), `kEnterpriseZdr` (Tier 3), `kWebSessionSidecar` (strictly blocked for `@confidential` / protected paths / `.env*` / `.pem`), plus `audit_only: true` rollout mode.
2. **SPSC Metadata-Only HMAC-SHA256 Hash-Chained JSONL Audit**: Log metadata only (never source/prompt bodies), chained via `HMAC_SHA256(K_audit, prev_hmac || canonical(record))` + `lexweir audit-verify <audit.jsonl>`.
3. **4 Automated Gates**: ASan+UBSan 1..17B chunk-split fuzzing, Canary plaintext zero-leak capture test, 2MB anti-ReDoS linear timing test, and P50/P99 subtraction overhead + flat RSS benchmark.

Target runtime docs on merge: `docs/subsystems/compliance-routing-and-audit.md`, `docs/subsystems/verification-gates.md`.
EOF
)"

echo "Done! Current open issues:"
"${GH_BIN}" issue list --state open --limit 20
