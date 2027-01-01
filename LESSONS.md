# Lessons from Merged & Verified Work

Read this file before changing code.

Each entry records what had to be fixed during implementation, cross-platform verification, or post-merge review:
1. **The Rule** (imperative, concrete, falsifiable).
2. **Why & Evidence** (which file/commit failed, under which compiler/OS/input shape, and what slipped through).
3. **How to Test** (exact assertion or ablation check required).
4. **Frequency (`Seen N×`)** — counts distinct days a review or gate hit this class of failure. A lesson reaching **`Seen 3×`** on separate days is promoted into `docs/code-standards.md` and, whenever machine-checkable, hardened into `tests/guards/`.

## Active Lessons

### Guard C++20 `std::atomic<std::shared_ptr<T>>` with `__cpp_lib_atomic_shared_ptr` because AppleClang `libc++` omits P0718R2

- **Why & Evidence**: `src/policy/policy_snapshot.hpp` (`RcuPolicyStore`) compiled cleanly on Linux GCC 12 (`libstdc++`), which implements the C++20 P0718R2 `std::atomic<std::shared_ptr<T>>` partial specialization. On macOS AppleClang 21 (`libc++`), instantiating `std::atomic<std::shared_ptr<const PolicySnapshot>>` failed with `static_assert(is_trivially_copyable<_Tp>::value)` because `libc++` falls back to primary `std::atomic<T>`.
- **How to Test**:
  - Gate `std::atomic<std::shared_ptr<T>>` on `#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)` with a lock-free `std::atomic_flag` fallback, and compile `policy_snapshot.cpp` inside `-DLEXWEIR_GUARDS_ONLY=ON` so fast macOS/Linux guard builds always type-check every baseline header.
- `Seen 1×` (2026-12-25)

### Filter repo-relative path segments (never absolute `Path.parts`) in directory-walking guards, and assert a non-zero minimum file count

- **Why & Evidence**: When `tests/guards/doc_contract_guard.py` added `".worktrees" not in p.parts` against absolute `Path` objects, running the guard inside a nested worktree (`/Users/.../lexweir/.worktrees/card2-agent-router`) matched `.worktrees` in the worktree's ancestor path and silently filtered out **all** Markdown files (`Verified 0 Markdown files` — false green!).
- **How to Test**:
  - Always inspect `p.relative_to(repo).parts` when excluding subdirectories, and assert `len(scanned_files) >= N` in every file-sweeping guard (both C++ `arch_guard_test.cpp` and Python `doc_contract_guard.py`).
- `Seen 1×` (2026-12-25)

### Prevent compiler heap-elision (`N3664`) and Mach-O symbol hiding in zero-heap budget guards, and mark replacement `operator new`/`delete` `noinline`

- **Why & Evidence**: While bringing up `tests/guards/arena_budget_guard_test.cpp` across Linux GCC 12 (`libstdc++`, ELF) and macOS AppleClang 21 (`libc++`, Mach-O ARM64):
  1. GCC 12 `-O2 -Werror=mismatched-new-delete` rejected an inline replacement `operator delete` calling `std::free` paired with a non-inlined `operator new` inside `std::allocator<char>`.
  2. On macOS AppleClang 21 `-O2`, a naive non-SSO `std::string(128, 'X')` inside the ablation self-test allocated **0 times** because Clang's C++14 `N3664` Heap Allocation Elision eliminated the non-escaping `new`/`delete` pair, and `libc++` also routes aligned/PMR allocations through `operator new(size_t, std::align_val_t)` and `std::pmr::get_default_resource()`. Without the ablation self-test (`AblationProvesGlobalHeapTrapCatchesNonPmrEscape`), the zero-heap gate would have silently degenerated into a false-green pass on macOS.
- **How to Test**:
  - Always mark custom replacement `operator new`/`delete` (including `new[]`/`delete[]` and `std::align_val_t` overloads) `[[gnu::noinline]]` with default symbol visibility, and hook `std::pmr::set_default_resource` in scope.
  - Every zero-allocation guard binary must include a companion negative ablation test that forces an allocation escape through an assembly memory barrier (`escape_to_optimizer`) and asserts `alloc_count() >= 1`.
