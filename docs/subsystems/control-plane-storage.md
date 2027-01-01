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
| `cf_audit_meta` | Structured metadata-only audit decisions written in the same RocksDB `WriteBatch` as `cf_traffic_redacted` (`<reverse_ts_unix_ms>:<reverse_seq_u64>`) and HMAC-SHA256 hash-chained audit metadata index (`chain:<20-digit-zero-padded-seq>`); rejects unredacted PEM private keys and multi-line payloads (see [`compliance-routing-and-audit.md`](compliance-routing-and-audit.md)) | Sync writes on `chain:` keys (ordered sequence scan & tip recovery across restarts); sync-free single-writer batch durability for traffic-linked audit metadata |
| `cf_traffic_redacted` | Redacted-only `TrafficTraceSummary` records keyed by 20-digit zero-padded `<reverse_ts_unix_ms>:<reverse_seq_u64>` (newest-first scans); `validate_redacted_traffic_payload` fails closed on PEM private keys, `sk-`/`sk-ant-`/`ghp_`/`AKIA`/`AIza`/`Bearer`/cookie secrets, forbidden raw-body JSON keys, or raw source code | `kCompactionStyleFIFO` with configurable `max_table_files_size` cap (default 64 MiB) |
| `cf_cache` | Ephemeral metadata cache (reserved for MVP 1.1) | 8-byte `expire_at_unix_ms` envelope enforced on read and dropped during compaction by `CacheTtlCompactionFilter` |

## 3. Write-Only Credential Vault (`cf_config`)

- Credentials (`api_key` or `cookie`) are encrypted with OpenSSL **AES-256-GCM** (12-byte CSPRNG nonce, 16-byte auth tag, AAD = `<id>|<kind>`) before writing into `cf_config`.
- The 256-bit master key is stored in macOS Login Keychain (`lexweir.control_plane.master_key`) via stdin-piped `/usr/bin/security -i` (`FD_CLOEXEC`, zero secrets in `argv`): creation is strictly gated on `exit 44` (`errSecItemNotFound`) without `-U`, so locked Keychains, user denials, ACL mismatches, corrupt entries, or duplicate items fail closed without ever overwriting an existing master key. On Linux/non-macOS hosts (or explicit `MasterKeyMode::kLocalFileOnly`), it uses a `0600` `O_CREAT | O_EXCL | O_NOFOLLOW` local `master.key` file.
- `put_credential` and `list_credentials` IPC responses return only `masked_preview` (`****` + last 4 chars, or `****` for secrets `<= 8` bytes); plaintext never appears in IPC responses, logs, or RocksDB files on disk.
- Internal decryption returns a `ScrubbedSecret` RAII wrapper, and all sensitive IPC frame/token/probe buffers (`raw_line`, socket read buffer, session token staging buffers, probe `Authorization` request, client `session_token_` & `wire_payload`) are physically scrubbed via `core::secure_zero`.

## 4. Local UDS IPC & Reserved Windows Named Pipe Adapter

- `ControlPlaneIpcServer` listens on a local POSIX Unix Domain Socket (default `~/.lexweir/ctl.sock`, `0600` permissions, `FD_CLOEXEC`, refusing non-socket unlink) and exposes `ControlPlaneTransportKind::kWindowsNamedPipe` as the reserved Windows transport adapter boundary. Accepted connections are dispatched to a bounded 4-worker pool so slow clients or `probe_upstream` probes cannot block urgent `set_kill_switch`, `status_query`, or clean `stop()` shutdown.
- **Fail-Closed Authentication**:
  1. Verifies OS peer UID (`getpeereid` on macOS/BSD, `SO_PEERCRED` on Linux) matches the daemon owner UID.
  2. Verifies a 32-byte CSPRNG session token (defaulting to `0600` `<sock_dir>/ctl.token` in both `lexweird` and `lexweir serve --control-plane`, unlinked on stop) via constant-time `CRYPTO_memcmp`.
  - Any foreign-UID, missing-token, or wrong-token frame is rejected with `ControlPlaneErrorCode::kUnauthorized`.
