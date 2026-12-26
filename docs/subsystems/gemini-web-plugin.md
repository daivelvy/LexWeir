# Subsystem Contract: Managed `gemini-web` Sidecar Plugin Supervisor (`L4`)

- **Owning Source Paths**: [`src/cli/plugin_manager.hpp`](../../src/cli/plugin_manager.hpp), [`src/cli/plugin_manager.cpp`](../../src/cli/plugin_manager.cpp), [`src/cli/main.cpp`](../../src/cli/main.cpp)
- **Verification Target**: [`tests/cli/plugin_manager_test.cpp`](../../tests/cli/plugin_manager_test.cpp) (`lexweir.cli.plugin_gemini_web_lifecycle`)
- **Physical Layer**: `L4 src/cli/` (process & filesystem supervisor isolated from `L1A`/`L3` zero-mutex data-plane)

## 1. Purpose & License Isolation

LexWeir integrates `gemini-web` out of the box as a managed local subprocess plugin backed by pinned **MIT-licensed** `gemini-web2api-go` `v4.37.0` prebuilt binaries (`darwin_arm64`, `darwin_amd64`, `linux_arm64`, `linux_amd64`), preserving Apache-2.0 distribution compatibility and requiring zero Python, Node.js, or headless Chromium installations.

## 2. Cryptographic Integrity, `ps aux` Secret Isolation & Symlink Defense

- **Pinned SHA-256 Verification**: `install_gemini_web_plugin` and `ManagedSidecarSupervisor::spawn_once` compute a streaming OpenSSL `EVP_sha256()` digest (`O_NOFOLLOW | O_CLOEXEC`) and compare it in constant time (`CRYPTO_memcmp`) against the compiled-in `v4.37.0` release hash before installing or executing `bin/gemini-web2api-go`. Any mismatched download is immediately unlinked (`fail_closed`).
- **`0700` / `0600` Local Vault (`~/.local/share/lexweir/plugins/gemini-web/`)**:
  - Directory verification uses `lstat` (`!S_ISLNK` and `st_uid == geteuid()`).
  - `secrets.json` and `config.json` are written atomically via CSPRNG-suffixed `O_CREAT | O_EXCL | O_NOFOLLOW` `0600` temporary files and wiped in RAM via `~ManagedPluginSecrets()` (`core::secure_zero`).
  - `config.json` locks `"host": "127.0.0.1"` and `"request_timeout_sec": 180`, defaults `"strict_model": false` (avoiding `gemini-web2api-go` `v4.37.0` false `model_downgraded` HTTP `429` lockouts when Gemini Web reports `"Neon High"` / `"Helium"`), and preserves any explicit saved boolean `"strict_model"` value across runtime re-syncs.
- **Zero `argv` Credential Exposure**: `ManagedSidecarSupervisor` passes `API_KEY` and `ADMIN_TOKEN` via a sanitized child environment block (`envp`) to `posix_spawnp` (immediately scrubbed with `core::secure_zero` in the parent) rather than `--api-key` / `--admin-token` command-line flags, keeping `ps aux` / `/proc/<pid>/cmdline` clean.
- **Two-Hop Credential Isolation**: `GatewayServer` strips downstream `ZCode` / `Claude Code` commercial `Authorization` / `x-api-key` headers (RFC 9110 case-insensitive) and injects the internal loopback `Bearer <api_key>` only on local `127.0.0.1` hops.

## 3. CLI & Daemon Supervision Lifecycle

- `lexweir plugin install gemini-web [--proxy <proxy_url> | --clear-proxy] [--from-file <bin>]`: Validates `--proxy` against leading-dash option injection (rejecting `--proxy` combined with `--clear-proxy` with exit code `2`), supports `--clear-proxy` to reset persisted `"proxy"` to `""` and purge any running sidecar's `/admin/api/proxies` entries for direct/TUN mode, downloads (via `posix_spawnp` `/usr/bin/curl`) or copies the platform binary, verifies SHA-256, and initializes `0600` runtime files.
- `lexweir plugin login gemini-web [--clipboard | --cookie-file <file>] [--authuser 0..9] [--proxy <proxy_url> | --clear-proxy]`: Reads interactive TTY cookie input via RAII `TermiosRawLineGuard` (`ICANON | ECHO` disabled, 65536-byte cap) to avoid macOS 1024-byte `MAX_CANON` truncation and terminal echo exposure, or reads directly from the macOS clipboard via `--clipboard` (`pipe` + `FD_CLOEXEC` + `posix_spawn` `/usr/bin/pbpaste`), validates required session cookie keys (`OSID` and `__Secure-1PSID`), ensures the loopback sidecar is running, clears persisted proxy config and SQLite `/admin/api/proxies` rows when `--clear-proxy` is passed, imports the account via `POST /admin/api/cookies`, wipes plaintext buffers with `core::secure_zero`, and lists unlocked Gemini 4 models.
- `lexweir serve` & `lexweir wrap`: Automatically install (if missing), spawn, health-poll (`GET /`), crash-heal with exponential backoff (`200ms..3200ms`), reconcile port/state across `SIGHUP` reloads, and cleanly terminate (`SIGTERM` -> `SIGKILL` fallback) the managed sidecar.

## 4. Thinking-Tier Ceilings (`v4.37.0` `web_channel`) vs. External Web2API Upstreams

- The pinned `gemini-web2api-go` `v4.37.0` sidecar uses Gemini Web's `web_channel` protocol, where model selection is fixed to standard web session tiers and does not expose configurable extended `xhigh`/`high` `reasoning_effort` overrides on the wire.
- When downstream Agents (such as ZCode with `reasoning_effort: "xhigh"` or `"high"`) target an external compatible Web2API upstream that supports `processSession` High thinking (via `reasoning_effort: "high"`, `-thinking` model aliases, or `@think=high` model suffixes), configure `reasoning_override_model`, `reasoning_model_suffix`, and `reasoning_effort_max` on the route in `policy.yaml` (see [`docs/subsystems/agent-wiring-and-routing.md`](agent-wiring-and-routing.md)). Both `tool_mode: native` and `tool_mode: xml_shim` preserve upstream `reasoning_content` / `reasoning` and `usage.completion_tokens_details.reasoning_tokens` losslessly.

