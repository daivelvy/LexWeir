#pragma once

#include "audit/audit_record.hpp"
#include "core/secure_zero.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace lexweir::audit {

inline constexpr std::uint32_t kAuditChainSchemaVersion = 1;
inline constexpr std::size_t kAuditKeyBytes = 32;
inline constexpr std::string_view kAuditMetaChainKeyPrefix = "chain:";
inline constexpr std::string_view kGenesisPrevHmacHex =
    "0000000000000000000000000000000000000000000000000000000000000000";
inline constexpr std::string_view kZeroSha256Hex =
    "0000000000000000000000000000000000000000000000000000000000000000";

// Canonical tamper-evident audit chain entry (metadata-only; zero source/prompt bodies).
// Locked interface shared by L2 verifier, L4 audit writer/CLI, and downstream MVP 1.2
// control-plane IPC & compliance bundle verification.
struct AuditChainEntry {
  std::uint32_t schema_version{kAuditChainSchemaVersion};
  std::uint64_t chain_seq{0};
  std::uint64_t timestamp_unix_ms{0};
  std::string agent;
  std::string decision;
  std::string reason_code;
  AuditTrustTier routed_tier{AuditTrustTier::kPersonalPaid};
  std::string upstream_id;
  std::uint64_t policy_rev{0};
  std::uint64_t gateway_overhead_us{0};
  std::uint32_t secrets_vaulted_count{0};
  std::uint32_t tokens_saved_estimate{0};
  std::uint16_t http_status{0};
  std::string request_sha256_hex{kZeroSha256Hex};
  std::string prev_hmac_hex{kGenesisPrevHmacHex};
  std::string entry_hmac_hex;
};

enum class AuditVerifyFailure : std::uint8_t {
  kOk = 0,
  kInvalidKey = 1,
  kMalformedJson = 2,
  kInvalidField = 3,
  kNonCanonicalFormat = 4,
  kPrevHmacMismatch = 5,
  kSequenceMismatch = 6,
  kHmacMismatch = 7,
};

[[nodiscard]] constexpr std::string_view audit_verify_failure_label(
    AuditVerifyFailure code) noexcept {
  switch (code) {
    case AuditVerifyFailure::kOk:
      return "ok";
    case AuditVerifyFailure::kInvalidKey:
      return "invalid_key";
    case AuditVerifyFailure::kMalformedJson:
      return "malformed_json";
    case AuditVerifyFailure::kInvalidField:
      return "invalid_field";
    case AuditVerifyFailure::kNonCanonicalFormat:
      return "non_canonical_format";
    case AuditVerifyFailure::kPrevHmacMismatch:
      return "prev_hmac_mismatch";
    case AuditVerifyFailure::kSequenceMismatch:
      return "sequence_mismatch";
    case AuditVerifyFailure::kHmacMismatch:
      return "hmac_mismatch";
  }
  return "unknown";
}

struct AuditChainVerifyOptions {
  std::uint64_t expected_start_seq{1};
  std::string expected_initial_prev_hmac_hex{kGenesisPrevHmacHex};
};

struct AuditChainVerifyResult {
  bool chain_intact{false};
  std::uint64_t verified_records{0};
  std::uint64_t first_chain_seq{0};
  std::uint64_t last_chain_seq{0};
  std::string first_entry_hmac_hex;
  std::string last_entry_hmac_hex;
  std::uint64_t broken_chain_seq{0};
  std::size_t broken_line_number{0};  // 1-based physical line number
  AuditVerifyFailure failure_code{AuditVerifyFailure::kOk};
  std::string failure_reason;
  std::string expected_prev_hmac_hex;
  std::string actual_prev_hmac_hex;
  std::string expected_entry_hmac_hex;
  std::string actual_entry_hmac_hex;
};

// Pure L2 cryptographic primitives (zero I/O, zero mutex, secure_zero stack scrub).
[[nodiscard]] std::string sha256_hex(std::string_view data);
[[nodiscard]] std::string hmac_sha256_hex(std::span<const std::uint8_t> key,
                                          std::string_view message);
