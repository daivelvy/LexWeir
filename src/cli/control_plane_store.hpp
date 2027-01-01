#pragma once

#include "audit/audit_chain.hpp"
#include "core/secure_zero.hpp"
#include "policy/agent_router.hpp"
#include "policy/control_plane_protocol.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rocksdb {
class ColumnFamilyHandle;
class CompactionFilter;
class DB;
}  // namespace rocksdb

namespace lexweir::cli {

inline constexpr std::string_view kCfConfig = "cf_config";
inline constexpr std::string_view kCfAuditMeta = "cf_audit_meta";
inline constexpr std::string_view kCfTrafficRedacted = "cf_traffic_redacted";
inline constexpr std::string_view kCfCache = "cf_cache";

// RAII secret buffer that physically wipes memory via core::secure_zero on destruction.
struct ScrubbedSecret {
  std::string value;

  ScrubbedSecret() = default;
  explicit ScrubbedSecret(std::string v) : value(std::move(v)) {}

  ScrubbedSecret(const ScrubbedSecret&) = delete;
  ScrubbedSecret& operator=(const ScrubbedSecret&) = delete;

  ScrubbedSecret(ScrubbedSecret&& other) noexcept : value(std::move(other.value)) {
    other.wipe();
  }
  ScrubbedSecret& operator=(ScrubbedSecret&& other) noexcept {
    if (this != &other) {
      wipe();
      value = std::move(other.value);
      other.wipe();
    }
    return *this;
  }

  void wipe() noexcept {
    if (!value.empty()) {
      core::secure_zero(value.data(), value.size());
      value.clear();
    }
  }

  ~ScrubbedSecret() { wipe(); }
};

enum class MasterKeyMode : std::uint8_t {
  // Production default: macOS Keychain first (via stdin-piped security -i, zero argv
  // secrets; fails closed on non-44/ACL errors), or 0600 local master.key on Linux.
  kSystemKeychainOrLocalFile = 0,
  // Linux / headless deterministic mode: 0600 local master.key file only.
  kLocalFileOnly = 1,
  // Deterministic test mode: caller provides a 32-byte in-memory key.
  kInMemoryForTest = 2,
};

struct KeychainCommandResult {
  bool launched{false};
  int exit_code{-1};
  ScrubbedSecret stdout_text;
};

using KeychainCommandExecutor =
    std::function<KeychainCommandResult(std::string_view stdin_script)>;

enum class ActivePolicyLoadStatus : std::uint8_t {
  kLoaded = 0,
  kNotFound = 1,
  kError = 2,
};

struct ControlPlaneStoreOptions {
  std::string db_dir;
  std::string master_key_file;
  MasterKeyMode master_key_mode{MasterKeyMode::kSystemKeychainOrLocalFile};
  std::array<std::uint8_t, 32> test_master_key{};
  // Optional test hook overriding `/usr/bin/security -i` execution when
  // master_key_mode == kSystemKeychainOrLocalFile.
  KeychainCommandExecutor keychain_executor_for_test{};
  std::uint64_t traffic_redacted_fifo_max_bytes{64ULL * 1024ULL * 1024ULL};
  std::uint32_t cache_default_ttl_sec{3600};
};

// Public credential metadata returned over IPC (NEVER contains plaintext).
struct CredentialMetadata {
  std::string id;
  std::string kind;  // "api_key" or "cookie"
  std::string masked_preview;
  std::int64_t updated_at_ms{0};
};

struct AgentHostingBackupRecord {
  policy::AgentId agent{policy::AgentId::kUnknown};
  std::string target_path;
  bool existed{false};
  std::string original_sha256;
  std::string managed_sha256;
  std::string original_content_b64;
  std::int64_t hosted_at_ms{0};
};

// Produces a masked tail preview (e.g. "****3210") without exposing short secrets.
[[nodiscard]] std::string mask_secret_tail(std::string_view plaintext);

// Computes lowercase 64-hex SHA-256 over arbitrary bytes via OpenSSL EVP.
[[nodiscard]] std::string compute_bytes_sha256_hex(std::string_view data);

// Resolves default ~/.lexweir data directory.
[[nodiscard]] std::string resolve_lexweir_data_dir();

// Zero-plaintext defense-in-depth guards enforced before any cf_traffic_redacted /
// cf_audit_meta write. Rejects PEM private keys, plaintext API keys/tokens
// (sk-, sk-ant-, ghp_, AKIA, AIza, Slack/GitLab, JWT, ConnURI, Bearer, cookies),
// invalid masked_preview values, forbidden raw-body/plaintext JSON keys, oversized
// raw bodies (>16 KiB record or >1024 B single string value), and raw source code.
[[nodiscard]] policy::ControlPlaneErrorCode validate_redacted_traffic_payload_code(
    std::string_view payload,
    std::string& reason_out);
[[nodiscard]] bool validate_redacted_traffic_payload(std::string_view payload,
                                                     std::string& reason_out);
[[nodiscard]] policy::ControlPlaneErrorCode validate_vault_slot_summary(
    const policy::VaultSlotSummary& slot,
    std::string& reason_out);
[[nodiscard]] policy::ControlPlaneErrorCode validate_traffic_trace_summary(
    const policy::TrafficTraceSummary& summary,
    std::string& reason_out);

// Formats reverse-chronological RocksDB key `<reverse_ts_unix_ms>:<reverse_seq_u64>`
// (20-digit zero-padded) so SeekToFirst() yields newest entries first.
[[nodiscard]] std::string format_reverse_trace_key(std::int64_t timestamp_unix_ms,
                                                   std::uint64_t seq);

// Serializes / parses TrafficTraceSummary to/from compact redacted JSON.
[[nodiscard]] std::string serialize_traffic_trace_summary_json(
    const policy::TrafficTraceSummary& summary);
[[nodiscard]] bool parse_traffic_trace_summary_json(
    std::string_view raw_json,
    policy::TrafficTraceSummary& summary_out,
    std::string& error_out);

// Single-writer RocksDB 4-ColumnFamily storage engine exclusively owned by L4 control plane.
// - cf_config:           active policy snapshot, rev, AES-256-GCM credentials, Agent backups
// - cf_audit_meta:       HMAC hash-chained audit metadata index (`chain:<20-digit-seq>`)
// - cf_traffic_redacted: redacted-only summaries with FIFO compaction cap (reserved for MVP 1.1)
// - cf_cache:            TTL-enforced cache with compaction filter expiry (reserved for MVP 1.1)
class ControlPlaneStore {
 public:
  ControlPlaneStore();
  ControlPlaneStore(const ControlPlaneStore&) = delete;
  ControlPlaneStore& operator=(const ControlPlaneStore&) = delete;
  ~ControlPlaneStore();

