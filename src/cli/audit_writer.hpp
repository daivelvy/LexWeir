#pragma once

#include "audit/audit_chain.hpp"
#include "core/secure_zero.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace lexweir::cli {

// RAII 256-bit audit HMAC key buffer physically scrubbed via core::secure_zero.
struct ScrubbedAuditKey {
  std::array<std::uint8_t, audit::kAuditKeyBytes> bytes{};
  bool loaded{false};

  ScrubbedAuditKey() = default;
  ScrubbedAuditKey(const ScrubbedAuditKey&) = delete;
  ScrubbedAuditKey& operator=(const ScrubbedAuditKey&) = delete;

  ScrubbedAuditKey(ScrubbedAuditKey&& other) noexcept
      : bytes(other.bytes), loaded(other.loaded) {
    other.wipe();
  }

  ScrubbedAuditKey& operator=(ScrubbedAuditKey&& other) noexcept {
    if (this != &other) {
      wipe();
      bytes = other.bytes;
      loaded = other.loaded;
      other.wipe();
    }
    return *this;
  }

  ~ScrubbedAuditKey() { wipe(); }

  void wipe() noexcept {
    core::secure_zero(bytes.data(), bytes.size());
    loaded = false;
  }

  [[nodiscard]] std::span<const std::uint8_t> span() const noexcept {
    return loaded ? std::span<const std::uint8_t>(bytes.data(), bytes.size())
                  : std::span<const std::uint8_t>{};
  }
};

enum class AuditKeyMode : std::uint8_t {
  // Production default: macOS Login Keychain first (`lexweir.audit.hmac_key` via
  // stdin-piped `/usr/bin/security -i`, zero argv secrets, creation ONLY on exit 44
  // without `-U`), or 0600 local `audit.key` on Linux.
  kSystemKeychainOrLocalFile = 0,
  // Explicit 0600 local `audit.key` file only (O_CREAT|O_EXCL|O_NOFOLLOW).
  kLocalFileOnly = 1,
  // Deterministic in-memory 32-byte key for tests.
  kInMemoryForTest = 2,
};

struct AuditKeychainCommandResult {
  bool launched{false};
  int exit_code{-1};
  std::string stdout_text;

  ~AuditKeychainCommandResult() {
    if (!stdout_text.empty()) {
      core::secure_zero(stdout_text.data(), stdout_text.size());
      stdout_text.clear();
    }
  }
};

using AuditKeychainExecutor =
    std::function<AuditKeychainCommandResult(std::string_view stdin_script)>;

// Callback wired by L4 control plane to mirror each signed audit record into
// RocksDB `cf_audit_meta` under key `chain:<20-digit-zero-padded-seq>`.
using AuditIndexSinkCallback =
    std::function<bool(std::string_view key,
                       std::string_view canonical_json,
                       std::string& error_out)>;

struct AuditLogWriterOptions {
  // Target JSONL path (must not be a symlink; enforced 0600 permissions).
  std::string audit_jsonl_path;
  // Optional explicit audit key path (defaults to `<audit_jsonl_dir>/audit.key` in local mode).
  std::string audit_key_file;
  AuditKeyMode key_mode{AuditKeyMode::kSystemKeychainOrLocalFile};
  std::array<std::uint8_t, audit::kAuditKeyBytes> test_audit_key{};
  AuditKeychainExecutor keychain_executor_for_test{};
  bool sync_on_write{true};
  AuditIndexSinkCallback index_sink{};
};

// Resolves default ~/.lexweir/audit.jsonl and ~/.lexweir/audit.key paths.
[[nodiscard]] std::string resolve_default_audit_jsonl_path();
[[nodiscard]] std::string resolve_default_audit_key_path();

// Loads a 32-byte K_audit key strictly read-only from a 0600 non-symlink key file.
[[nodiscard]] bool load_audit_key_from_file(std::string_view key_file_path,
                                            ScrubbedAuditKey& key_out,
                                            std::string& error_out);

