# Subsystem Contract: SecretVault, Dual-Layer SSE `HoldBackRestorer` & Context Slimming (`L1A`)

- **Owning Source Paths**: [`src/pipeline/json_inspector.hpp`](../../src/pipeline/json_inspector.hpp), [`src/pipeline/json_inspector.cpp`](../../src/pipeline/json_inspector.cpp), [`src/pipeline/secret_vault.hpp`](../../src/pipeline/secret_vault.hpp), [`src/pipeline/secret_vault.cpp`](../../src/pipeline/secret_vault.cpp), [`src/pipeline/sse_restorer.hpp`](../../src/pipeline/sse_restorer.hpp), [`src/pipeline/sse_restorer.cpp`](../../src/pipeline/sse_restorer.cpp), [`src/pipeline/context_slimming.hpp`](../../src/pipeline/context_slimming.hpp), [`src/pipeline/context_slimming.cpp`](../../src/pipeline/context_slimming.cpp)
- **Verification Targets**: [`tests/pipeline/secret_vault_test.cpp`](../../tests/pipeline/secret_vault_test.cpp) (`lexweir.pipeline.secret_vault`), [`tests/pipeline/sse_restorer_test.cpp`](../../tests/pipeline/sse_restorer_test.cpp) (`lexweir.pipeline.sse_restorer`), [`tests/pipeline/context_slimming_test.cpp`](../../tests/pipeline/context_slimming_test.cpp) (`lexweir.pipeline.context_slimming_and_cow`)
- **Physical Layer**: `L1A src/pipeline/` (**100% pure I/O-free**, depends only on `src/core/`, zero `<mutex>`, zero `<regex>`, zero namespace-scope or static eager `RE2` constructors, zero steady-state global heap allocations on SSE chunks)

## 1. Copy-on-Write Request JSON Inspector (`JsonInspector`)

- Performs a single-pass `O(N)` RFC 8259 structural scan over OpenAI Chat, Anthropic Messages, OpenAI Responses, and Gemini GenerateContent request bodies using a fixed 64-level nesting stack (zero heap allocations during scanning; malformed JSON or nesting `> 64` fails cleanly without modifying the buffer).
- Tracks `PayloadSpan` byte offsets `[begin_offset, end_offset)` and `SpanRole` (`kSystemPrompt`, `kUserText`, `kAssistantText`, `kToolUseInput`, `kToolResultOutput`), including out-of-order `"role"` keys and nested Anthropic `tool_result` / `tool_use.input` structures.
- Unescapes JSON string escapes (including `\uXXXX` and UTF-16 surrogate pairs) prior to scanning so escape-obfuscated secrets cannot bypass `SecretVault`.
- **Execution Order**: Runs `ContextSlimmer` first and `SecretVault` second so vaulted placeholders (`__LEXW_SEC_XXXX_`) are never mangled by log compaction or code folding and dropped noise lines do not consume regex scan time.
- **Zero-Copy Fast Path**: When no span is modified, returns `cow_fast_path = true`, `modified = false`, and `output_bytes` aliasing the exact original `request_body` pointer and byte length (`0` output bytes copied). When any span changes, splices only modified spans into `core::ChunkArena` (`cow_fast_path = false`, `metrics.copy_on_write_triggered = true`).

## 2. Three-Stage `SecretVault` & Physical `SessionArena` Wipe

- **Stage 1 (`stage1_secret_prefilter_mask`)**: Single-pass `O(N)` keyword and structural pre-filter producing a rule-group bitmask (`provider prefixes`, `JWT`, `PEM`, `URI://user:pass@`, `Bearer`, `generic assignments`). Clean spans with mask `0` bypass Stage 2 completely zero-copy.
- **Stage 2 (`SecretDetectorEngine`, Google `re2::RE2`)**: Explicitly instantiated non-static compiled `re2::RE2` capture-group rules (strictly linear `O(N)` anti-ReDoS; zero static/global `RE2` construction). Resolves overlapping rule matches deterministically by `(begin asc, span length desc, priority asc)`.
- **Stage 3 (Allowlist & Charset-Aware Shannon Entropy)**:
  - Skips existing `__LEXW_SEC_XXXX_` placeholders, built-in doc/example sentinels (`EXAMPLE`, `PLACEHOLDER`, `YOUR_API_KEY`, etc.), and caller-configured `allowlist_exact` / `allowlist_prefixes`.
  - Classifies candidates into `CharsetClass::kHex`, `CharsetClass::kBase64`, or `CharsetClass::kMixed` and enforces Shannon entropy thresholds: **Hex `>= 3.0`**, **Base64 / mixed `>= 3.6`**.
