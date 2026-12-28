# Subsystem Contract: Personal Control Plane (`lexweird`), RocksDB 4-CF Storage & Reversible Agent Hosting (`L4`)

- **Owning Source Paths**:
  - [`src/cli/control_plane_store.hpp`](../../src/cli/control_plane_store.hpp), [`src/cli/control_plane_store.cpp`](../../src/cli/control_plane_store.cpp)
  - [`src/cli/agent_hosting.hpp`](../../src/cli/agent_hosting.hpp), [`src/cli/agent_hosting.cpp`](../../src/cli/agent_hosting.cpp)
  - [`src/cli/control_plane_ipc.hpp`](../../src/cli/control_plane_ipc.hpp), [`src/cli/control_plane_ipc.cpp`](../../src/cli/control_plane_ipc.cpp)
  - [`src/cli/lexweird_main.hpp`](../../src/cli/lexweird_main.hpp), [`src/cli/lexweird_main.cpp`](../../src/cli/lexweird_main.cpp)
- **Shared IPC Contract (`L1B`)**: [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp)
- **Verification Targets**: [`tests/cli/control_plane_test.cpp`](../../tests/cli/control_plane_test.cpp) (`lexweir.cli.control_plane_rocksdb_uds_hosting`, `lexweir.cli.lexweird_version_smoke`)
- **Physical Layer**: `L4 src/cli/` (optional build switch `-DLEXWEIR_ENABLE_CONTROL_PLANE=ON`, default `OFF`; zero reverse dependencies from `L0`–`L3`)

## 1. Optional Build Boundary

- Headless gateway builds (`-DLEXWEIR_ENABLE_CONTROL_PLANE=OFF`, default) and fast guard builds (`-DLEXWEIR_GUARDS_ONLY=ON`) compile with zero RocksDB dependency.
- Enabling `-DLEXWEIR_ENABLE_CONTROL_PLANE=ON` (and `vcpkg.json` feature `"control-plane"`) links RocksDB solely into `L4` (`lexweir_control_plane`, `lexweird`, and `lexweir serve --control-plane`).

## 2. Single-Writer RocksDB 4-ColumnFamily Layout

`ControlPlaneStore` owns an exclusive single-writer RocksDB handle (default `~/.lexweir/control-plane.db`, `0700` directory with symlink rejection) with 4 isolated ColumnFamilies:

| ColumnFamily | Purpose | Retention / Compaction Policy |
| :--- | :--- | :--- |
| `cf_config` | Active compiled `policy.yaml` snapshot & `rev`, AES-256-GCM encrypted credentials (`cred:<id>`), and reversible Agent hosting backups (`agent_backup:<agent>`) | Sync writes, durable across restarts |
| `cf_audit_meta` | Structured audit metadata (reserved for MVP 1.1) | Isolated CF created & validated on open |
| `cf_traffic_redacted` | Redacted-only traffic summaries (reserved for MVP 1.1); rejects unredacted PEM private key plaintext | `kCompactionStyleFIFO` with configurable `max_table_files_size` cap (default 64 MiB) |
| `cf_cache` | Ephemeral metadata cache (reserved for MVP 1.1) | 8-byte `expire_at_unix_ms` envelope enforced on read and dropped during compaction by `CacheTtlCompactionFilter` |

## 3. Write-Only Credential Vault (`cf_config`)

- Credentials (`api_key` or `cookie`) are encrypted with OpenSSL **AES-256-GCM** (12-byte CSPRNG nonce, 16-byte auth tag, AAD = `<id>|<kind>`) before writing into `cf_config`.
- The 256-bit master key is stored in macOS Login Keychain (`lexweir.control_plane.master_key`) via stdin-piped `/usr/bin/security -i` (`FD_CLOEXEC`, zero secrets in `argv`), falling back on Linux/headless environments to a `0600` `O_CREAT | O_EXCL | O_NOFOLLOW` local `master.key` file.
- `put_credential` and `list_credentials` IPC responses return only `masked_preview` (`****` + last 4 chars, or `****` for secrets `<= 8` bytes); plaintext never appears in IPC responses, logs, or RocksDB files on disk.
- Internal decryption returns a `ScrubbedSecret` RAII wrapper that wipes memory via `core::secure_zero` on destruction.

## 4. Local UDS IPC & Reserved Windows Named Pipe Adapter

- `ControlPlaneIpcServer` listens on a local POSIX Unix Domain Socket (default `~/.lexweir/ctl.sock`, `0600` permissions, `FD_CLOEXEC`, refusing non-socket unlink) and exposes `ControlPlaneTransportKind::kWindowsNamedPipe` as the reserved Windows transport adapter boundary.
- **Fail-Closed Authentication**:
  1. Verifies OS peer UID (`getpeereid` on macOS/BSD, `SO_PEERCRED` on Linux) matches the daemon owner UID.
  2. Verifies a 32-byte CSPRNG session token (optionally written to `0600` `ctl.token` and unlinked on stop) via constant-time `CRYPTO_memcmp`.
  - Any foreign-UID, missing-token, or wrong-token frame is rejected with `ControlPlaneErrorCode::kUnauthorized`.
- **Operations Implemented**:
  - `status_query`, `validate_draft`, `publish_policy` (validates draft, checks optimistic CAS `expected_rev`, atomically updates `RcuGatewayPolicyManager`, persists snapshot + `rev` to `cf_config`, writes atomic `0600` `policy.yaml` snapshot, and delivers `SIGHUP` when `target_gateway_pid > 0`), `set_kill_switch`, `list_field_permissions`.
  - `probe_upstream`: zero-inference-token liveness check (`GET /readyz` for `web_session_sidecar` with `404` fallback to `/v1/models`; `GET <base_path_prefix>/models` over HTTP/TLS 1.3 via `UpstreamPool` for API upstreams).
  - `put_credential`, `list_credentials`, `delete_credential`.
  - `agent_hosting_preview`, `agent_hosting_apply`, `agent_hosting_status`, `agent_hosting_restore`.

## 5. Opt-In Reversible Agent Hosting

- Default `lexweir wrap` zero-disk-mutation behavior is unchanged; Agent hosting is strictly **Opt-In**.
- Supported targets:
  - `ZCode`: `~/.zcode/v2/config.json` (`openaiBaseUrl` -> `.../agent/zcode/v1`, `anthropicBaseUrl` -> `.../agent/zcode`)
  - `Claude Code`: `~/.claude/settings.json` (`env.ANTHROPIC_BASE_URL` -> `.../agent/claude`)
  - `Codex`: `~/.codex/config.toml` (`openai_base_url` -> `.../agent/codex/v1`)
  - `Gemini CLI`: `~/.gemini/settings.json` (`env.GEMINI_API_BASE_URL` -> `.../agent/gemini`)
- Lifecycle guarantees:
  1. `preview_agent_hosting` generates an exact unified diff without touching disk.
  2. `apply_agent_hosting` persists original raw bytes (base64) + `original_sha256` + `managed_sha256` to `cf_config` **before** atomically writing (`O_CREAT | O_EXCL | O_NOFOLLOW` + `rename`, rejecting symlinks).
  3. `inspect_agent_hosting_status` hashes the live file with SHA-256 and reports `unmanaged`, `managed`, or `drift` if external edits changed the file; re-applying while in `drift` fails closed (`revision_conflict`) unless `force_overwrite_drift` is explicitly set.
  4. `restore_agent_hosting` restores the exact backed-up bytes (or unlinks if the file did not originally exist), verifies `restored_sha256 == original_sha256`, and removes the backup record from `cf_config`.
