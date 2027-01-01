# Subsystem Contract: Tamper-Evident HMAC-SHA256 Audit Chain & Offline CLI Verification (`L2` / `L4`)

- **Owning Source Paths**:
  - `L2` Pure Zero-I/O Audit Core: [`src/audit/audit_record.hpp`](../../src/audit/audit_record.hpp), [`src/audit/audit_record.cpp`](../../src/audit/audit_record.cpp), [`src/audit/audit_chain.hpp`](../../src/audit/audit_chain.hpp), [`src/audit/audit_chain.cpp`](../../src/audit/audit_chain.cpp)
  - `L4` Single-Writer Persistence, RocksDB `cf_audit_meta` Index & CLI Verifier: [`src/cli/audit_writer.hpp`](../../src/cli/audit_writer.hpp), [`src/cli/audit_writer.cpp`](../../src/cli/audit_writer.cpp), [`src/cli/control_plane_store.hpp`](../../src/cli/control_plane_store.hpp), [`src/cli/control_plane_store.cpp`](../../src/cli/control_plane_store.cpp), [`src/cli/main.cpp`](../../src/cli/main.cpp)
- **Verification Targets**:
  - `L2`: [`tests/audit/audit_chain_test.cpp`](../../tests/audit/audit_chain_test.cpp) (`lexweir.audit.hmac_hash_chain`)
  - `L4`: [`tests/cli/audit_cli_test.cpp`](../../tests/cli/audit_cli_test.cpp) (`lexweir.cli.audit_writer_and_verify`), [`tests/cli/control_plane_test.cpp`](../../tests/cli/control_plane_test.cpp) (`lexweir.cli.control_plane_rocksdb_uds_hosting`)
- **Physical Layering Boundary**: `src/audit/` (`L2`) depends **exclusively** on `src/core/` (`L0`) and standard C++20 headers (plus optional `OpenSSL::Crypto` when `LEXWEIR_HAS_OPENSSL=1`), with zero I/O, zero `<mutex>`, and zero dependency on `pipeline`, `policy`, `net`, or `cli`.

## 1. Canonical 4-Tier Trust-Tier Alignment

`AuditTrustTier` (`src/audit/audit_record.hpp`) mirrors the canonical 4-tier numbering in [`src/policy/agent_router.hpp`](../../src/policy/agent_router.hpp) (`UpstreamTrustTier`), locked at compile time via `static_assert` in [`src/cli/audit_writer.cpp`](../../src/cli/audit_writer.cpp):

| Rank | Enum Value | Canonical Label |
| :--- | :--- | :--- |
| `0` | `AuditTrustTier::kLocalPrivate` | `"local_private"` |
| `1` | `AuditTrustTier::kEnterpriseZdr` | `"enterprise_zdr"` |
| `2` | `AuditTrustTier::kPersonalPaid` | `"personal_paid"` |
| `3` | `AuditTrustTier::kWebSessionSidecar` | `"web_session_sidecar"` |

Any audit line carrying a `routed_tier` outside `0..3` or a `routed_tier_label` that disagrees with `routed_tier` fails closed (`AuditVerifyFailure::kInvalidField`).

## 2. Zero-Source-Code Metadata Schema & HMAC-SHA256 Hash Chain (`L2`)

### 2.1 Zero-Source-Code Invariant

- Both `AuditDecisionRecord` (fixed-size trivially copyable struct transported across the lock-free `AuditDecisionRing`) and `AuditChainEntry` carry **structured decision metadata, counters, and SHA-256 digests only**—never raw prompts, source code bodies, cookies, or API keys.
- `validate_audit_chain_entry_metadata()` rejects non-identifier characters, control characters, oversized tokens, raw newlines, and non-64-lowercase-hex digests prior to signing or persistence.

### 2.2 Canonical Serialization & Chained HMAC Formula

- **Genesis Anchor**: For `chain_seq == 1`, `prev_hmac_hex` is `kGenesisPrevHmacHex` (64 lowercase `'0'` hex characters).
- **Canonical Payload (`canonical_audit_record_json`)**: Deterministic compact JSON object with **15 metadata keys sorted lexicographically** (`agent`, `chain_seq`, `decision`, `gateway_overhead_us`, `http_status`, `policy_rev`, `reason_code`, `request_sha256_hex`, `routed_tier`, `routed_tier_label`, `schema_version`, `secrets_vaulted_count`, `timestamp_unix_ms`, `tokens_saved_estimate`, `upstream_id`), zero extraneous whitespace, minimal RFC 8259 string escaping.
- **Chained MAC**:
  $$\text{entry\_hmac\_hex} = \mathrm{HMAC\_SHA256}\!\left(K_{\text{audit}},\; \text{prev\_hmac\_hex} \parallel \mathrm{canonical}(\text{record})\right)$$
- **Canonical JSONL Line (`serialize_audit_chain_entry_jsonl`)**: Single-line compact JSON object containing all **17 keys in lexicographical order** (the 15 metadata keys plus `entry_hmac_hex` and `prev_hmac_hex`).

### 2.3 Single-Source-of-Truth Verification (`verify_audit_chain` / `AuditChainStreamVerifier`)