- **Fixed 16-Byte Placeholders & Exclusive `SessionArena` Storage**:
  - Maps each deduplicated secret to a fixed 16-byte `__LEXW_SEC_XXXX_` slot ID (`O(1)` zero-heap hex-index lookup in `SecretVault::lookup`).
  - Allocates plaintext bytes exclusively inside `core::SessionArena` (16KB inline + `SecureTrackingResource` spillovers), while keeping the first 8 slot descriptors and summaries inline (+ fixed `256B` segmented overflow pages in `SessionArena`) so `std::pmr::unsynchronized_pool_resource` never pre-allocates `>= 1KB` multi-block slabs on Linux `libstdc++`. Both explicit `wipe_session()` and `~SecretVault()` scrub every plaintext slot, descriptor page, and slot summary and reset `SessionArena` via `core::secure_zero`, emitting a zero-plaintext `SecretWipeReceipt`.
  - Exposes zero-plaintext `SecretSlotSummary` records (`slot_id`, `detector_kind`, `charset_class`, `shannon_entropy`, `masked_preview` formatted as `****` + last 4 printable ASCII chars or `****`, `original_byte_len`, `occurrences`) for downstream audit and X-Ray v2 IPC layers.

## 3. Dual-Layer SSE `HoldBackRestorer`

- **Layer 1 (SSE Line Splitter)**: Reassembles upstream SSE lines across arbitrary chunk splits (`1..17B` and beyond) in a fixed `16KB` inline `line_buf_` paired with a pre-padded `simdjson` parse scratch buffer (`parser_.allocate` + warmup once at construction).
- **Layer 2 (4-Channel `24B` `hold_buf_`)**: Maintains independent `24B` holdback states (`ChannelHoldState`, max 15B held prefix) for all four channels:
  1. `text_delta` (Anthropic `delta.text`, single-level JSON escape)
  2. `input_json_delta` (Anthropic `delta.partial_json`, **secondary inner JSON string escape** before outer SSE serialization)
  3. `delta.content` (OpenAI `choices[].delta.content`, single-level JSON escape)
  4. `function.arguments` (OpenAI `choices[].delta.tool_calls[].function.arguments`, **secondary inner JSON string escape** before outer SSE serialization)
- Handles overlapping prefixes (e.g., `___LEXW_SEC_0001_`, `__LEXW_SEC___LEXW_SEC_0001_`) via KMP-equivalent shift without losing matches, passes unknown slot IDs through verbatim, defers Anthropic `event: content_block_delta` headers until any held residual frame from a prior channel or `index` switch is flushed (preserving strict `event:`/`data:` SSE framing even if upstream omits `content_block_stop`), and flushes held bytes ahead of `content_block_stop` / `message_delta` / `message_stop` / `finish_reason` / `data: [DONE]` / EOF (`on_response_end`).
- Steady-state chunk processing allocates exclusively from `core::ChunkArena` (`ArenaJsonWriter` + `std::pmr::vector`) and achieves **0 global heap allocations** when callers invoke `ChunkArena::reset_chunk()` after each frame flush.

## 4. Context Slimming (`LogCompactor` & Strictly Opt-In `AstFoldingHook`)

- **`LogCompactor` (Default-On for `>4KB` logs/stack traces)**: Detects build/test logs and stack traces (`> 4096B`), deduplicates repeated lines, preserves head/tail lines and high-signal error/sanitizer/traceback diagnostics, collapses low-signal middle noise, and leaves non-log prose untouched.
- **Opt-In Semantic/AST Folding (`enable_ast_folding = false` by default, `static_assert`-enforced)**: Never runs unless explicitly opted in. Exposes the pure L1A `AstFoldingHook` interface (ready for future `tree-sitter` integration without adding external dependencies here) plus a built-in `LightweightBraceAstFolder` that preserves `focus_symbol` definitions/references while folding non-focal multi-line function bodies.
- **Fail-Open Lossless Fallback & Token Telemetry**: On unbalanced syntax / parse errors (`kParseError`), hook timeouts (`kTimeout`), exceeded byte/step budgets (`kBudgetExceeded`), or non-shrinking output (`kOutputNotSmaller`), returns the exact original text verbatim and records `tokens_before_estimate`, `tokens_after_estimate`, `tokens_saved_log_compactor`, `tokens_saved_ast_folding`, `log_lines_compacted`, `ast_functions_folded`, `failed_open`, and `fallback_reason`.