[[nodiscard]] bool constant_time_equal(std::string_view a,
                                       std::string_view b) noexcept;
[[nodiscard]] bool is_lowercase_hex_64(std::string_view sv) noexcept;

// Formats / parses RocksDB `cf_audit_meta` lexicographically ordered chain keys:
//   "chain:<20-digit zero-padded seq>"
[[nodiscard]] std::string format_audit_chain_seq_key(std::uint64_t chain_seq);
[[nodiscard]] bool parse_audit_chain_seq_key(std::string_view key,
                                             std::uint64_t& seq_out) noexcept;

// Enforces strict zero-source-code / metadata-only invariants on AuditChainEntry.
[[nodiscard]] bool validate_audit_chain_entry_metadata(const AuditChainEntry& entry,
                                                       std::string& error_out);

// Converts a fixed-size lock-free AuditDecisionRecord into an unsigned AuditChainEntry.
[[nodiscard]] AuditChainEntry make_audit_chain_entry(
    const AuditDecisionRecord& record,
    std::uint64_t chain_seq,
    std::string_view prev_hmac_hex = kGenesisPrevHmacHex);

// Deterministic canonical JSON of metadata payload fields (excluding prev_hmac_hex and
// entry_hmac_hex) sorted lexicographically by key.
[[nodiscard]] std::string canonical_audit_record_json(const AuditChainEntry& entry);

// Computes HMAC_SHA256(K_audit, entry.prev_hmac_hex || canonical_audit_record_json(entry)).
[[nodiscard]] std::string compute_audit_entry_hmac_hex(
    std::span<const std::uint8_t> audit_key,
    const AuditChainEntry& entry);

// Validates metadata + key + prev_hmac_hex and populates entry.prev_hmac_hex & entry_hmac_hex.
[[nodiscard]] bool sign_audit_chain_entry(std::span<const std::uint8_t> audit_key,
                                          std::string_view prev_hmac_hex,
                                          AuditChainEntry& entry,
                                          std::string& error_out);

// Serializes a signed AuditChainEntry to a deterministic single-line canonical JSONL record
// (all 17 keys in lexicographical order, zero extra whitespace).
[[nodiscard]] std::string serialize_audit_chain_entry_jsonl(
    const AuditChainEntry& entry);

// Strictly parses one JSONL line into AuditChainEntry (rejecting duplicate/unknown/missing
// keys, invalid types, invalid Trust-Tier values/labels, and non-hex digests).
[[nodiscard]] bool parse_audit_chain_entry_jsonl(std::string_view line,
                                                 AuditChainEntry& entry_out,
                                                 AuditVerifyFailure& failure_code_out,
                                                 std::string& error_out);

// Single-source-of-truth streaming verifier shared by verify_audit_chain(),
// verify_audit_chain_entries(), and L4 `lexweir audit-verify` file streaming.
// Physically scrubs the internal copy of K_audit on destruction.
class AuditChainStreamVerifier {
 public:
  explicit AuditChainStreamVerifier(std::span<const std::uint8_t> audit_key,
                                    const AuditChainVerifyOptions& options = {});
  AuditChainStreamVerifier(const AuditChainStreamVerifier&) = delete;
  AuditChainStreamVerifier& operator=(const AuditChainStreamVerifier&) = delete;
  ~AuditChainStreamVerifier();

  // Verifies the next physical JSONL line (without trailing '\n').
  // Returns true if the chain remains intact after this line; false on the first break.
  [[nodiscard]] bool verify_line(std::string_view line);

  [[nodiscard]] bool has_failed() const noexcept { return failed_; }
  [[nodiscard]] AuditChainVerifyResult finish() const;