// Single-writer background audit log consumer:
// - Producers call lock-free `enqueue(AuditDecisionRecord)` (zero mutexes, zero heap).
// - Background single writer drains records in strict sequence, computes
//   HMAC_SHA256(K_audit, prev_hmac || canonical(record)) via L2 `audit_chain`,
//   appends canonical JSONL to `audit.jsonl` (0600, O_NOFOLLOW), and invokes
//   optional `index_sink` (RocksDB `cf_audit_meta` `chain:<20-digit-seq>`).
class AuditLogWriter {
 public:
  AuditLogWriter() = default;
  AuditLogWriter(const AuditLogWriter&) = delete;
  AuditLogWriter& operator=(const AuditLogWriter&) = delete;
  ~AuditLogWriter();

  [[nodiscard]] bool start(const AuditLogWriterOptions& opts,
                           std::string& error_out);
  void stop() noexcept;

  [[nodiscard]] bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  // Lock-free multi-producer enqueue (safe for Shared-Nothing data-plane workers).
  [[nodiscard]] bool enqueue(const audit::AuditDecisionRecord& record) noexcept;

  // Waits until all records enqueued prior to this call have been persisted.
  [[nodiscard]] bool flush(
      std::chrono::milliseconds timeout = std::chrono::milliseconds(5000));

  [[nodiscard]] std::uint64_t written_count() const noexcept {
    return written_count_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t dropped_count() const noexcept {
    return ring_.dropped_count();
  }
  [[nodiscard]] std::uint64_t rejected_count() const noexcept {
    return rejected_count_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t index_error_count() const noexcept {
    return index_error_count_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t last_chain_seq() const noexcept {
    return last_chain_seq_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::string last_entry_hmac_hex() const;
  [[nodiscard]] std::string last_write_error() const;
  [[nodiscard]] bool using_system_keychain() const noexcept {
    return using_system_keychain_;
  }

 private:
  [[nodiscard]] bool load_or_create_audit_key(std::string& error_out);
  void writer_loop() noexcept;
  void persist_record(const audit::AuditDecisionRecord& rec) noexcept;

  AuditLogWriterOptions opts_{};
  ScrubbedAuditKey audit_key_{};
  bool using_system_keychain_{false};
  int audit_fd_{-1};

  audit::AuditDecisionRing<1024> ring_{};
  std::atomic<std::uint64_t> enqueued_count_{0};
  std::atomic<std::uint64_t> processed_count_{0};
  std::atomic<std::uint64_t> written_count_{0};
  std::atomic<std::uint64_t> rejected_count_{0};
  std::atomic<std::uint64_t> index_error_count_{0};
  std::atomic<std::uint64_t> last_chain_seq_{0};
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};

  std::uint64_t next_seq_{1};
  std::string prev_hmac_hex_{audit::kGenesisPrevHmacHex};

  mutable std::mutex state_mu_;
  std::string last_entry_hmac_hex_;
  std::string last_write_error_;
  std::thread writer_thread_;
};

struct AuditVerifyFileOptions {
  // Explicit key file path (read-only; fails closed if missing/symlink/corrupt).
  std::string key_file_path;
  // Force macOS Keychain read-only lookup (`lexweir.audit.hmac_key`).
  bool use_keychain{false};
  // Allow macOS Keychain fallback when no explicit key_file_path or local audit.key exists.
  bool allow_keychain_fallback{true};
  // Optional in-memory key override for deterministic unit tests.
  bool use_in_memory_key{false};
  std::array<std::uint8_t, audit::kAuditKeyBytes> in_memory_key{};
  AuditKeychainExecutor keychain_executor_for_test{};
  bool json_output{false};
};

struct AuditVerifyCliResult {
  // 0 = intact chain (including empty file), 1 = tamper/chain break, 2 = I/O/key/CLI error
  int exit_code{2};
  audit::AuditChainVerifyResult verify{};
  std::string formatted_output;
  std::string error_message;
};

// Offline audit log verification directly reusing L2 `AuditChainStreamVerifier`.
// Fail-closed on symlink targets, non-regular files, missing/corrupt keys, or any tamper.
[[nodiscard]] AuditVerifyCliResult verify_audit_jsonl_file(
    std::string_view audit_jsonl_path,
    const AuditVerifyFileOptions& opts = {});

// CLI entrypoint for `lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]`.
[[nodiscard]] int run_audit_verify_cli_command(int argc, char** argv);

}  // namespace lexweir::cli