- `Seen 1×` (2026-12-25)

### Never assume `std::pmr::unsynchronized_pool_resource` deallocation clears secret plaintext; assert residual tail bytes are wiped

- **Why & Evidence**: In `tests/guards/arena_budget_guard_test.cpp` (`SessionArenaZeroHeapAndPhysicalCanaryWipe`), destroying a `std::pmr::string` holding a 43-byte canary secret (`sk-live-CANARY-99887766554433221100-SECRET`) behaved differently across standard libraries: on Linux `libstdc++` the full string remained contiguous in `inline_buf_` after container destruction, whereas on macOS `libc++` `unsynchronized_pool_resource::do_deallocate` overwrote **only the first 8 bytes** with an intrusive free-list pointer while leaving the remaining 35 secret tail bytes (`CANARY-99887766554433221100-SECRET`) exposed in memory until `SessionArena::wipe_and_reset()` executed `core::secure_zero`.
- **How to Test**:
  - Assert full plaintext presence in `raw_inline_view()` **while the PMR container is still alive**.
  - After container destruction and `wipe_and_reset()`, assert that **neither** the full secret **nor** its post-8-byte tail substring survives anywhere in the backing arena buffer under `-O2`/`-O3`.
- `Seen 1×` (2026-12-25)

### Anchor root-only ignore rules like `/core` in `.gitignore` so module directories (`src/core/`) are never silently dropped

- **Why & Evidence**: During Phase 0 initial staging, an unanchored `core` rule in `.gitignore` (intended for Linux core dumps) matched the `src/core/` directory (`arena.hpp`, `arena.cpp`, `secure_zero.hpp`), causing `git add src` to stage 23 files while silently skipping all 3 `L0` core files.
- **How to Test**:
  - Anchor root core-dump patterns as `/core` in `.gitignore`, and always inspect `git show --stat` / file counts after staging new module directories.
- `Seen 1×` (2026-12-25)

### Set `FD_CLOEXEC` on every gateway listener/upstream socket, enforce loopback `Host`/`Origin` before `/healthz`, and join `accept()` workers before `close(listen_fd)`

- **Why & Evidence**: Independent zero-context review of `src/net/gateway_server.cpp` (`feat/card7-live-gateway-e2e`) caught three lifecycle/boundary bugs that unit tests missed:
  1. `configure_stream_fd_nonblocking_nosigpipe` omitted `FD_CLOEXEC`, so `lexweir wrap` starting an in-process `GatewayServer` before `posix_spawnp` leaked `listen_fd_` into child `zcode`/`claude` subprocesses.
  2. `/healthz` was handled prior to `is_loopback_request_allowed()`, exposing gateway metrics across cross-origin browser probes.
  3. `stop()` called `close(listen_fd_)` while worker threads were still inside `poll`/`accept`, risking integer FD reuse races if another thread opened a socket before workers exited.
- **How to Test**:
  - Assert `(fcntl(fd, F_GETFD, 0) & FD_CLOEXEC) != 0` after `configure_stream_fd_nonblocking_nosigpipe`, assert `/healthz` returns `403 dns_rebinding_blocked` on non-loopback `Host`, and teardown listeners strictly via `shutdown(fd, SHUT_RDWR)` -> worker `join()` -> `close(fd)`.
- `Seen 1×` (2026-12-25)

### Pass sidecar credentials via sanitized `envp` (never `argv`), open temp/secret files with `O_CREAT | O_EXCL | O_NOFOLLOW`, and normalize non-streaming JSON to synthetic SSE inside chained `PipelineHook`s

