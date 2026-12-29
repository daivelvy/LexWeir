# Subsystem Contract: `lexweir wrap`, `lexweir serve` & `lexweird` CLI Entrypoints (`L4`)

- **Owning Source Paths**: [`src/cli/wrap_command.hpp`](../../src/cli/wrap_command.hpp), [`src/cli/wrap_command.cpp`](../../src/cli/wrap_command.cpp), [`src/cli/main.cpp`](../../src/cli/main.cpp), [`src/cli/lexweird_main.hpp`](../../src/cli/lexweird_main.hpp), [`src/cli/lexweird_main.cpp`](../../src/cli/lexweird_main.cpp)
- **Sample Policy & Live Demo**: [`config/policy.gemini-web.yaml`](../../config/policy.gemini-web.yaml), [`scripts/demo_zcode_gemini_web.sh`](../../scripts/demo_zcode_gemini_web.sh)
- **Verification Targets**: [`tests/cli/wrap_command_test.cpp`](../../tests/cli/wrap_command_test.cpp) (`lexweir.cli.wrap_zero_invasion`, `lexweir.cli.binary_version_smoke`), [`tests/cli/control_plane_test.cpp`](../../tests/cli/control_plane_test.cpp) (`lexweir.cli.control_plane_rocksdb_uds_hosting`, `lexweir.cli.lexweird_version_smoke`)
- **Physical Layer**: `L4 src/cli/`

## 1. `lexweir serve` Daemon Mode & Optional Personal Control Plane (`lexweird`)

`lexweir serve [-c config/policy.gemini-web.yaml] [--port 3425] [--sidecar 127.0.0.1:4982] [--audit-only] [--control-plane]` runs the persistent loopback gateway:
- Loads `policy.yaml` into `RcuGatewayPolicyManager` (defaulting to `127.0.0.1:3425` with `workers: 4` -> `local_gemini_web` on `127.0.0.1:4982/v1` with `tool_mode: xml_shim` and `reasoning_effort_max: high` when `-c` is omitted).
- Passing `--audit-only` forces `audit_only = true` on the initial policy and preserves it across `SIGHUP` hot-reloads so self-hosted development on repositories containing security test fixtures logs (`policy_audited_requests`) instead of blocking.
- Reloads `policy.yaml` off-thread on `SIGHUP` (`TestBrokenFileIsKept`), reports `policy_audited_requests` in `/healthz` and the clean-exit summary, and shuts down cleanly on `SIGINT` / `SIGTERM`.
- Point `ZCode Desktop` (`~/.zcode/v2/config.json`) to `127.0.0.1:3425/agent/zcode/v1` and `Claude Code` to `127.0.0.1:3425/agent/claude`.
- When built with `-DLEXWEIR_ENABLE_CONTROL_PLANE=ON` (default `OFF`), passing `--control-plane` (or running the standalone `lexweird` binary) attaches the single-writer RocksDB 4-CF `ControlPlaneStore` and local UDS `ControlPlaneIpcServer` (`~/.lexweir/ctl.sock`, same-UID + session token auth) documented in [`control-plane-storage.md`](control-plane-storage.md). When built with `LEXWEIR_ENABLE_CONTROL_PLANE=OFF`, `--control-plane` fails closed with exit code `2` and zero RocksDB linkage.

## 2. `lexweir wrap` Zero-Disk-Mutation Subprocess Mode

`lexweir wrap [-c <policy.yaml>] [--sidecar 127.0.0.1:4982] [--audit-only] -- <agent-cmd> [args...]`:
1. Starts an in-process `GatewayServer` bound to `127.0.0.1:0` (ephemeral kernel-assigned port via `getsockname`).
2. Injects exact in-memory base-URL overrides (`ANTHROPIC_BASE_URL` without `/v1` for `claude`; `OPENAI_BASE_URL` with `/v1` for `codex`; both for `zcode`; `GEMINI_API_BASE_URL` for `gemini`) without touching `~/.zcode`, `~/.claude`, `~/.codex`, or `~/.gemini` on disk. (Persistent config hosting is strictly Opt-In via the Control Plane IPC.)
3. Spawns the child via `posix_spawnp` preserving native TTY (`SIGWINCH`), forwards signals, stops the listener on exit, and prints live `GatewayServer` request/TTFT/shimmed-tool billing to `stderr`.
