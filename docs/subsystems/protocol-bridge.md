# Subsystem Contract: Pure I/O-Free Cross-Protocol Bridge (`L1A`)

- **Owning Source Paths**: [`src/pipeline/protocol_bridge.hpp`](../../src/pipeline/protocol_bridge.hpp), [`src/pipeline/protocol_bridge.cpp`](../../src/pipeline/protocol_bridge.cpp), [`src/pipeline/arena_json_writer.hpp`](../../src/pipeline/arena_json_writer.hpp)
- **Decoupling Header**: [`src/pipeline/pipeline_hook.hpp`](../../src/pipeline/pipeline_hook.hpp) (`PipelineHook`)
- **Verification Target**: [`tests/pipeline/protocol_bridge_test.cpp`](../../tests/pipeline/protocol_bridge_test.cpp) (`lexweir.pipeline.protocol_bridge_fsm`)
- **Physical Layer**: `L1A src/pipeline/` (**100% pure I/O-free**, zero mutexes, zero steady-state global heap allocations)

## 1. Dual-Track Dispatch & Zero-Parse Fast-Path

`requires_protocol_bridge(IngressProto, EgressProto, ToolMode)` returns `false` whenever downstream and upstream protocols match and `ToolMode::kNative` is active. In that case `L3` binds `PassThroughHook`, avoiding JSON re-serialization and preserving byte-for-byte upstream prompt-cache alignment.

## 2. Request Rewriting (`Anthropic Messages <-> OpenAI Chat`)

- **Anthropic `/v1/messages` -> OpenAI `/v1/chat/completions`**:
  - Normalizes top-level `system` (string or block array) into `messages[0]`, stripping all `cache_control` fields, and injects `"stream_options":{"include_usage":true}` when `stream == true`.
  - Strips historical `thinking` and `redacted_thinking` blocks (including `signature`) from prior `assistant` turns so OpenAI-compatible upstreams (`GLM`, `DeepSeek`, `vLLM`) never reject `400 Bad Request`.
  - Flattens mixed `assistant` `text` + `tool_use` blocks into `content` + `tool_calls` (stringifying `input` JSON objects into `function.arguments`).
  - Splits `1-to-N` parallel `tool_result` blocks inside a single Anthropic `user` message into individual OpenAI `role: "tool"` messages (prepending `"[Tool Error] "` when `is_error == true`), followed by any trailing user `text` or base64 `image_url`.
  - Maps `tool_choice` (`auto` -> `"auto"`, `any` -> `"required"`, `none` -> `"none"`, `tool` -> named function object).
- **Symmetric OpenAI -> Anthropic**: Extracts `system` messages to top-level `system`, coalesces consecutive `role: "tool"` messages back into a single `user` `tool_result` array, and parses `function.arguments` strings back into `tool_use.input` JSON objects.

## 3. Fixed-Size Streaming State Machine (`OpenAiToAnthropicStreamFsm`)

- Reassembles SSE lines across arbitrary TCP chunk boundaries (`1..4096` bytes) in fixed inline storage (`12KB` line buffer + `16` tool slots) and serializes output frames via `ArenaJsonWriter` inside `core::ChunkArena` (`0` global `new`/`malloc` calls per chunk).
- Ignores empty initial `delta.content == ""`, brackets `reasoning_content` into `thinking_delta` + closing `signature_delta`, and streams `tool_calls` as `input_json_delta` (automatically emitting `"{}"` before `content_block_stop` when a tool call closes with zero argument bytes).
- Maps `finish_reason: "tool_calls"` strictly to `stop_reason: "tool_use"` so `Claude Code` continues autonomous tool loops without stalling.