- **Why & Evidence**: Independent zero-context review of `feat/plugin-gemini-web` caught four high-impact issues across `L4`, `L3`, and `L1A`:
  1. Passing `--api-key` and `--admin-token` on `posix_spawnp` `argv` exposed internal sidecar secrets in `ps aux` / `/proc/<pid>/cmdline`, whereas `gemini-web2api-go` `v4.37.0` supports `API_KEY` and `ADMIN_TOKEN` via `envp`.
  2. Opening predictable `<file>.tmp.<pid>` without `O_EXCL | O_NOFOLLOW` or `lstat` `!S_ISLNK` verification left `0600` secret writes vulnerable to local symlink races, and `--proxy` needed a leading-`'-'` check before invoking `/usr/bin/curl`.
  3. Constructing `ProtocolBridgeHook` and `PromptToolShimHook` eagerly on every request allocated `>512KB` `simdjson` buffers even on `GET /v1/models` passthroughs; lazy `std::optional` emplacement avoids all allocations on non-transformed routes.
  4. When `ChainedBridgeAndShimHook` chained `PromptToolShimHook` into `ProtocolBridgeHook` (`Claude Code -> Gemini Web`), a non-streaming JSON response from upstream failed because `ProtocolBridgeHook` expects OpenAI SSE frames (`emit_non_stream_as_sse` converts non-streaming JSON into synthetic SSE frames).
- **How to Test**:
  - Assert leading-`'-'` `--proxy` and symlink plugin directories fail closed in `plugin_manager_test.cpp`; assert uppercase `AUTHORIZATION` header replacement and chained Claude Code non-streaming JSON -> `tool_use` conversion in `gateway_e2e_test.cpp`.
- `Seen 1×` (2026-12-25)

### Disable TTY `ICANON | ECHO` for long cookie pastes on macOS, default `strict_model` to `false` for `gemini-web2api-go v4.37.0`, and purge SQLite `/admin/api/proxies` on `--clear-proxy`

- **Why & Evidence**: Real-device macOS integration of `L4 gemini-web` (`src/cli/plugin_manager.cpp`) surfaced three UX and runtime traps:
  1. macOS TTY canonical mode (`ICANON`) caps line input at `MAX_CANON = 1024` bytes and echoes plaintext into scrollback, causing 3.5KB+ Google cookie pastes in `lexweir plugin login gemini-web` to truncate and hang; an RAII `TermiosRawLineGuard` (`ICANON | ECHO` cleared, 65536-byte cap) plus `--clipboard` (`pipe` + `FD_CLOEXEC` + `posix_spawn` `/usr/bin/pbpaste`) fixes interactive input.
  2. `gemini-web2api-go v4.37.0` with `"strict_model": true` misclassified Gemini Web `20261218+` model labels (`"Neon High"` / `"Helium"`) as `model_downgraded`, returning HTTP `429` and locking accounts for 5 hours; defaulting `"strict_model": false` while preserving any saved boolean value avoids false lockouts.
  3. Switching from a proxy to TUN virtual-NIC direct mode left stale proxy rows in the sidecar's SQLite `proxies` table; `--clear-proxy` must overwrite `config.json` `"proxy": ""` and iterate `GET /admin/api/proxies` -> `DELETE /admin/api/proxies/<id>`.
- **How to Test**:
  - Assert default `"strict_model": false` and preservation of explicit `"strict_model": true` in `tests/cli/plugin_manager_test.cpp` (`StrictModelDefaultsFalseAndPreservesExplicitTrue`).
  - Assert mutually exclusive `--proxy` + `--clear-proxy` returns exit code `2`, `clear_proxy = true` clears `"proxy": ""` and issues `GET /admin/api/proxies` + `DELETE /admin/api/proxies/<id>` against a loopback stub sidecar, and a >4096-byte cookie (`OSID` + `__Secure-1PSID`) imports without 1024-byte truncation.
- `Seen 1×` (2026-12-25)

### Never use `IFS=$'\t'` for nullable fields in shell `read` loops, and isolate loop input on a dedicated FD (`read -u 3`)