  [[nodiscard]] bool open(const ControlPlaneStoreOptions& opts, std::string& error_out);
  void close() noexcept;

  [[nodiscard]] bool is_open() const noexcept;
  [[nodiscard]] std::string db_path() const;
  [[nodiscard]] std::vector<std::string> column_family_names() const;
  [[nodiscard]] std::uint64_t traffic_redacted_fifo_max_bytes() const noexcept {
    return opts_.traffic_redacted_fifo_max_bytes;
  }
  [[nodiscard]] std::uint32_t cache_default_ttl_sec() const noexcept {
    return opts_.cache_default_ttl_sec;
  }
  [[nodiscard]] bool using_system_keychain() const noexcept {
    return using_system_keychain_;
  }

  // Active policy snapshot persistence in cf_config
  [[nodiscard]] bool save_active_policy(std::string_view yaml_text,
                                        std::uint64_t rev,
                                        std::string& error_out);
  [[nodiscard]] bool delete_active_policy(std::string& error_out);
  [[nodiscard]] ActivePolicyLoadStatus load_active_policy_status(
      std::string& yaml_out,
      std::uint64_t& rev_out,
      std::string& error_out) const;
  [[nodiscard]] bool load_active_policy(std::string& yaml_out,
                                        std::uint64_t& rev_out,
                                        std::string& error_out) const;

  // Write-only credential vault in cf_config (AES-256-GCM encrypted at rest)
  [[nodiscard]] bool put_credential(std::string_view id,
                                    std::string_view kind,
                                    std::string_view plaintext_secret,
                                    CredentialMetadata& meta_out,
                                    std::string& error_out);
  [[nodiscard]] std::optional<CredentialMetadata> get_credential_meta(
      std::string_view id,
      std::string& error_out) const;
  [[nodiscard]] std::vector<CredentialMetadata> list_credentials(
      std::string& error_out) const;
  [[nodiscard]] bool delete_credential(std::string_view id,
                                       bool& existed_out,
                                       std::string& error_out);

  // Internal daemon-only decryption (never exposed over IPC responses).
  [[nodiscard]] bool decrypt_credential_internal(std::string_view id,
                                                 ScrubbedSecret& secret_out,
                                                 std::string& error_out) const;

  // Reversible Agent hosting backup persistence in cf_config
  [[nodiscard]] bool save_agent_backup(const AgentHostingBackupRecord& record,
                                       std::string& error_out);
  [[nodiscard]] std::optional<AgentHostingBackupRecord> load_agent_backup(
      policy::AgentId agent,
      std::string& error_out) const;
  [[nodiscard]] bool delete_agent_backup(policy::AgentId agent,
                                         std::string& error_out);

