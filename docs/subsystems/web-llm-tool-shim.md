# Subsystem Contract: Gemini Web Sidecar Isolation & `PromptToolShim` (`L1A`)

- **Owning Source Paths**: [`src/pipeline/tool_prompt_shim.hpp`](../../src/pipeline/tool_prompt_shim.hpp), [`src/pipeline/tool_prompt_shim.cpp`](../../src/pipeline/tool_prompt_shim.cpp)
- **Verification Target**: [`tests/pipeline/tool_prompt_shim_test.cpp`](../../tests/pipeline/tool_prompt_shim_test.cpp) (`lexweir.pipeline.web_tool_shim_fsm`), [`tests/net/gateway_e2e_test.cpp`](../../tests/net/gateway_e2e_test.cpp) (`lexweir.net.gateway_zcode_gemini_web_e2e`)
- **Physical Layer**: `L1A src/pipeline/` (**100% pure I/O-free**, zero browser/cookie code in C++, zero steady-state global heap allocations on SSE chunks)

## 1. Process Isolation Architecture

LexWeir isolates browser session mechanics (`__Secure-1PSID` / `__Secure-1PSIDTS` / `OSID` rotation, TLS fingerprint impersonation) inside the managed local sidecar plugin ([`docs/subsystems/gemini-web-plugin.md`](gemini-web-plugin.md), `127.0.0.1:4982/v1`) governed by `UpstreamTrustTier::kWebSessionSidecar` (which strips downstream commercial tokens, injects the local loopback sidecar Bearer key, and blocks `@confidential` payloads).

Because text-only web chat endpoints lack deterministic native Function Calling across model tiers, `PromptToolShimHook` (`ToolMode::kXmlShim`) transparently bridges tool schemas and XML tags inside `L1A` memory.

## 2. Session-Stable SipHash-2-4 Nonce, Multi-Part Content Extraction & Reasoning Mapping

- Derives a session-stable 4-hex nonce (`<lexw_call_xxxx>` / `</lexw_call_xxxx>` / `<lexw_result_xxxx>`) via pure C++20 SipHash-2-4 (`derive_session_tool_nonce(key_k0, key_k1, request_body)`, zero OpenSSL dependency, zero heap allocations) keyed by a process-level 128-bit random key in `GatewayServer` over the first `role: "user"` message anchor (falling back to the first 256 bytes of the body). External inputs cannot predict the nonce, while multi-turn history appends preserve identical tags so upstream prefix caching stays intact.
- Extracts text from both plain string `"..."` and OpenAI multi-part content arrays (`[{"type":"text","text":"..."}]`) across `system`, `assistant`, and `tool` messages so ZCode's multi-part prompts never lose context.
- Compiles `tools` schemas into a compact `[LexWeir Tool Execution Protocol]` system instruction suffix (explicitly instructing the model to stop generating immediately after closing the tool tag and never fabricate `<lexw_result_...>`), folds prior `assistant.tool_calls` and `role: "tool"` turns into plain-text nonce blocks, and strips top-level `tools`, `tool_choice`, and `parallel_tool_calls`.
- Applies `OpenAiRequestRewriteOptions` (`override_model`, `reasoning_override_model`, `reasoning_model_suffix`, `reasoning_effort_max`) in both `PromptToolShimHook` (`tool_mode: xml_shim`) and `OpenAiRequestRewriteHook` (same-protocol `tool_mode: native`). When `override_model` is empty and a request has no `reasoning_effort`, `OpenAiRequestRewriteHook` takes a zero-parse, zero-copy fast path.

## 3. Dual-Mode Response Handling, Post-Tool Drain & Reasoning Stream Preservation

- **Auto-Detected SSE Streaming (`ResponseFormat::kSse`, `XmlToolTagInterceptFsm`)**:
  - **`kStreamingText` & `kMatchingOpenTag`**: Holds at most 15 bytes in `hold_buf_` when `<` appears at a chunk boundary. Any mismatch (such as C++ `#include <iostream>` or `std::vector<std::pair<int, std::string>>`) immediately flushes the held prefix verbatim with zero dropped characters.
  - **`kCapturingToolPayload` (64KB cap)**: Accumulates bytes until `</lexw_call_xxxx>`, validates `"name"` and `"arguments"` via pre-allocated `simdjson`, and emits OpenAI `delta.tool_calls` frames (which chain directly into `ProtocolBridgeHook` for `Claude Code`). Malformed JSON or `>64KB` payloads downgrade safely to plain text when no tool call has been emitted yet.
  - **`kDrainingPostToolHallucination` (Post-Tool Drain)**: Once `emitted_tool_calls > 0`, whitespace-separated parallel `<lexw_call_xxxx>` blocks continue to be extracted, whereas any non-whitespace post-tool prose or fabricated `<lexw_result_...>` prefix transitions immediately into `kDrainingPostToolHallucination` and silently drops all remaining `delta.content` until stream end with 0 steady-state global heap allocations.
  - **Lossless Reasoning & Usage Forwarding (0 Steady-State Heap Allocs)**: Preserves `delta.reasoning_content` and `delta.reasoning` in order via `emit_openai_reasoning_chunk` (allocated solely in `ChunkArena`) even when an upstream chunk combines reasoning with `delta.content` or `finish_reason`, and preserves `usage` (including `completion_tokens_details.reasoning_tokens`) across both finish and inline-usage chunks.
  - **EOF Flush & `finish_reason` Override**: Flushes any truncated prefix on stream EOF (unless already draining post-tool hallucinations) and rewrites `"finish_reason": "stop"` to `"tool_calls"` whenever `emitted_tool_calls > 0`.
- **Non-Streaming JSON (`ResponseFormat::kNonStreamJson`, e.g. ZCode `Test model` Probe)**:
  - When the first non-whitespace byte of a `200 OK` response is `{`, buffers up to `max_json_document_bytes` and either forwards plain chat completions verbatim or rewrites embedded `<lexw_call_xxxx>` blocks inside `choices[0].message.content` into `choices[0].message.tool_calls` with `"finish_reason": "tool_calls"`, applying the same whitespace-only parallel-call rule and Post-Tool Drain truncation while preserving `choices[0].message.reasoning_content`, `choices[0].message.reasoning`, and top-level `usage` (including `completion_tokens_details.reasoning_tokens`) in both direct JSON and synthetic-SSE (`emit_non_stream_as_sse`) modes.