- **Why & Evidence**: During live nightly audit of PR #23 via `scripts/agent/review_prep.sh`, `print(f"{num}\t{sha}\t{','.join(hits)}\t{title}")` emitted two adjacent tabs (`\t\t`) whenever a PR touched zero Maintainer Stop-Line files. Because POSIX / Bash `read` classifies `\t` as **IFS whitespace**, adjacent tabs collapsed into one delimiter, shifting `PR_TITLE` into `STOP_HITS`, blanking `title` to `""`, and splitting comma-containing PR titles into bogus `stop_line_hits` entries in `pr-<num>-summary.json`. In addition, iterating `while read ... <<< "$PENDING_LIST"` on FD 0 allowed child commands inside the loop to consume remaining pending PR lines from `stdin`, and passing full `gh pr list` JSON on `sys.argv` risked macOS `ARG_MAX` (`E2BIG`) failures.
- **How to Test**:
  - Delimit structured shell-loop records with a non-whitespace character (`\x1f`, `IFS=$'\x1f'`), iterate over FD 3 (`while IFS=$'\x1f' read -r -u 3 ...; do ... done 3<<< "$PENDING_LIST"`) while binding `</dev/null` on child commands, pass large JSON payloads via environment variables, and run `bash scripts/agent/review_prep_test.sh` (asserting empty `STOP_HITS` + comma-containing title + child `stdin` drain across multiple PRs).
- `Seen 1×` (2026-12-26)

### Apply route model/`reasoning_effort` mapping on same-protocol OpenAI routes and preserve `reasoning_content`/`reasoning` + `usage` inside `PromptToolShimHook`

- **Why & Evidence**: When ZCode sent `reasoning_effort: "xhigh"` over same-protocol `OpenAI Chat -> OpenAI Chat` routes (`tool_mode: native` or `xml_shim`), two silent regressions occurred:
  1. `GatewayServer` only forwarded `override_model` to `ProtocolBridgeHook` (cross-protocol), completely ignoring `override_model` and `reasoning_effort` normalization on same-protocol `OpenAI -> OpenAI` routes (and missing `default` route fallback).
  2. `PromptToolShimHook` dropped `delta.reasoning_content` / `delta.reasoning` whenever an SSE frame also carried `delta.content` or `finish_reason`, dropped `usage` on content-only frames, and dropped `message.reasoning_content` / `message.reasoning` when rewriting non-streaming JSON responses to attach `tool_calls` (or converting non-streaming JSON to synthetic SSE). In addition, built-in `gemini-web2api-go` `v4.37.0` (`web_channel`) does not support extended `xhigh` thinking overrides, requiring explicit route-level mapping (`reasoning_override_model`, `reasoning_model_suffix`, `reasoning_effort_max`) for external `processSession`-capable Web2API upstreams.
- **How to Test**:
  - Assert `OpenAiRequestRewriteHook` maps `xhigh -> high` + `@think=high` / `-thinking` while keeping plain requests on a zero-copy fast path, and assert `PromptToolShimHook` preserves `reasoning_content`, `reasoning`, `tool_calls`, and `usage.completion_tokens_details.reasoning_tokens` across SSE (with `ScopedZeroHeapCheck == 0`) and non-streaming JSON in `tests/pipeline/tool_prompt_shim_test.cpp` and `tests/net/gateway_e2e_test.cpp`.
- `Seen 1×` (2026-12-26)

### Verify `.tar.gz` archive SHA-256 before `tar`, reject unsafe archive members, and bind extracted binaries via a `0600` manifest + `gw_admin` cookie auth

- **Why & Evidence**: Migrating the managed `gemini-web` sidecar from raw single-file binaries (`gemini-web2api-go v4.37.0`) to `.tar.gz` headless CLI releases (`Mag1cFall/Gemini-Web2API v0.2.4`) introduced three subtle failure modes: (1) extracting a `.tar.gz` before verifying its pinned SHA-256 or without inspecting `tar -tzf` members exposes the plugin directory to `..` path traversal and symlink overwrites; (2) checking `GET /` instead of `GET /readyz` (200 ready / 503 pre-login) caused startup polling and pre-login status probes to fail before the first cookie was imported; and (3) leaving legacy `bin/gemini-web2api-go` alongside `bin/gemini-web2api` risked dual-process cookie rotation conflicts.
- **How to Test**:
  - Assert `.tar.gz` SHA-256 mismatch deletes the temp archive before `tar` runs, path-traversal (`../`) tar archives fail closed, extracted `bin/gemini-web2api` tampering fails `verify_installed_gemini_web_binary` via `gemini-web2api.manifest.json`, legacy `bin/gemini-web2api-go` is unlinked on install, `ManagedSidecarSupervisor` passes zero secrets on `argv` while injecting `PROXY_API_KEY` + `ADMIN_PASSWORD` via `envp`, and `login_gemini_web_plugin` authenticates via `POST /api/auth/login` (`gw_admin` cookie) -> `PUT /api/config` -> `POST /api/accounts/import/cookie` in `tests/cli/plugin_manager_test.cpp`.
