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

### Decouple downstream Keep-Alive idle timeouts from upstream SSE timeouts, drain TTY multi-line paste bursts with `poll(25ms)`, and purge offline SQLite proxy rows via a temporary sidecar

- **Why & Evidence**: Real-device Electron/ADE and Firefox/macOS dogfooding surfaced three subtle runtime traps across `L3` and `L4` (`src/net/gateway_server.cpp`, `src/cli/plugin_manager.cpp`):
  1. Sharing a single `180s` `io_timeout_ms` for both downstream Keep-Alive request-header reads and slow upstream thinking-model SSE streams allowed idle Electron Keep-Alive connections to pin Shared-Nothing worker threads for 3 minutes; decoupling `keepalive_idle_timeout_ms` (`15s`) from `io_timeout_ms` (`180s`) reclaims idle sockets promptly without cutting off slow reasoning streams.
  2. Exiting POSIX raw-TTY cookie reads on the first `\n`/`\r` caused multi-line Firefox `Cookie` headers and `Copy as cURL` pastes to leak trailing lines back into `zsh` as shell commands; draining subsequent bytes with `poll(..., 25ms)` (capped at `65536B`) and normalizing via `normalize_gemini_web_cookie_input()` keeps the shell clean while supporting `POST /admin/api/cookies/sync` (with `404`/`405` fallback).
  3. Running `lexweir plugin install gemini-web --clear-proxy` while the sidecar was stopped cleared `config.json` but left stale rows inside `data/gemini.db`; spawning a short-lived `ManagedSidecarSupervisor` when `data/gemini.db` exists purges `/admin/api/proxies` cleanly before stopping.
- **How to Test**:
  - Assert `GatewayServer(..., io_timeout_ms=2000, keepalive_idle_timeout_ms=80)` serves a `200ms` delayed upstream stream with `200 OK` and reclaims the idle Keep-Alive socket in `< 800ms` (`tests/net/gateway_e2e_test.cpp`).
  - Assert Firefox multi-line Cookie + `curl`/`curl.exe` normalization, `POST /admin/api/cookies/sync` + `404`/`405` fallback, `read_raw_multiline_paste_from_fd` multi-line drain + `65536B` cap, and offline `install --clear-proxy` temporary sidecar purge (`tests/cli/plugin_manager_test.cpp`).
- `Seen 1×` (2026-12-26)

## Moved to `docs/code-standards.md`

*(Lessons promoted after reaching `Seen 3×` are archived here with promotion date and target guard test name.)*
