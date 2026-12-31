#pragma once

#include "core/arena.hpp"
#include "pipeline/pipeline_types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace re2 {
class RE2;
}

namespace lexweir::pipeline {

inline constexpr std::size_t kSecretPlaceholderLength = 16;  // "__LEXW_SEC_XXXX_"

enum class SecretDetectorKind : std::uint8_t {
  kProviderApiKey = 0,
  kJwtToken = 1,
  kPemPrivateKey = 2,
  kConnectionStringCredential = 3,
  kBearerToken = 4,
  kGenericAssignment = 5,
  kManualRegistration = 6,
};

enum class CharsetClass : std::uint8_t {
  kHex = 0,
  kBase64 = 1,
  kMixed = 2,
};

[[nodiscard]] constexpr std::string_view to_string(SecretDetectorKind kind) noexcept {
  switch (kind) {
    case SecretDetectorKind::kProviderApiKey:
      return "provider_api_key";
    case SecretDetectorKind::kJwtToken:
      return "jwt_token";
    case SecretDetectorKind::kPemPrivateKey:
      return "pem_private_key";
    case SecretDetectorKind::kConnectionStringCredential:
      return "connection_string_credential";
    case SecretDetectorKind::kBearerToken:
      return "bearer_token";
    case SecretDetectorKind::kGenericAssignment:
      return "generic_assignment";
    case SecretDetectorKind::kManualRegistration:
      return "manual_registration";
  }
  return "unknown";
}

[[nodiscard]] constexpr std::string_view to_string(CharsetClass cls) noexcept {
  switch (cls) {
    case CharsetClass::kHex:
      return "hex";
    case CharsetClass::kBase64:
      return "base64";
    case CharsetClass::kMixed:
      return "mixed";
  }
  return "mixed";
}

// Zero-plaintext observability summary for a vaulted secret slot.
// Safe to emit to audit/X-Ray v2 IPC layers; never carries secret plaintext.
struct SecretSlotSummary {
  std::array<char, kSecretPlaceholderLength> slot_id{};
  SecretDetectorKind detector_kind{SecretDetectorKind::kGenericAssignment};
  CharsetClass charset_class{CharsetClass::kMixed};
  double shannon_entropy{0.0};
  std::array<char, 16> masked_preview{};
  std::size_t masked_preview_len{0};
  std::size_t original_byte_len{0};
  std::uint32_t occurrences{0};

  [[nodiscard]] std::string_view slot_id_view() const noexcept {
    return std::string_view(slot_id.data(), slot_id.size());
  }

  [[nodiscard]] std::string_view masked_preview_view() const noexcept {
    return std::string_view(masked_preview.data(), masked_preview_len);
  }
};

// Verifiable teardown receipt emitted when a session's secret mappings are
// physically scrubbed via core::secure_zero.
struct SecretWipeReceipt {
  bool wiped{false};
  std::uint32_t slots_wiped{0};
  std::size_t plaintext_bytes_wiped{0};
  std::size_t arena_inline_bytes_wiped{0};
  std::size_t spillover_blocks_wiped{0};
};

struct SecretVaultConfig {
  double hex_entropy_threshold{3.0};
  double base64_mixed_entropy_threshold{3.6};
  std::uint32_t max_slots{4096};
  bool use_builtin_allowlist{true};
  std::vector<std::string> allowlist_exact{};
  std::vector<std::string> allowlist_prefixes{};
};

struct VaultTextResult {
  std::string_view output{};
  bool modified{false};
  bool stage1_hit{false};
  std::uint32_t replacements_made{0};
  std::uint32_t new_slots_created{0};
  std::uint32_t allowlisted_skipped{0};
  std::uint32_t low_entropy_skipped{0};
};

// Pure helpers exposed for deterministic Stage-1 and Stage-3 verification.
[[nodiscard]] CharsetClass classify_secret_charset(std::string_view value) noexcept;
[[nodiscard]] double compute_shannon_entropy(std::string_view value) noexcept;
[[nodiscard]] bool is_lexweir_placeholder(std::string_view value) noexcept;
[[nodiscard]] std::uint32_t stage1_secret_prefilter_mask(std::string_view text) noexcept;

// Explicit, non-static compiled Google RE2 rule engine.
// Must be constructed explicitly by worker/session owners or RCU PolicySnapshot
// (never at namespace or static scope). Thread-safe for concurrent const scans.
class SecretDetectorEngine {
 public:
  SecretDetectorEngine();
  ~SecretDetectorEngine();

  SecretDetectorEngine(const SecretDetectorEngine&) = delete;
  SecretDetectorEngine& operator=(const SecretDetectorEngine&) = delete;
  SecretDetectorEngine(SecretDetectorEngine&&) noexcept;
  SecretDetectorEngine& operator=(SecretDetectorEngine&&) noexcept;

  struct CandidateMatch {
    std::size_t begin{0};
    std::size_t end{0};
    SecretDetectorKind detector_kind{SecretDetectorKind::kGenericAssignment};
    std::uint8_t priority{100};
  };

  [[nodiscard]] bool all_patterns_valid() const noexcept;
  [[nodiscard]] std::size_t pattern_count() const noexcept;