- `Seen 1×` (2026-12-27)

### Scope `@confidential` fences to source comments with `HTTP 400` diagnostics, drain post-tool shim hallucinations at zero heap, and derive session-stable SipHash-2-4 nonces

- **Why & Evidence**: Self-hosting LexWeir against its own repository and real text-only Web LLM sidecars surfaced three coupled runtime traps across `L1B`, `L1A`, and `L3`:
  1. Naive substring matching of `@confidential` blocked Markdown/prose discussions of security rules, and returning `HTTP 403` caused ZCode to render a generic API-key authentication error instead of surfacing `lexweir fail_closed: confidential_blocked_on_web_sidecar`; meanwhile `audit_only` was parsed in `policy_loader` but never wired into `evaluate_agent_route` or CLI `--audit-only`.
  2. Plain-text Web LLMs often continue generating fabricated `<lexw_result_...>` blocks and self-talk immediately after closing `</lexw_call_xxxx>`, polluting downstream agent tool-call turns unless `PromptToolShimHook` enforces Post-Tool Drain (`kDrainingPostToolHallucination`) while still permitting whitespace-separated parallel `<lexw_call_xxxx>` blocks.
  3. Rotating a fresh per-request random nonce on every turn invalidated upstream multi-turn prefix caching; deriving the 4-hex nonce via pure C++20 SipHash-2-4 (`derive_session_tool_nonce`) keyed by a process-level 128-bit random key over the first `role: "user"` message anchor keeps nonces unpredictable externally while 100% stable across turns in the same session.
- **How to Test**:
  - Assert comment-prefixed `@confidential` (`//`, `/*`, `#`, `--`, `<!--`, `\n *`) and zero-tolerance secrets (`.env.prod`, PEM keys) return `400 confidential_blocked_on_web_sidecar`, Markdown prose citations pass, and `audit_only` allows through while incrementing `policy_audited_requests` in `tests/policy/agent_router_test.cpp` and `tests/net/gateway_e2e_test.cpp`.
  - Assert parallel `<lexw_call_xxxx>` extraction, 100% truncation of post-tool `<lexw_result_...>` hallucinations across 1–17B chunk splits with `ScopedZeroHeapCheck::count() == 0`, and cross-turn SipHash-2-4 nonce stability in `tests/pipeline/tool_prompt_shim_test.cpp`.
- `Seen 1×` (2026-12-26)

### Decouple downstream Keep-Alive idle timeouts from upstream SSE timeouts, drain TTY multi-line paste bursts with `poll(25ms)`, and normalize Firefox/`Copy as cURL` cookies

- **Why & Evidence**: Real-device Electron/ADE and Firefox/macOS dogfooding surfaced three subtle runtime traps across `L3` and `L4` (`src/net/gateway_server.cpp`, `src/cli/plugin_manager.cpp`):
  1. Sharing a single `180s` `io_timeout_ms` for both downstream Keep-Alive request-header reads and slow upstream thinking-model SSE streams allowed idle Electron Keep-Alive connections to pin Shared-Nothing worker threads for 3 minutes; decoupling `keepalive_idle_timeout_ms` (`15s`) from `io_timeout_ms` (`180s`) reclaims idle sockets promptly without cutting off slow reasoning streams.
  2. Exiting POSIX raw-TTY cookie reads on the first `\n`/`\r` caused multi-line Firefox `Cookie` headers and `Copy as cURL` pastes to leak trailing lines back into `zsh` as shell commands; draining subsequent bytes with `poll(..., 25ms)` (capped at `65536B`) and normalizing via `normalize_gemini_web_cookie_input()` keeps the shell clean while scrubbing every intermediate token buffer via `core::secure_zero`.
  3. Running `lexweir plugin install gemini-web --clear-proxy` while the sidecar was stopped cleared `config.json` but left any persisted sidecar runtime proxy config untouched until reconciled; spawning a short-lived `ManagedSidecarSupervisor` when persisted sidecar state exists pushes `PUT /api/config` (`{"proxy":""}`) cleanly before stopping.
