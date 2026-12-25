# Code Standards & Review Checklist

These rules govern how C++20 code in **LexWeir** is written, verified, reviewed, and released. Rules promoted from `LESSONS.md` (`Seen 3×`) land here and, whenever statically or dynamically enforceable, in `tests/guards/`.

## 1. Architecture & Physical Design (John Lakos Levelization)

1. **Acyclic Physical Dependency Graph**:
   - Every source file must reside inside one of the six levelized subdirectories under `src/`:
     - **L0 `src/core/`**: `std::pmr` arenas (`SessionArena`, `ChunkArena`), `secure_zero`, lock-free ring primitives. Depends on no other `src/` directory.
     - **L1A `src/pipeline/`**: Pure I/O-free data-plane algorithms (`ProtocolBridge`, `PromptToolShim`, `simdjson` inspection, `RE2` + Shannon entropy secret vault, two-layer SSE `HoldBackRestorer`, `tree-sitter` 1-hop folder, diagnostic log compactor). Depends **only** on `src/core/`. Never includes `src/policy/`, `src/audit/`, `src/net/`, or any OS/network/file I/O headers.
     - **L1B `src/policy/`**: `policy.yaml` (`ryml`) parsing, Glob-to-`RE2::Set` compilation, lock-free RCU `RcuPolicyStore`. Depends **only** on `src/core/`. Never includes `src/pipeline/`.
     - **L2 `src/audit/`**: Atomic metrics & HMAC-SHA256 hash-chained JSONL evidence records (metadata only; never logs source code bodies). Depends **only** on `src/core/`.
     - **L3 `src/net/`**: Standalone Asio C++20 coroutines, `llhttp`, dual-mode HTTP / TLS 1.3 (and `nghttp2`) upstream pools, SSE framing integration.
     - **L4 `src/cli/`**: `lexweir wrap` local subprocess proxy and `lexweir serve` daemon entrypoints.
2. **Self-Contained Headers**:
   - Every `src/<module>/<component>.cpp` (except `src/cli/main.cpp`) must `#include "<module>/<component>.hpp"` on its very first `#include` line so missing transitive headers fail immediately at compile time.
3. **Whole-Path Correctness**:
   - Trace every feature end-to-end: `policy.yaml` / CLI option → `PolicySnapshot` field → Worker coroutine decision → upstream header/body transform → SSE stream restoration → `AuditDecisionRecord` JSONL field. One isolated helper passing a unit test does not make the end-to-end path right.

## 2. Memory, Concurrency & Security Discipline

1. **Shared-Nothing Data Plane**:
   - Each worker `std::jthread` owns an independent `asio::io_context` and upstream connection pool. Never introduce `std::mutex`, `std::shared_mutex`, or condition variables into `src/core/`, `src/pipeline/`, or `src/net/`.
   - Policy hot-reload on `SIGHUP` builds a complete immutable `PolicySnapshot` (including precompiled `RE2` automata) off-thread and publishes it atomically via `std::atomic<std::shared_ptr<const PolicySnapshot>>`.
2. **Two-Tier Arena Budget & Physical Zeroing**:
   - Steady-state SSE chunk processing must allocate exclusively from `core::ChunkArena` (32KB inline) and call `reset_chunk()` immediately after each `co_await async_write`, maintaining **0 global heap allocations** and flat RSS over multi-minute streams.
   - Plaintext credentials stored in `core::SessionArena` (16KB inline + `SecureTrackingResource` spillover tracking) must be physically wiped with `core::secure_zero` (`OPENSSL_cleanse` or volatile memory-barrier scrub) before memory returns to the OS or pool.
3. **Linear-Time Parsing & Hostile-Shape Timing**:
   - Standard `<regex>` is banned repo-wide. All pattern matching must use Google `RE2` (`O(N)` automata).
   - Never construct namespace-scope or `static` `RE2` patterns that compile eagerly on every CLI startup (`lexweir wrap` / `--version`).
   - Every parser or state machine handling external payloads (HTTP bodies, JSON, SSE chunks, source files, build logs) must be timed and fuzz-tested against hostile shapes before merge: 2MB repeated prefixes, deep nesting, unclosed `__LEXW_SEC_` or `<lexw_call_` prefixes at stream EOF, and arbitrary 1–17 byte SSE chunk splits across JSON escape sequences (`\"`, `\\`).
4. **Budget Displacement Rule**:
   - When a change pushes stripped binary size toward the 10MB ceiling, gateway hot-path P99 overhead toward 1ms, or inline arena usage past budget, optimize or move existing cost out first. Never cut comments or silently raise a budget threshold to make a test green.

## 3. Testing & "Break It On Purpose" Review Checklist

Tests assert observable behavior and wire contracts, not incidental internal formatting (except where exact byte-for-byte restoration of user code patches is the contract). Before merging any change, verify every item that applies:

- **Run the real suites on `main`**: Rebase/merge onto current `main` and run `bash tests/guards/ablation_verify.sh` plus the touched subsystem's full test & fuzz targets. Reading a diff alone is never a sufficient review.
- **Break it on purpose (Red-Green Ablation)**: Temporarily revert the core fix or break the guarded invariant in 2–3 distinct ways (e.g., shorten `HoldBackRestorer`'s 15-byte holdback buffer, drop `input_json_delta` quote escaping, or inject an escaped heap allocation) and verify the test suite turns **RED**, then restore **GREEN**.
- **Verify real Agent wire protocols**: Test against real `ZCode`, `Claude Code` (`text_delta` + `input_json_delta`), `Codex` (`/v1/responses`), and `Gemini CLI` SSE framing rather than assumed schemas.
- **Check cross-platform C++ behavior**: Verify narrowing conversions, `errno`/socket error codes, and `libstdc++` (Linux) vs `libc++` (macOS ARM64) vs MSVC STL differences.
- **Fail-closed safety**: Confirm that `.pem` / `.env.prod` block rules, confidential code hitting a `web_session_sidecar`, and offline Tier-2 internal model routes fail closed with a protocol-compatible diagnostic rather than falling back to untrusted endpoints.
- **Keep docs synchronized**: Update the owning `docs/subsystems/*.md` contract in the **same commit** whenever observable runtime behavior, configuration fields, or failure semantics change, and verify every linked file path resolves.