- `AuditChainStreamVerifier`, `verify_audit_chain(jsonl_content, key, opts)`, and `verify_audit_chain_entries(lines, key, opts)` share one deterministic verification state machine reused verbatim by `lexweir audit-verify` and control-plane storage verification.
- Empty audit input (`0` bytes) is treated cleanly as an intact empty chain (`chain_intact = true`, `verified_records = 0`).
- For each physical line (`1`-based `broken_line_number`), verification enforces in order:
  1. Strict JSON parsing with zero duplicate/unknown/missing keys and metadata/tier validation (`kMalformedJson` / `kInvalidField`).
  2. Byte-for-byte canonical serialization match (`kNonCanonicalFormat`, catching single-byte whitespace or key-order edits).
  3. Constant-time `prev_hmac_hex` hash-chain linkage check (`kPrevHmacMismatch`, recording exact `expected_prev_hmac_hex` and `actual_prev_hmac_hex` on middle-row deletion, genesis deletion, or row reordering).
  4. Strict monotonic sequence check (`kSequenceMismatch`, `chain_seq == expected_seq`).
  5. Constant-time `HMAC-SHA256` verification (`kHmacMismatch`, recording `expected_entry_hmac_hex` and `actual_entry_hmac_hex` on any single-byte field or MAC edit).
- All sensitive HMAC key buffers, SHA-256 internal state, and verifier key copies are physically scrubbed via `core::secure_zero`.

## 3. Lock-Free Consumption, `0600` Append, Key Storage & RocksDB `cf_audit_meta` (`L4`)

- **Lock-Free Producer -> Single-Writer Consumer**: `AuditLogWriter` owns a bounded lock-free MPSC `audit::AuditDecisionRing<1024>`. Callers push fixed-size `AuditDecisionRecord` structs via lock-free `enqueue()` (zero mutexes, zero per-record heap), while one background writer thread sequentially signs, appends to `audit.jsonl`, and mirrors into the optional `index_sink`.
- **Symlink-Safe `0600` Storage & Restart Continuity**:
  - Parent directories are enforced `0700` and non-symlink; `audit.jsonl` is opened with `O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC` and `fchmod(fd, 0600)` after `lstat` `!S_ISLNK && S_ISREG` and owner UID validation.
  - On startup against an existing `audit.jsonl`, `AuditLogWriter::start()` streams the file through `AuditChainStreamVerifier`: intact chains resume seamlessly from `(last_chain_seq + 1, last_entry_hmac_hex)`, while any tampered or corrupt file fails closed without appending.
- **Audit Key (`K_audit`) Protection**: Matches `ControlPlaneStore`'s master key security model—macOS Login Keychain (`lexweir.audit.hmac_key` via stdin-piped `/usr/bin/security -i`, zero `argv` secrets, creation gated strictly on `exit 44` without `-U`, fail-closed on locked/denied/corrupt Keychain states) or `0600` `O_CREAT | O_EXCL | O_NOFOLLOW` local `audit.key`, wrapped in RAII `ScrubbedAuditKey` (`core::secure_zero` on teardown).
- **RocksDB `cf_audit_meta` Index & Zero-Plaintext Guard**: `ControlPlaneStore` indexes each signed canonical JSONL entry synchronously under lexicographically sortable key `chain:<20-digit-zero-padded-seq>` (via `put_audit_chain_entry`, `get_audit_chain_entry`, `list_audit_chain_entries`, `load_latest_audit_chain_tip`) and also writes traffic-linked metadata entries (`secrets_vaulted_count`, `restored_placeholders_count`, `wipe_verified`, `tokens_saved_estimate`) in the same `WriteBatch` as `cf_traffic_redacted` without expanding the 4-CF schema. Every `cf_audit_meta` write runs through `put_audit_meta_entry_checked` (`validate_redacted_traffic_payload_code`), failing closed with `ControlPlaneErrorCode::kPlaintextLeakBlocked (12)` on unredacted PEM private keys, plaintext API keys/tokens (`sk-`/`sk-ant-`/`ghp_`/`AKIA`/`AIza`/JWT/ConnURI/`Bearer`/cookies), forbidden plaintext JSON keys, invalid `masked_preview` fields, oversized single-field values (`>1024B`), or multi-line payloads.
- **ControlPlane IPC Audit Contract Alignment (MVP 1.2)**: [`src/policy/control_plane_protocol.hpp`](../../src/policy/control_plane_protocol.hpp) locks Op `11` (`kQueryAuditChain`), Op `12` (`kVerifyAuditChain`), Op `13` (`kExportComplianceBundle`), `ControlPlaneErrorCode::kAuditChainBroken (11)`, `ControlPlaneErrorCode::kPlaintextLeakBlocked (12)`, `ControlPlaneErrorCode::kUnsupportedCapability (13)`, and `AuditVerifyResult` (`AuditChainVerifyStatus` enum parity with `L2` `audit::AuditVerifyFailure` enforced at compile time via `static_assert` in [`src/cli/control_plane_ipc.cpp`](../../src/cli/control_plane_ipc.cpp)). Until the dedicated compliance export/verify IPC handlers enable `kCapabilityAuditChainVerify` / `kCapabilityComplianceBundleExport`, `ControlPlaneIpcServer` degrades gracefully with `kUnsupportedCapability`.

## 4. Offline CLI Verification (`lexweir audit-verify`)

```bash
lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]
```

- Streams `<audit.jsonl>` directly through `L2` `AuditChainStreamVerifier` in `O(1)` memory.
- **Read-Only Key Resolution**: Never creates a missing key file or Keychain entry. Resolves `--key-file`, `--keychain`, `LEXWEIR_AUDIT_KEY_FILE`, sibling `<dir>/audit.key`, default `~/.lexweir/audit.key`, or (on macOS) read-only Keychain lookup; fails closed if missing, symlinked, wrong-owner, or corrupt.
- **Exit Codes**:
  - `0`: Chain intact (including empty 0-byte `audit.jsonl`).
  - `1`: Chain integrity violation (outputs exact `line`, `chain_seq`, `failure_code`, `reason`, `expected_prev_hmac`, `actual_prev_hmac`, and entry HMAC diagnostics).
  - `2`: Fail-closed usage, I/O, symlink, permission, or missing/corrupt key error.