  // Tamper-evident audit metadata index in cf_audit_meta (`chain:<20-digit-seq>`)
  [[nodiscard]] policy::ControlPlaneErrorCode put_audit_meta_entry_checked(
      std::string_view key,
      std::string_view json_meta,
      std::string& error_out);
  [[nodiscard]] bool put_audit_meta_entry(std::string_view key,
                                          std::string_view json_meta,
                                          std::string& error_out);
  [[nodiscard]] bool get_audit_meta_entry(std::string_view key,
                                          std::string& value_out,
                                          std::string& error_out) const;
  [[nodiscard]] bool put_audit_chain_entry(const audit::AuditChainEntry& entry,
                                           std::string& error_out);
  [[nodiscard]] bool get_audit_chain_entry(std::uint64_t chain_seq,
                                           std::string& canonical_json_out,
                                           std::string& error_out) const;
  [[nodiscard]] bool list_audit_chain_entries(std::uint64_t start_seq,
                                              std::size_t max_entries,
                                              std::vector<std::string>& entries_out,
                                              std::string& error_out) const;
  [[nodiscard]] bool load_latest_audit_chain_tip(std::uint64_t& last_seq_out,
                                                 std::string& last_hmac_hex_out,
                                                 bool& found_out,
                                                 std::string& error_out) const;

  [[nodiscard]] policy::ControlPlaneErrorCode put_redacted_traffic_summary_checked(
      std::string_view key,
      std::string_view redacted_summary,
      std::string& error_out);
  [[nodiscard]] bool put_redacted_traffic_summary(std::string_view key,
                                                  std::string_view redacted_summary,
                                                  std::string& error_out);
  [[nodiscard]] bool get_redacted_traffic_summary(std::string_view key,
                                                  std::string& value_out,
                                                  std::string& error_out) const;

  // MVP 1.1 / 1.2 structured redacted traffic & audit-meta write/query pipeline:
  // - write_traffic_trace_checked / write_traffic_trace: enforces zero-plaintext guard
  //   (returning kPlaintextLeakBlocked fail_closed on any canary secret / PEM / raw body),
  //   writes <reverse_ts_unix_ms>:<reverse_seq_u64> to cf_traffic_redacted (64 MiB FIFO)
  //   and companion metadata-only JSON to cf_audit_meta in one WriteBatch.
  // - query_traffic_list: supports agent, status category, hide_synthetic & after_seq cursor.
  // - query_traffic_xray_detail: lossless lookup of one trace's MVP 1.2 redaction/restoration/
  //   wipe/slimming summary by seq (Op 9).
  // - query_cost_and_quota_metrics: aggregates 24h/7d/30d x tier|agent|upstream metrics
  //   with conserved 100.00% (10000 bps) ratios and 429 same-tier failover success rate.
  [[nodiscard]] policy::ControlPlaneErrorCode write_traffic_trace_checked(
      const policy::TrafficTraceSummary& summary,
      std::string& error_out);
  [[nodiscard]] bool write_traffic_trace(const policy::TrafficTraceSummary& summary,
                                         std::string& error_out);
  [[nodiscard]] bool query_traffic_list(
      const policy::TrafficListQueryRequest& req,
      policy::TrafficListQueryResponse& resp_out,
      std::string& error_out) const;
  [[nodiscard]] bool query_traffic_xray_detail(
      std::uint64_t seq,
      policy::TrafficXRayDetailResponse& resp_out,
      std::string& error_out) const;
  [[nodiscard]] bool query_cost_and_quota_metrics(
      const policy::CostAndQuotaMetricsRequest& req,
      policy::CostAndQuotaMetricsResponse& resp_out,
      std::string& error_out) const;

  [[nodiscard]] bool put_cache_entry(std::string_view key,
                                     std::string_view value,
                                     std::uint32_t ttl_sec,
                                     std::string& error_out);
  [[nodiscard]] bool get_cache_entry(std::string_view key,
                                     std::string& value_out,
                                     std::string& error_out,
                                     std::int64_t now_unix_ms_override = 0) const;

 private:
  [[nodiscard]] bool load_or_create_master_key(std::string& error_out);
  [[nodiscard]] bool encrypt_secret_aes256_gcm(std::string_view aad,
                                               std::string_view plaintext,
                                               std::string& iv_hex_out,
                                               std::string& ct_hex_out,
                                               std::string& tag_hex_out,
                                               std::string& error_out) const;
  [[nodiscard]] bool decrypt_secret_aes256_gcm(std::string_view aad,
                                               std::string_view iv_hex,
                                               std::string_view ct_hex,
                                               std::string_view tag_hex,
                                               ScrubbedSecret& plaintext_out,
                                               std::string& error_out) const;

  mutable std::mutex mu_;
  ControlPlaneStoreOptions opts_{};
  std::array<std::uint8_t, 32> master_key_{};
  bool master_key_loaded_{false};
  bool using_system_keychain_{false};

  std::unique_ptr<rocksdb::CompactionFilter> cache_ttl_filter_;
  rocksdb::DB* db_{nullptr};
  rocksdb::ColumnFamilyHandle* cf_default_{nullptr};
  rocksdb::ColumnFamilyHandle* cf_config_{nullptr};
  rocksdb::ColumnFamilyHandle* cf_audit_meta_{nullptr};
  rocksdb::ColumnFamilyHandle* cf_traffic_redacted_{nullptr};
  rocksdb::ColumnFamilyHandle* cf_cache_{nullptr};
};

}  // namespace lexweir::cli