- **Operations Implemented**:
  - `status_query` (returns `listen_host`, `listen_port`, `listen_workers`, `supported_capabilities_mask`, `gateway_overhead_p99_us`, `dropped_trace_count`, full non-secret `upstreams[]` config fields — `host`, `port`, `tls`, `base_path_prefix`, `plugin`, `protocol`, `tool_mode`, `trust_tier`, `auth_mode`, `weight`, `cooldown_sec` plus runtime cooldown state while never exposing `upstream_bearer_token` — and active `routes[]` gated by `include_routes`, defaulting to `include_upstreams`, enabling lossless Studio round-trip publishing), `validate_draft`, `publish_policy` (validates draft + binder, checks optimistic CAS `expected_rev`, persists snapshot + `rev` to `cf_config` and atomic `0600` `policy.yaml` **before** switching `RcuGatewayPolicyManager` with transactional rollback on persistence/CAS failure so live RCU and durable storage never split-brain, and delivers `SIGHUP` when `target_gateway_pid > 0`), `set_kill_switch`, `list_field_permissions`.
  - `query_traffic_list` (Op 7): flushes any queued lock-free `L3` traces through the single `L4` writer and queries `cf_traffic_redacted` in newest-first `<reverse_ts_unix_ms>:<reverse_seq_u64>` scan order with optional `agent`, `status_filter` (`all | blocked | failover_429 | confidential | slow`), `hide_synthetic`, `slow_threshold_ms`, `limit`, and lossless `after_seq` cursor pagination (`next_after_seq = items.back().seq`, resolving the exact RocksDB key of `seq == after_seq` when present and falling back to `seq < after_seq` when evicted), returning full `RouteDecision` metadata, `model_in/out`, `effort_in/out`, `stripped_headers` (header names only), `confidential_rule_kind`, `gateway_overhead_us`, `ttft_ms`, `total_ms`, SSE `usage` counters, request block bytes (`system_bytes`/`tools_bytes`/`history_bytes`/`current_turn_bytes`), `synthetic_self_test`, and `dropped_trace_count`.
  - `query_cost_and_quota_metrics` (Op 8): aggregates `cf_traffic_redacted` over `window` (`24h | 7d | 30d`) and `group_by` (`tier | agent | upstream`) with `hide_synthetic` filtering, returning conserved `100.00%` (`10000` bps) 4-tier Trust-Tier token shares, 429 same-tier failover takeover counts & success rate, window `gateway_overhead_p99_us`, and conserved `100.00%` global + per-Agent `system / tools / history / current_turn` prompt composition breakdowns (pure Token/ratio metrics without mandatory USD unit pricing).
  - `probe_upstream`: zero-inference-token liveness check (`GET /readyz` for `web_session_sidecar` with `404` fallback to `/v1/models`; `GET <base_path_prefix>/models` over HTTP/TLS 1.3 via `UpstreamPool` for API upstreams).
  - `put_credential`, `list_credentials`, `delete_credential`.
  - `agent_hosting_preview`, `agent_hosting_apply`, `agent_hosting_status`, `agent_hosting_restore`.
- **Zero-Blocking `L3 -> L4` Redacted Trace Pipeline**:
  - `GatewayServer` collects fixed-size, trivially copyable `RedactedTraceEvent` summaries on the `L3` data plane (zero mutexes, zero steady-state heap allocations; lock-free monotonic non-decreasing `timestamp_unix_ms` clamping across workers; `gateway_overhead_us` excludes upstream dial and response-wait I/O; query-string secret parameters are redacted to `[REDACTED]`) and pushes them into a bounded lock-free MPSC ring (`src/core/lock_free_ring.hpp`).
  - When the ring is full under burst concurrency, `L3` never blocks and drops non-critical trace events while incrementing `dropped_trace_count` atomically.
  - `ControlPlaneIpcServer` enables trace emission on `start()` and runs a dedicated single-writer background thread (plus pre-query flush) that validates every payload via `validate_redacted_traffic_payload` before writing `cf_traffic_redacted` and `cf_audit_meta`.
- **Startup & CLI Robustness**:
  - Both `lexweird` and `lexweir serve --control-plane` load persisted policy from `cf_config` when `-c` is omitted, distinguishing `kNotFound` (fallback to default policy) from real RocksDB read/corruption errors (`kError`, fail-closed exit `1`), and sync `SIGHUP` hot-reloads back into `cf_config`. `lexweird --gateway-pid` strictly requires a positive integer (exit `2` on invalid values).

## 5. Opt-In Reversible Agent Hosting

- Default `lexweir wrap` zero-disk-mutation behavior is unchanged; Agent hosting is strictly **Opt-In**.
- Supported targets:
  - `ZCode`: `~/.zcode/v2/config.json` (`openaiBaseUrl` -> `.../agent/zcode/v1`, `anthropicBaseUrl` -> `.../agent/zcode`)
  - `Claude Code`: `~/.claude/settings.json` (`env.ANTHROPIC_BASE_URL` -> `.../agent/claude`)
  - `Codex`: `~/.codex/config.toml` (`openai_base_url` -> `.../agent/codex/v1`)
  - `Gemini CLI`: `~/.gemini/settings.json` (`env.GEMINI_API_BASE_URL` -> `.../agent/gemini`)
- Lifecycle guarantees:
  1. `preview_agent_hosting` generates an exact unified diff without touching disk.
  2. `apply_agent_hosting` persists original raw bytes (base64) + `original_sha256` + `managed_sha256` to `cf_config` **before** atomically writing (`O_CREAT | O_EXCL | O_NOFOLLOW` + `rename`, rejecting symlinks); if atomic write fails during re-hosting, `cf_config` rolls back to the previous backup record (preserving `managed` state instead of false `drift`). Non-object existing `"env"` JSON fields (such as `"env": null`) are replaced cleanly without emitting duplicate `"env"` keys.
  3. `inspect_agent_hosting_status` hashes the live file with SHA-256 and reports `unmanaged`, `managed`, or `drift` if external edits changed the file; re-applying while in `drift` fails closed (`revision_conflict`) unless `force_overwrite_drift` is explicitly set.
  4. `restore_agent_hosting` restores the exact backed-up bytes (or unlinks if the file did not originally exist), verifies `restored_sha256 == original_sha256`, and removes the backup record from `cf_config`.