  // Runs Stage 2 RE2 capture matching ONLY for rule groups activated by stage1_mask.
  void find_candidates(std::string_view text,
                       std::uint32_t stage1_mask,
                       std::pmr::vector<CandidateMatch>& out_candidates) const;

 private:
  struct CompiledRule;
  std::vector<CompiledRule> rules_;
};

// Three-stage L1A SecretVault:
//   Stage 1: O(N) keyword / structural pre-filter
//   Stage 2: Google re2::RE2 capture groups (linear time, zero static init)
//   Stage 3: Allowlist + charset-aware Shannon entropy (Hex >= 3.0, Base64/mixed >= 3.6)
//
// Plaintext secrets reside EXCLUSIVELY inside core::SessionArena and are
// physically scrubbed via core::secure_zero on wipe_session() and destruction.
class SecretVault {
 public:
  explicit SecretVault(core::SessionArena& session_arena,
                       SecretVaultConfig config = {},
                       const SecretDetectorEngine* shared_engine = nullptr,
                       SecretWipeReceipt* destroy_receipt_sink = nullptr);

  SecretVault(const SecretVault&) = delete;
  SecretVault& operator=(const SecretVault&) = delete;

  ~SecretVault();

  // Scans `input` through all 3 stages and replaces accepted secrets with fixed
  // 16-byte `__LEXW_SEC_XXXX_` placeholders (output allocated in `chunk_arena`
  // only when `modified == true`; zero-copy pass-through otherwise).
  [[nodiscard]] VaultTextResult vault_text(std::string_view input,
                                           core::ChunkArena& chunk_arena) noexcept;

  // Explicitly registers a known secret plaintext into SessionArena (e.g. for
  // deterministic testing or structured header vaulting) and returns its 16-byte
  // placeholder slot ID view (valid until wipe_session() / destruction).
  [[nodiscard]] std::optional<std::string_view> register_secret(
      std::string_view plaintext,
      SecretDetectorKind detector_kind = SecretDetectorKind::kManualRegistration) noexcept;

  // O(1), zero-heap lookup of a 16-byte `__LEXW_SEC_XXXX_` placeholder back to
  // its SessionArena-resident plaintext view for HoldBackRestorer.
  [[nodiscard]] std::optional<std::string_view> lookup(
      std::string_view placeholder) const noexcept;

  // Zero-plaintext summaries of all vaulted slots in this session.
  [[nodiscard]] std::span<const SecretSlotSummary> slot_summaries() const noexcept {
    if (slot_count_ <= kInlineSlotCapacity) {
      return std::span<const SecretSlotSummary>(inline_summaries_.data(), slot_count_);
    }
    return std::span<const SecretSlotSummary>(overflow_summaries_.data(),
                                              overflow_summaries_.size());
  }

  [[nodiscard]] std::size_t slot_count() const noexcept { return slot_count_; }
  [[nodiscard]] bool is_wiped() const noexcept { return wiped_; }

  // Physically wipes all SessionArena-resident plaintext buffers and resets
  // SessionArena via core::secure_zero, returning a verifiable wipe receipt.
  SecretWipeReceipt wipe_session() noexcept;

 private:
  static constexpr std::size_t kInlineSlotCapacity = 8;
  static constexpr std::size_t kOverflowPageSlots = 8;

  struct VaultEntry {
    char* plaintext_ptr{nullptr};
    std::size_t plaintext_len{0};
    std::array<char, kSecretPlaceholderLength> placeholder{};
  };

  [[nodiscard]] VaultEntry& entry_at(std::size_t idx) noexcept;
  [[nodiscard]] const VaultEntry& entry_at(std::size_t idx) const noexcept;
  [[nodiscard]] SecretSlotSummary& summary_at(std::size_t idx) noexcept;

  [[nodiscard]] bool is_allowlisted(std::string_view candidate) const noexcept;
  [[nodiscard]] std::optional<std::size_t> intern_secret(
      std::string_view plaintext,
      SecretDetectorKind detector_kind,
      CharsetClass charset_class,
      double entropy,
      bool& created_new) noexcept;

  void scrub_entries_only() noexcept;

  core::SessionArena& session_arena_;
  SecretVaultConfig config_;
  std::unique_ptr<SecretDetectorEngine> owned_engine_;
  const SecretDetectorEngine* engine_{nullptr};
  SecretWipeReceipt* destroy_receipt_sink_{nullptr};

  // Keep the first 8 slot descriptors and summaries inline and allocate fixed
  // 256B overflow descriptor pages in SessionArena so unsynchronized_pool_resource
  // never pre-allocates >=1KB multi-block slabs on Linux libstdc++.
  std::size_t slot_count_{0};
  std::array<VaultEntry, kInlineSlotCapacity> inline_entries_{};
  std::vector<VaultEntry*> overflow_pages_{};
  std::array<SecretSlotSummary, kInlineSlotCapacity> inline_summaries_{};
  std::vector<SecretSlotSummary> overflow_summaries_{};
  bool wiped_{false};
};

}  // namespace lexweir::pipeline