- **How to Test**:
  - Assert `GatewayServer(..., io_timeout_ms=2000, keepalive_idle_timeout_ms=80)` serves a `200ms` delayed upstream stream with `200 OK` and reclaims the idle Keep-Alive socket in `< 800ms` (`tests/net/gateway_e2e_test.cpp`).
  - Assert Firefox multi-line Cookie + `curl`/`curl.exe` normalization into `POST /api/accounts/import/cookie`, `read_raw_multiline_paste_from_fd` multi-line drain + `65536B` cap, `workers: 4` default policy, and offline `install --clear-proxy` temporary sidecar sync (`tests/cli/plugin_manager_test.cpp`).
- `Seen 1×` (2026-12-27)

### Never bind OpenSSL TLS sockets via `SSL_set_fd` (`BIO_s_socket`); attach a `MSG_NOSIGNAL`/`SO_NOSIGPIPE` socket BIO so Linux `SSL_write`/`SSL_shutdown` cannot raise `SIGPIPE`

- **Why & Evidence**: Enabling full 12/12 CTest execution on GitHub Actions `ubuntu-latest` (PR #37) crashed `lexweir.net.streaming_proxy_core` with `SIGPIPE***Exception`. `configure_stream_fd_nonblocking_nosigpipe` only sets `SO_NOSIGPIPE` under `#if defined(SO_NOSIGPIPE)` (macOS/BSD only; absent on Linux). While plaintext `write_all_raw_fd` passed `MSG_NOSIGNAL` to `::send`, OpenSSL's `SSL_set_fd` (`BIO_s_socket`) called raw `write()` without `MSG_NOSIGNAL`, killing processes without global `SIG_IGN` whenever `SSL_write` or `SSL_shutdown` raced a peer closing on `Connection: close`.
- **How to Test**:
  - Bind every `SSL*` socket through `lexweir::net::attach_nosigpipe_socket_bio` (custom `BIO_METHOD` using `::send(..., MSG_NOSIGNAL)` on Linux and `SO_NOSIGPIPE` on macOS/BSD, zero `<mutex>`, zero per-write heap) instead of `SSL_set_fd`.
  - Assert `UpstreamConnection::uses_nosigpipe_tls_bio() == true` and verify via a `sigaction(SIGPIPE, ...)` counter that both `SSL_write` and direct `SSL_shutdown` against an abruptly closed `socketpair` peer trigger `0` `SIGPIPE` signals and return `StreamIoStatus::kPeerClosedOrError` (`tests/net/streaming_proxy_test.cpp`).
- `Seen 1×` (2026-12-27)

### Never merge `2>&1` into `gh --json` stdout captures; redirect `stderr` to a temp file for failure diagnostics

- **Why & Evidence**: On real hosts where `gh` (or a `gh` wrapper) emits informational notices such as `hint: if you need to wait for this pull request...` to `stderr` even on exit code `0`, `scripts/agent/merge_pr.sh` (`gh pr view ... --json ... 2>&1`) and `scripts/agent/post_review.sh` (`gh pr view ... --json labels 2>&1`) merged `stderr` into the captured JSON payload, causing `json.loads()` to fail closed with `Expecting value: line 1 column 1` on valid responses.
- **How to Test**:
  - Capture `gh ... --json ...` `stdout` cleanly while redirecting `stderr` to a `mktemp` file cleaned up via `trap`, surfacing the captured `stderr` only on non-zero exit.
  - Emit multi-line `hint: ...` noise on `stderr` alongside valid JSON on `stdout` (exit `0`) in `scripts/agent/merge_pr_test.sh` and `scripts/agent/post_review_test.sh`, asserting clean JSON parsing on exit `0` and fail-closed `stderr` diagnostics on non-zero `gh` exit.
- `Seen 1×` (2026-12-28)

### Hydrate full policy documents (never partial runtime status projections) before full-replacement YAML publish, and assert end-to-end fetch -> single-field edit -> `parse_gateway_policy_yaml` lossless round-trips

- **Why & Evidence**: During PR #54 review of `apps/studio/` (`LocalUdsControlPlaneClient::fetchSnapshot()` + `src/cli/control_plane_ipc.cpp::handle_status_query`), `status_query` projected only runtime summary fields (`id`, `trust_tier`, `weight`, `cooldown_sec`, cooldown state) while omitting `host`, `port`, `tls`, `base_path_prefix`, `plugin`, `protocol`, `tool_mode`, `auth_mode`, `listen_workers`, and `routes[]`. Meanwhile, `LocalUdsControlPlaneClient` fell back to struct defaults (`api.example.com`, `4982`, `defaultDemoAgents()`) and `StudioController::validateAndApplyChanges()` published a full-replacement `policy.yaml`. Because mock ViewModel tests and raw UDS transport tests were isolated from each other, both passed green even though editing a single field against a real `lexweird` daemon clobbered the live policy.
- **How to Test**:
  - Return complete non-secret policy configuration (`listen_workers`, all `upstreams[]` fields without `upstream_bearer_token`, and active `routes[]`) from `status_query`, fail closed in `LocalUdsControlPlaneClient::fetchSnapshot()` if `host` or `routes` is missing, and quote user-editable YAML scalars (`yamlQuote`) so `policy_loader::strip_inline_comment` never truncates `#`.
  - Assert an end-to-end `StudioController` + `LocalUdsControlPlaneClient` test (`fetchSnapshot` -> single-field edit -> `validateAndApplyChanges` -> server `parse_gateway_policy_yaml`) verifies zero field clobbering across custom ports, plugins, `workers`, and `routes[]`, plus `StatusQueryReturnsFullPolicyConfigWithoutSecretsForLosslessRoundTrip` in `tests/cli/control_plane_test.cpp`.
- `Seen 1×` (2026-12-30)

### Keep contiguous allocations inside 16KB SessionArena (`unsynchronized_pool_resource`) small because Linux `libstdc++` pre-allocates multi-block pool slabs that overflow `inline_buf_`

- **Why & Evidence**: In PR #74 (`src/pipeline/secret_vault.cpp`), `SecretVault` constructed `std::pmr::vector<VaultEntry> entries_(session_arena.resource())` and eagerly called `entries_.reserve(32)` (`32 * 32B = 1024B`) against `SessionArena`'s `std::pmr::unsynchronized_pool_resource` (backed by a `16384B` `monotonic_buffer_resource`). On macOS AppleClang `libc++`, the `1024B` pool chunk stayed small enough to fit inside `inline_buf_` (false green locally); on GitHub Actions `ubuntu-latest` GCC `libstdc++`, `_Pool::replenish()` pre-allocated a `>= 16`-block initial slab for the `1024B` bucket (`16384B` + chunk/pool metadata `> 16384B`), immediately spilling over to `SecureTrackingResource` and advancing `monotonic_`'s active buffer onto the heap so even the first `43B` canary secret missed `SessionArena::inline_buf_` (`tests/pipeline/secret_vault_test.cpp:242`).
- **How to Test**:
  - Never issue eager `>= 1KB` contiguous container `reserve()` calls inside `16KB` `SessionArena`; keep the first 8 slot descriptors inline and allocate overflow metadata in small fixed `256B` pages so `SessionArena` only services small secret/page blocks.
  - Assert both `EXPECT_EQ(session_arena.spillover_count(), 0u)` and `ASSERT_TRUE(raw_span_contains(session_arena.raw_inline_view(), secret))` on normal single- and multi-secret sessions in `tests/pipeline/secret_vault_test.cpp`.
- `Seen 1×` (2026-12-31)

### Override `HTTPServer.server_bind()` to skip `socket.getfqdn()` in Python loopback test servers so macOS CI runners never stall on mDNS reverse lookups

- **Why & Evidence**: In PR #87 (`scripts/agent/smoke_playground.sh` and `scripts/agent/smoke_playground_test.sh`), directly instantiating `http.server.ThreadingHTTPServer(("127.0.0.1", ...), ...)` passed quickly on local macOS workstations (false green), but on GitHub Actions `macos-latest` virtualized runners `HTTPServer.server_bind()` unconditionally called `socket.getfqdn("127.0.0.1")`, stalling 5–30 seconds per server bind on `.local` mDNS reverse/forward lookups. Because stub `lexweird` constructed `ThreadingHTTPServer` before creating `ctl.sock`, `smoke_playground_test.sh` Case 1 timed out after 21 seconds waiting for readiness. Additionally, using Python 3.10+ PEP 604 `dict | None` annotations without `from __future__ import annotations` breaks on macOS stock `/usr/bin/python3` (3.9.6).
- **How to Test**:
  - Subclass `ThreadingHTTPServer` (`LoopbackThreadingHTTPServer`) in every Python loopback test server and override `server_bind(self)` to call only `socketserver.TCPServer.server_bind(self)` and set `self.server_name = host or "127.0.0.1"` and `self.server_port = port`, plus include `from __future__ import annotations` and Python 3.9-compatible type annotations.
  - Inject a `PYTHONPATH` `sitecustomize.py` trap in `scripts/agent/smoke_playground_test.sh` (Case 6) that replaces `socket.getfqdn` with an immediate `AssertionError` while recording loaded subprocess PIDs (`>= 2`) to prevent false-green skipping, and run the suite against Python 3.9 when available.
- `Seen 1×` (2027-01-01)

### Materialize `simdjson::dom::object` / `simdjson::dom::array` into a named local variable before iterating in a C++20 range-based `for` loop (`stack-use-after-scope`)

- **Why & Evidence**: Bringing up `-DLEXWEIR_ENABLE_CONTROL_PLANE=ON -DLEXWEIR_ENABLE_ASAN_UBSAN=ON` for Issue #82 immediately aborted `lexweir.cli.control_plane_rocksdb_uds_hosting` with `AddressSanitizer: stack-use-after-scope` inside `simdjson::internal::tape_ref::usable() const`. Both `src/cli/agent_hosting.cpp:354` (`for (auto [ek, ev] : v.get_object().value())`) and `tests/cli/control_plane_test.cpp:1958` (`for (simdjson::dom::element g : doc["groups"].get_array().value())`) iterated directly over the reference returned by `simdjson_result<T>::value()`. Under C++20 (prior to C++23 P2718R0), range-based `for` does not extend the lifetime of temporaries in the initializer subexpression `v.get_object()` / `doc["groups"].get_array()`, destroying the temporary `simdjson_result` before `begin()` executes.
- **How to Test**:
  - Always materialize the container by value (`simdjson::dom::object env_obj = v.get_object().value();` or `simdjson::dom::array arr = doc["groups"].get_array().value();`) before entering a range-based `for` loop.
  - Run `cmake -S . -B build-asan -DLEXWEIR_GUARDS_ONLY=ON -DLEXWEIR_ENABLE_CONTROL_PLANE=ON -DLEXWEIR_ENABLE_ASAN_UBSAN=ON && cmake --build build-asan --parallel && ctest --test-dir build-asan --output-on-failure` (automated nightly in `.github/workflows/nightly-sanitizers.yml`) and assert 0 ASan/UBSan errors across all control-plane and gateway suites.
- `Seen 1×` (2027-01-01)

## Moved to `docs/code-standards.md`

*(Lessons promoted after reaching `Seen 3×` are archived here with promotion date and target guard test name.)*