 private:
  std::array<std::uint8_t, kAuditKeyBytes> key_{};
  bool key_valid_{false};
  std::uint64_t expected_seq_{1};
  std::string expected_prev_hmac_{kGenesisPrevHmacHex};
  std::size_t current_line_number_{0};
  bool failed_{false};
  AuditChainVerifyResult result_{};
};

// Pure zero-I/O full-chain verification over an in-memory JSONL payload.
// Empty input ("") is treated cleanly as an intact empty chain (verified_records == 0).
[[nodiscard]] AuditChainVerifyResult verify_audit_chain(
    std::string_view jsonl_content,
    std::span<const std::uint8_t> audit_key,
    const AuditChainVerifyOptions& options = {});

// Pure zero-I/O verification over ordered JSONL lines (e.g. scanned from cf_audit_meta).
[[nodiscard]] AuditChainVerifyResult verify_audit_chain_entries(
    std::span<const std::string> jsonl_lines,
    std::span<const std::uint8_t> audit_key,
    const AuditChainVerifyOptions& options = {});

// Lock-free bounded Multi-Producer Single-Consumer (MPSC) ring buffer for passing
// fixed-size AuditDecisionRecord metadata from data-plane workers to the L4 single-writer
// audit consumer (zero mutexes, zero heap allocations per push/pop).
template <std::size_t Capacity = 1024>
class AuditDecisionRing {
  static_assert((Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0),
                "AuditDecisionRing Capacity must be a power of two >= 2");

 public:
  AuditDecisionRing() noexcept {
    for (std::size_t i = 0; i < Capacity; ++i) {
      slots_[i].seq.store(i, std::memory_order_relaxed);
    }
  }

  AuditDecisionRing(const AuditDecisionRing&) = delete;
  AuditDecisionRing& operator=(const AuditDecisionRing&) = delete;

  // Lock-free multi-producer enqueue. Returns false (and increments dropped_count) when full.
  [[nodiscard]] bool try_push(const AuditDecisionRecord& rec) noexcept {
    std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = slots_[pos & kMask];
      const std::size_t seq = slot.seq.load(std::memory_order_acquire);
      const std::ptrdiff_t diff =
          static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
      if (diff == 0) {
        if (enqueue_pos_.compare_exchange_weak(
                pos, pos + 1, std::memory_order_relaxed)) {
          slot.record = rec;
          slot.seq.store(pos + 1, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
      } else {
        pos = enqueue_pos_.load(std::memory_order_relaxed);
      }
    }
  }

  // Single-consumer dequeue. Must only be called by the single background writer thread.
  [[nodiscard]] bool try_pop(AuditDecisionRecord& out) noexcept {
    const std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
    Slot& slot = slots_[pos & kMask];
    const std::size_t seq = slot.seq.load(std::memory_order_acquire);
    const std::ptrdiff_t diff =
        static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1);
    if (diff < 0) {
      return false;
    }
    out = slot.record;
    slot.seq.store(pos + Capacity, std::memory_order_release);
    dequeue_pos_.store(pos + 1, std::memory_order_relaxed);
    return true;
  }

  [[nodiscard]] std::uint64_t dropped_count() const noexcept {
    return dropped_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] std::size_t approximate_size() const noexcept {
    const std::size_t enq = enqueue_pos_.load(std::memory_order_acquire);
    const std::size_t deq = dequeue_pos_.load(std::memory_order_acquire);
    return (enq >= deq) ? (enq - deq) : 0;
  }

  [[nodiscard]] static constexpr std::size_t capacity() noexcept {
    return Capacity;
  }

 private:
  static constexpr std::size_t kMask = Capacity - 1;

  struct alignas(64) Slot {
    std::atomic<std::size_t> seq{0};
    AuditDecisionRecord record{};
  };

  alignas(64) std::atomic<std::size_t> enqueue_pos_{0};
  alignas(64) std::atomic<std::size_t> dequeue_pos_{0};
  alignas(64) std::atomic<std::uint64_t> dropped_{0};
  std::array<Slot, Capacity> slots_{};
};

}  // namespace lexweir::audit
