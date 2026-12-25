# Subsystem Contract: Gemini Web Sidecar Isolation & `PromptToolShim` (`L1A`)

- **Owning Source Paths**: [`src/pipeline/tool_prompt_shim.hpp`](../../src/pipeline/tool_prompt_shim.hpp), [`src/pipeline/tool_prompt_shim.cpp`](../../src/pipeline/tool_prompt_shim.cpp)
- **Verification Target**: [`tests/pipeline/tool_prompt_shim_test.cpp`](../../tests/pipeline/tool_prompt_shim_test.cpp) (`lexweir.pipeline.web_tool_shim_fsm`)
- **Physical Layer**: `L1A src/pipeline/` (**100% pure I/O-free**, zero browser/cookie code in C++, zero steady-state global heap allocations)

## 1. Process Isolation Architecture

LexWeir isolates fragile browser session mechanics (`__Secure-1PSID` / `__Secure-1PSIDTS` rotation, BotGuard challenges) in an external local plaintext HTTP sidecar (such as `gemini-web2api-go` or `gemini-webapi-proxy` on `127.0.0.1:4982/v1`) governed by `UpstreamTrustTier::kWebSessionSidecar` (which strips downstream commercial tokens and blocks `@confidential` payloads).

Because text-only web chat endpoints lack native structured Function Calling, `PromptToolShimHook` (`ToolMode::kXmlShim`) transparently bridges tool schemas and streaming XML tags inside `L1A` memory.

## 2. Nonce-Guarded Request Rewriting

- Generates a per-session 4-hex nonce (`<lexw_call_xxxx>` / `</lexw_call_xxxx>` / `<lexw_result_xxxx>`) so repository source files or untrusted web text containing static XML tags cannot spoof tool invocations.
- Compiles `tools` schemas into a compact system instruction suffix, folds prior `assistant.tool_calls` and `role: "tool"` turns into plain-text nonce blocks, and strips top-level `tools`, `tool_choice`, and `parallel_tool_calls`.

## 3. Four-State Streaming Automaton (`XmlToolTagInterceptFsm`)

- **`kStreamingText` & `kMatchingOpenTag`**: Holds at most 15 bytes in `hold_buf_` when `<` appears at a chunk boundary. Any mismatch (such as C++ `#include <iostream>` or `std::vector<std::pair<int, std::string>>`) immediately flushes the held prefix verbatim with zero dropped characters.
- **`kCapturingToolPayload` (64KB cap)**: Accumulates bytes until `</lexw_call_xxxx>`, validates `"name"` and `"arguments"` via pre-allocated `simdjson`, and emits OpenAI `delta.tool_calls` frames (which chain directly into `ProtocolBridgeHook` for `Claude Code`). Malformed JSON or `>64KB` payloads downgrade safely to plain text.
- **EOF Flush & `finish_reason` Override**: Flushes any truncated prefix on stream EOF and rewrites `"finish_reason": "stop"` to `"tool_calls"` whenever `emitted_tool_calls > 0`.
