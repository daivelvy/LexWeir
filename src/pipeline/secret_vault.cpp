#include "pipeline/secret_vault.hpp"

#include "core/secure_zero.hpp"

#include <re2/re2.h>
#include <re2/stringpiece.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>

namespace lexweir::pipeline {
namespace {

enum Stage1GroupBits : std::uint32_t {
  kGroupProviderPrefix = 1u << 0,
  kGroupJwt = 1u << 1,
  kGroupPem = 1u << 2,
  kGroupConnUri = 1u << 3,
  kGroupBearer = 1u << 4,
  kGroupGenericAssign = 1u << 5,
};

[[nodiscard]] constexpr char ascii_lower(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a')
                                : static_cast<char>(c);
}

[[nodiscard]] constexpr bool is_hex_char(unsigned char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

[[nodiscard]] constexpr int hex_digit_value(unsigned char c) noexcept {
  if (c >= '0' && c <= '9') {
    return static_cast<int>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + static_cast<int>(c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + static_cast<int>(c - 'A');
  }
  return -1;
}

[[nodiscard]] constexpr bool is_base64_url_char(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=' ||
         c == '_' || c == '-';
}

[[nodiscard]] bool starts_with_exact(std::string_view sv,
                                     std::size_t pos,
                                     std::string_view needle) noexcept {
  if (pos + needle.size() > sv.size()) {
    return false;
  }
  return std::memcmp(sv.data() + pos, needle.data(), needle.size()) == 0;
}

[[nodiscard]] bool starts_with_icase(std::string_view sv,
                                     std::size_t pos,
                                     std::string_view lower_needle) noexcept {
  if (pos + lower_needle.size() > sv.size()) {
    return false;
  }
  for (std::size_t i = 0; i < lower_needle.size(); ++i) {
    if (ascii_lower(static_cast<unsigned char>(sv[pos + i])) != lower_needle[i]) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool contains_icase(std::string_view haystack,
                                  std::string_view lower_needle) noexcept {
  if (lower_needle.empty() || haystack.size() < lower_needle.size()) {
    return false;
  }
  const std::size_t last = haystack.size() - lower_needle.size();
  for (std::size_t i = 0; i <= last; ++i) {
    if (starts_with_icase(haystack, i, lower_needle)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::array<char, kSecretPlaceholderLength> format_placeholder(
    std::uint32_t slot_one_based) noexcept {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::array<char, kSecretPlaceholderLength> out{};
  constexpr std::string_view kPrefix = magic_token_prefix();
  std::memcpy(out.data(), kPrefix.data(), kPrefix.size());
  out[11] = kHex[(slot_one_based >> 12) & 0x0Fu];
  out[12] = kHex[(slot_one_based >> 8) & 0x0Fu];
  out[13] = kHex[(slot_one_based >> 4) & 0x0Fu];
  out[14] = kHex[slot_one_based & 0x0Fu];
  out[15] = '_';
  return out;
}

void build_masked_preview(std::string_view plaintext,
                          std::array<char, 16>& out_buf,
                          std::size_t& out_len) noexcept {
  out_buf.fill('\0');
  std::memcpy(out_buf.data(), "****", 4);
  if (plaintext.size() <= 8) {
    out_len = 4;
    return;
  }
  bool safe_tail = true;
  for (std::size_t i = plaintext.size() - 4; i < plaintext.size(); ++i) {
    const unsigned char uc = static_cast<unsigned char>(plaintext[i]);
    if (uc < 0x21 || uc > 0x7E) {
      safe_tail = false;
      break;
    }
  }
  if (!safe_tail) {
    out_len = 4;
    return;
  }
  std::memcpy(out_buf.data() + 4, plaintext.data() + (plaintext.size() - 4), 4);
  out_len = 8;
}

}  // namespace

CharsetClass classify_secret_charset(std::string_view value) noexcept {
  if (value.empty()) {
    return CharsetClass::kMixed;
  }
  std::string_view check = value;
  if (check.size() > 2 && check[0] == '0' && (check[1] == 'x' || check[1] == 'X')) {
    check.remove_prefix(2);
  }
  bool all_hex = !check.empty();
  bool all_b64 = true;
  for (unsigned char uc : check) {
    if (!is_hex_char(uc)) {
      all_hex = false;
    }
    if (!is_base64_url_char(uc)) {
      all_b64 = false;
      break;
    }
  }
  if (all_hex) {
    return CharsetClass::kHex;
  }
  if (all_b64) {
    return CharsetClass::kBase64;
  }
  return CharsetClass::kMixed;
}

double compute_shannon_entropy(std::string_view value) noexcept {
  if (value.empty()) {
    return 0.0;
  }
  std::array<std::uint32_t, 256> freq{};
  for (unsigned char uc : value) {
    ++freq[uc];
  }
  const double inv_n = 1.0 / static_cast<double>(value.size());
  double entropy = 0.0;
  for (std::uint32_t count : freq) {
    if (count > 0) {
      const double p = static_cast<double>(count) * inv_n;
      entropy -= p * std::log2(p);
    }
  }
  return entropy;
}

bool is_lexweir_placeholder(std::string_view value) noexcept {
  if (value.size() != kSecretPlaceholderLength) {
    return false;
  }
  constexpr std::string_view kPrefix = magic_token_prefix();
  if (std::memcmp(value.data(), kPrefix.data(), kPrefix.size()) != 0) {
    return false;
  }
  for (std::size_t i = 11; i < 15; ++i) {
    if (!is_hex_char(static_cast<unsigned char>(value[i]))) {
      return false;
    }
  }
  return value[15] == '_';
}

std::uint32_t stage1_secret_prefilter_mask(std::string_view text) noexcept {
  std::uint32_t mask = 0;
  bool saw_scheme_sep = false;
  bool saw_at = false;
  bool saw_assign_delim = false;
  bool saw_generic_kw = false;

  const std::size_t n = text.size();
  for (std::size_t i = 0; i < n; ++i) {
    const unsigned char raw = static_cast<unsigned char>(text[i]);
    const char lo = ascii_lower(raw);

    if (raw == '=' || raw == ':') {
      saw_assign_delim = true;
      if (raw == ':' && starts_with_exact(text, i, "://")) {
        saw_scheme_sep = true;
      }
    } else if (raw == '@') {
      saw_at = true;
    }

    switch (lo) {
      case 's':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "sk-") ||
             starts_with_exact(text, i, "sk_live_") ||
             starts_with_exact(text, i, "sk_test_"))) {
          mask |= kGroupProviderPrefix;
        }
        if (!saw_generic_kw &&
            (starts_with_icase(text, i, "secret") ||
             starts_with_icase(text, i, "signing_key") ||
             starts_with_icase(text, i, "signing-key"))) {
          saw_generic_kw = true;
        }
        break;
      case 'p':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "pk_live_") ||
             starts_with_exact(text, i, "pk_test_"))) {
          mask |= kGroupProviderPrefix;
        }
        if (!saw_generic_kw &&
            (starts_with_icase(text, i, "password") ||
             starts_with_icase(text, i, "passwd") ||
             starts_with_icase(text, i, "pwd") ||
             starts_with_icase(text, i, "private_key") ||
             starts_with_icase(text, i, "private-key"))) {
          saw_generic_kw = true;
        }
        break;
      case 'r':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "rk_live_") ||
             starts_with_exact(text, i, "rk_test_"))) {
          mask |= kGroupProviderPrefix;
        }
        break;
      case 'a':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "AKIA") ||
             starts_with_exact(text, i, "ASIA") ||
             starts_with_exact(text, i, "AIza"))) {
          mask |= kGroupProviderPrefix;
        }
        if (!saw_generic_kw &&
            (starts_with_icase(text, i, "api_key") ||
             starts_with_icase(text, i, "apikey") ||
             starts_with_icase(text, i, "api-key") ||
             starts_with_icase(text, i, "access_key") ||
             starts_with_icase(text, i, "access-key") ||
             starts_with_icase(text, i, "auth_token") ||
             starts_with_icase(text, i, "auth-token"))) {
          saw_generic_kw = true;
        }
        break;
      case 'g':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "ghp_") ||
             starts_with_exact(text, i, "gho_") ||
             starts_with_exact(text, i, "ghu_") ||
             starts_with_exact(text, i, "ghs_") ||
             starts_with_exact(text, i, "ghr_") ||
             starts_with_exact(text, i, "github_pat_") ||
             starts_with_exact(text, i, "glpat-"))) {
          mask |= kGroupProviderPrefix;
        }
        break;
      case 'x':
        if ((mask & kGroupProviderPrefix) == 0 &&
            (starts_with_exact(text, i, "xoxb-") ||
             starts_with_exact(text, i, "xoxp-") ||
             starts_with_exact(text, i, "xoxa-") ||
             starts_with_exact(text, i, "xoxr-") ||
             starts_with_exact(text, i, "xoxs-"))) {
          mask |= kGroupProviderPrefix;
        }
        break;
      case 'e':
        if ((mask & kGroupJwt) == 0 && starts_with_exact(text, i, "eyJ")) {
          mask |= kGroupJwt;
        }
        if (!saw_generic_kw &&
            (starts_with_icase(text, i, "encryption_key") ||
             starts_with_icase(text, i, "encryption-key"))) {
          saw_generic_kw = true;
        }
        break;
      case '-':
        if ((mask & kGroupPem) == 0 && starts_with_exact(text, i, "-----BEGIN ")) {
          mask |= kGroupPem;
        }
        break;
      case 'b':
        if ((mask & kGroupBearer) == 0 &&
            (starts_with_icase(text, i, "bearer ") ||
             starts_with_icase(text, i, "bearer\t"))) {
          mask |= kGroupBearer;
        }
        break;
      case 't':
        if (!saw_generic_kw && starts_with_icase(text, i, "token")) {
          saw_generic_kw = true;
        }
        break;
      case 'c':
        if (!saw_generic_kw &&
            (starts_with_icase(text, i, "credential") ||
             starts_with_icase(text, i, "client_secret") ||
             starts_with_icase(text, i, "client-secret"))) {
          saw_generic_kw = true;
        }
        break;
      default:
        break;
    }

    if (saw_scheme_sep && saw_at) {
      mask |= kGroupConnUri;
    }
    if (saw_generic_kw && saw_assign_delim) {
      mask |= kGroupGenericAssign;
    }
    constexpr std::uint32_t kAllBits =
        kGroupProviderPrefix | kGroupJwt | kGroupPem | kGroupConnUri |
        kGroupBearer | kGroupGenericAssign;
    if (mask == kAllBits) {
      break;
    }
  }

  return mask;
}

struct SecretDetectorEngine::CompiledRule {
  std::uint32_t group_bit{0};
  SecretDetectorKind kind{SecretDetectorKind::kGenericAssignment};
  std::uint8_t priority{100};
  std::size_t max_secret_bytes{4096};
  std::unique_ptr<re2::RE2> pattern;
};

SecretDetectorEngine::SecretDetectorEngine() {
  re2::RE2::Options opts;
  opts.set_log_errors(false);
  opts.set_max_mem(2 * 1024 * 1024);

  struct RuleSpec {
    std::uint32_t group_bit;
    SecretDetectorKind kind;
    std::uint8_t priority;
    std::size_t max_secret_bytes;
    const char* regex_pattern;
  };

  constexpr std::array<RuleSpec, 10> kSpecs = {{
      {kGroupPem,
       SecretDetectorKind::kPemPrivateKey,
       5,
       16 * 1024,
       R"((-----BEGIN [A-Z0-9 ]{0,32}PRIVATE KEY-----[-A-Za-z0-9+/=\r\n \t]+?-----END [A-Z0-9 ]{0,32}PRIVATE KEY-----))"},
      {kGroupProviderPrefix,
       SecretDetectorKind::kProviderApiKey,
       10,
       256,
       R"((?:^|[^A-Za-z0-9_])((?:AKIA|ASIA)[0-9A-Z]{16})(?:$|[^A-Za-z0-9_]))"},
      {kGroupProviderPrefix,
       SecretDetectorKind::kProviderApiKey,
       10,
       512,
       R"((?:^|[^A-Za-z0-9_])((?:sk-[A-Za-z0-9_-]{20,}|(?:sk|pk|rk)_(?:live|test)_[A-Za-z0-9]{16,}))(?:$|[^A-Za-z0-9_-]))"},
      {kGroupProviderPrefix,
       SecretDetectorKind::kProviderApiKey,
       10,
       512,
       R"((?:^|[^A-Za-z0-9_])((?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{22,}|glpat-[A-Za-z0-9_-]{20,}))(?:$|[^A-Za-z0-9_-]))"},
      {kGroupProviderPrefix,
       SecretDetectorKind::kProviderApiKey,
       10,
       256,
       R"((?:^|[^A-Za-z0-9_])(xox[baprs]-[A-Za-z0-9-]{16,})(?:$|[^A-Za-z0-9_-]))"},
      {kGroupProviderPrefix,
       SecretDetectorKind::kProviderApiKey,
       10,
       128,
       R"((?:^|[^A-Za-z0-9_])(AIza[0-9A-Za-z_-]{35})(?:$|[^A-Za-z0-9_-]))"},
      {kGroupJwt,
       SecretDetectorKind::kJwtToken,
       15,
       4096,
       R"((?:^|[^A-Za-z0-9_-])(eyJ[A-Za-z0-9_-]{8,}\.eyJ[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,})(?:$|[^A-Za-z0-9_-]))"},
      {kGroupConnUri,
       SecretDetectorKind::kConnectionStringCredential,
       20,
       512,
       R"([A-Za-z][A-Za-z0-9+.-]{1,16}://[^/\s:@"'`]{1,64}:([^/\s"',;`]{8,})@[A-Za-z0-9._:-]+)"},
      {kGroupBearer,
       SecretDetectorKind::kBearerToken,
       30,
       2048,
       R"((?i)(?:^|[^A-Za-z0-9_])bearer[ \t]+([A-Za-z0-9._~+/=-]{16,})(?:$|[^A-Za-z0-9._~+/=-]))"},
      {kGroupGenericAssign,
       SecretDetectorKind::kGenericAssignment,
       40,
       1024,
       R"((?i)(?:^|[^A-Za-z0-9_])(?:[A-Za-z0-9_.-]{0,20}(?:secret|token|password|passwd|pwd|api[_-]?key|access[_-]?key|private[_-]?key|client[_-]?secret|signing[_-]?key|encryption[_-]?key|auth[_-]?token|credential)[A-Za-z0-9_.-]{0,20})["']?[ \t]*(?:=|:)[ \t]*["']?([A-Za-z0-9+/=_~.:!@#$%^&*-]{12,})["']?)"},
  }};

  rules_.reserve(kSpecs.size());
  for (const auto& spec : kSpecs) {
    CompiledRule rule;
    rule.group_bit = spec.group_bit;
    rule.kind = spec.kind;
    rule.priority = spec.priority;
    rule.max_secret_bytes = spec.max_secret_bytes;
    rule.pattern = std::make_unique<re2::RE2>(spec.regex_pattern, opts);
    rules_.push_back(std::move(rule));
  }
}

SecretDetectorEngine::~SecretDetectorEngine() = default;
SecretDetectorEngine::SecretDetectorEngine(SecretDetectorEngine&&) noexcept = default;
SecretDetectorEngine& SecretDetectorEngine::operator=(SecretDetectorEngine&&) noexcept = default;

bool SecretDetectorEngine::all_patterns_valid() const noexcept {
  if (rules_.empty()) {
    return false;
  }
  for (const auto& rule : rules_) {
    if (!rule.pattern || !rule.pattern->ok()) {
      return false;
    }
  }
  return true;
}

std::size_t SecretDetectorEngine::pattern_count() const noexcept {
  return rules_.size();
}

void SecretDetectorEngine::find_candidates(
    std::string_view text,
    std::uint32_t stage1_mask,
    std::pmr::vector<CandidateMatch>& out_candidates) const {
  if (text.empty() || stage1_mask == 0) {
    return;
  }
  const re2::StringPiece input_sp(text.data(), text.size());
  const char* base = text.data();

  for (const auto& rule : rules_) {
    if ((stage1_mask & rule.group_bit) == 0 || !rule.pattern || !rule.pattern->ok()) {
      continue;
    }
    std::size_t pos = 0;
    std::array<re2::StringPiece, 2> submatches{};
    while (pos < text.size()) {
      if (!rule.pattern->Match(input_sp, pos, text.size(),
                               re2::RE2::UNANCHORED, submatches.data(), 2)) {
        break;
      }
      const std::string_view full_match(submatches[0].data(), submatches[0].size());
      const std::string_view cap(submatches[1].data(), submatches[1].size());

      if (cap.data() != nullptr && !cap.empty() && cap.size() <= rule.max_secret_bytes) {
        const std::size_t cap_begin = static_cast<std::size_t>(cap.data() - base);
        const std::size_t cap_end = cap_begin + cap.size();
        out_candidates.push_back(CandidateMatch{
            cap_begin, cap_end, rule.kind, rule.priority});
        pos = std::max(cap_end, pos + 1);
      } else if (full_match.data() != nullptr && !full_match.empty()) {
        const std::size_t full_end =
            static_cast<std::size_t>(full_match.data() - base) + full_match.size();
        pos = std::max(full_end, pos + 1);
      } else {
        ++pos;
      }
    }
  }
}

SecretVault::SecretVault(core::SessionArena& session_arena,
                         SecretVaultConfig config,
                         const SecretDetectorEngine* shared_engine,
                         SecretWipeReceipt* destroy_receipt_sink)
    : session_arena_(session_arena),
      config_(std::move(config)),
      destroy_receipt_sink_(destroy_receipt_sink) {
  if (shared_engine != nullptr) {
    engine_ = shared_engine;
  } else {
    owned_engine_ = std::make_unique<SecretDetectorEngine>();
    engine_ = owned_engine_.get();
  }
}

SecretVault::VaultEntry& SecretVault::entry_at(std::size_t idx) noexcept {
  if (idx < kInlineSlotCapacity) {
    return inline_entries_[idx];
  }
  const std::size_t rel = idx - kInlineSlotCapacity;
  return overflow_pages_[rel / kOverflowPageSlots][rel % kOverflowPageSlots];
}

const SecretVault::VaultEntry& SecretVault::entry_at(std::size_t idx) const noexcept {
  if (idx < kInlineSlotCapacity) {
    return inline_entries_[idx];
  }
  const std::size_t rel = idx - kInlineSlotCapacity;
  return overflow_pages_[rel / kOverflowPageSlots][rel % kOverflowPageSlots];
}

SecretSlotSummary& SecretVault::summary_at(std::size_t idx) noexcept {
  if (slot_count_ <= kInlineSlotCapacity) {
    return inline_summaries_[idx];
  }
  return overflow_summaries_[idx];
}

SecretVault::~SecretVault() {
  if (!wiped_) {
    const SecretWipeReceipt receipt = wipe_session();
    if (destroy_receipt_sink_ != nullptr) {
      *destroy_receipt_sink_ = receipt;
    }
  }
}

bool SecretVault::is_allowlisted(std::string_view candidate) const noexcept {
  if (is_lexweir_placeholder(candidate)) {
    return true;
  }
  for (const auto& exact : config_.allowlist_exact) {
    if (candidate == exact) {
      return true;
    }
  }
  for (const auto& prefix : config_.allowlist_prefixes) {
    if (!prefix.empty() && candidate.size() >= prefix.size() &&
        std::memcmp(candidate.data(), prefix.data(), prefix.size()) == 0) {
      return true;
    }
  }
  if (!config_.use_builtin_allowlist) {
    return false;
  }

  static constexpr std::array<std::string_view, 7> kBuiltinSentinelSubstrings = {
      "example",
      "placeholder",
      "your_api_key",
      "changeme",
      "dummy",
      "redacted",
      "not_a_real_secret",
  };
  for (std::string_view sentinel : kBuiltinSentinelSubstrings) {
    if (contains_icase(candidate, sentinel)) {
      return true;
    }
  }
  return false;
}

std::optional<std::size_t> SecretVault::intern_secret(
    std::string_view plaintext,
    SecretDetectorKind detector_kind,
    CharsetClass charset_class,
    double entropy,
    bool& created_new) noexcept {
  created_new = false;
  if (wiped_ || plaintext.empty()) {
    return std::nullopt;
  }

  // Deduplicate existing session secrets so identical tokens keep the same slot ID.
  for (std::size_t i = 0; i < slot_count_; ++i) {
    const VaultEntry& entry = entry_at(i);
    if (entry.plaintext_len == plaintext.size() &&
        std::memcmp(entry.plaintext_ptr, plaintext.data(), plaintext.size()) == 0) {
      ++summary_at(i).occurrences;
      return i;
    }
  }

  const std::size_t slot_limit =
      std::min<std::size_t>(config_.max_slots, 65535u);
  if (slot_count_ >= slot_limit) {
    return std::nullopt;
  }

  try {
    VaultEntry* target_entry = nullptr;
    if (slot_count_ < kInlineSlotCapacity) {
      target_entry = &inline_entries_[slot_count_];
    } else {
      const std::size_t rel = slot_count_ - kInlineSlotCapacity;
      const std::size_t page_idx = rel / kOverflowPageSlots;
      const std::size_t page_off = rel % kOverflowPageSlots;
      if (page_idx >= overflow_pages_.size()) {
        void* page_mem = session_arena_.resource()->allocate(
            sizeof(VaultEntry) * kOverflowPageSlots, alignof(VaultEntry));
        auto* page_ptr = static_cast<VaultEntry*>(page_mem);
        for (std::size_t k = 0; k < kOverflowPageSlots; ++k) {
          page_ptr[k] = VaultEntry{};
        }
        overflow_pages_.push_back(page_ptr);
      }
      target_entry = &overflow_pages_[page_idx][page_off];

      if (overflow_summaries_.empty()) {
        overflow_summaries_.reserve(kInlineSlotCapacity * 2);
        overflow_summaries_.assign(inline_summaries_.begin(), inline_summaries_.end());
      }
      overflow_summaries_.reserve(slot_count_ + 1);
    }

    void* raw_mem = session_arena_.resource()->allocate(plaintext.size(), 1);
    auto* char_mem = static_cast<char*>(raw_mem);
    std::memcpy(char_mem, plaintext.data(), plaintext.size());

    const std::uint32_t slot_one_based = static_cast<std::uint32_t>(slot_count_ + 1);
    VaultEntry entry;
    entry.plaintext_ptr = char_mem;
    entry.plaintext_len = plaintext.size();
    entry.placeholder = format_placeholder(slot_one_based);

    SecretSlotSummary summary;
    summary.slot_id = entry.placeholder;
    summary.detector_kind = detector_kind;
    summary.charset_class = charset_class;
    summary.shannon_entropy = entropy;
    build_masked_preview(plaintext, summary.masked_preview, summary.masked_preview_len);
    summary.original_byte_len = plaintext.size();
    summary.occurrences = 1;

    if (slot_count_ < kInlineSlotCapacity) {
      inline_summaries_[slot_count_] = summary;
    } else {
      overflow_summaries_.push_back(summary);
    }
    *target_entry = entry;
    const std::size_t new_index = slot_count_;
    ++slot_count_;
    created_new = true;
    return new_index;
  } catch (...) {
    return std::nullopt;
  }
}

VaultTextResult SecretVault::vault_text(std::string_view input,
                                        core::ChunkArena& chunk_arena) noexcept {
  VaultTextResult res;
  res.output = input;
  if (wiped_ || input.empty() || engine_ == nullptr) {
    return res;
  }

  // Stage 1: O(N) keyword & structural pre-filter
  const std::uint32_t stage1_mask = stage1_secret_prefilter_mask(input);
  if (stage1_mask == 0) {
    return res;
  }
  res.stage1_hit = true;

  try {
    // Stage 2: Google RE2 capture groups (active groups only)
    std::pmr::vector<SecretDetectorEngine::CandidateMatch> candidates(
        chunk_arena.resource());
    candidates.reserve(16);
    engine_->find_candidates(input, stage1_mask, candidates);
    if (candidates.empty()) {
      return res;
    }

    // Sort by (begin asc, span length desc, rule priority asc) and resolve overlaps.
    std::sort(candidates.begin(), candidates.end(),
              [](const SecretDetectorEngine::CandidateMatch& a,
                 const SecretDetectorEngine::CandidateMatch& b) {
                if (a.begin != b.begin) {
                  return a.begin < b.begin;
                }
                const std::size_t len_a = a.end - a.begin;
                const std::size_t len_b = b.end - b.begin;
                if (len_a != len_b) {
                  return len_a > len_b;
                }
                return a.priority < b.priority;
              });

    struct AcceptedSpan {
      std::size_t begin{0};
      std::size_t end{0};
      std::size_t slot_index{0};
    };

    std::pmr::vector<AcceptedSpan> accepted(chunk_arena.resource());
    accepted.reserve(candidates.size());

    std::size_t last_accepted_end = 0;
    for (const auto& cand : candidates) {
      if (cand.begin < last_accepted_end || cand.end <= cand.begin ||
          cand.end > input.size()) {
        continue;
      }

      const std::string_view secret_sv =
          input.substr(cand.begin, cand.end - cand.begin);

      // Stage 3A: Allowlist & already-vaulted placeholder exclusion
      if (is_allowlisted(secret_sv)) {
        ++res.allowlisted_skipped;
        continue;
      }

      // Stage 3B: Charset-aware Shannon entropy gate (Hex >= 3.0, Base64/mixed >= 3.6)
      const CharsetClass cls = classify_secret_charset(secret_sv);
      const double entropy = compute_shannon_entropy(secret_sv);
      const double threshold =
          (cls == CharsetClass::kHex) ? config_.hex_entropy_threshold
                                      : config_.base64_mixed_entropy_threshold;
      if (entropy < threshold) {
        ++res.low_entropy_skipped;
        continue;
      }

      bool created_new = false;
      const auto slot_idx =
          intern_secret(secret_sv, cand.detector_kind, cls, entropy, created_new);
      if (!slot_idx.has_value()) {
        continue;
      }
      if (created_new) {
        ++res.new_slots_created;
      }
      accepted.push_back(AcceptedSpan{cand.begin, cand.end, *slot_idx});
      last_accepted_end = cand.end;
    }

    if (accepted.empty()) {
      return res;
    }

    // Assemble redacted text in ChunkArena (single linear copy)
    std::pmr::vector<char> out_buf(chunk_arena.resource());
    out_buf.reserve(input.size() + accepted.size() * kSecretPlaceholderLength);

    std::size_t cursor = 0;
    for (const auto& span : accepted) {
      if (span.begin > cursor) {
        out_buf.insert(out_buf.end(), input.data() + cursor, input.data() + span.begin);
      }
      const auto& ph = entry_at(span.slot_index).placeholder;
      out_buf.insert(out_buf.end(), ph.begin(), ph.end());
      cursor = span.end;
      ++res.replacements_made;
    }
    if (cursor < input.size()) {
      out_buf.insert(out_buf.end(), input.data() + cursor, input.data() + input.size());
    }

    // Move out_buf storage into a persistent ChunkArena allocation whose lifetime
    // matches chunk_arena until reset_chunk().
    char* stable_out = static_cast<char*>(
        chunk_arena.resource()->allocate(out_buf.size(), 1));
    std::memcpy(stable_out, out_buf.data(), out_buf.size());

    res.output = std::string_view(stable_out, out_buf.size());
    res.modified = true;
    return res;
  } catch (...) {
    res.output = input;
    res.modified = false;
    return res;
  }
}

std::optional<std::string_view> SecretVault::register_secret(
    std::string_view plaintext,
    SecretDetectorKind detector_kind) noexcept {
  if (wiped_ || plaintext.empty()) {
    return std::nullopt;
  }
  const CharsetClass cls = classify_secret_charset(plaintext);
  const double entropy = compute_shannon_entropy(plaintext);
  bool created_new = false;
  const auto idx = intern_secret(plaintext, detector_kind, cls, entropy, created_new);
  if (!idx.has_value()) {
    return std::nullopt;
  }
  const auto& ph = entry_at(*idx).placeholder;
  return std::string_view(ph.data(), ph.size());
}

std::optional<std::string_view> SecretVault::lookup(
    std::string_view placeholder) const noexcept {
  if (wiped_ || !is_lexweir_placeholder(placeholder)) {
    return std::nullopt;
  }
  const int d0 = hex_digit_value(static_cast<unsigned char>(placeholder[11]));
  const int d1 = hex_digit_value(static_cast<unsigned char>(placeholder[12]));
  const int d2 = hex_digit_value(static_cast<unsigned char>(placeholder[13]));
  const int d3 = hex_digit_value(static_cast<unsigned char>(placeholder[14]));
  if (d0 < 0 || d1 < 0 || d2 < 0 || d3 < 0) {
    return std::nullopt;
  }
  const std::size_t one_based =
      (static_cast<std::size_t>(d0) << 12) |
      (static_cast<std::size_t>(d1) << 8) |
      (static_cast<std::size_t>(d2) << 4) |
      static_cast<std::size_t>(d3);
  if (one_based == 0 || one_based > slot_count_) {
    return std::nullopt;
  }
  const VaultEntry& entry = entry_at(one_based - 1);
  if (entry.plaintext_ptr == nullptr) {
    return std::nullopt;
  }
  return std::string_view(entry.plaintext_ptr, entry.plaintext_len);
}

void SecretVault::scrub_entries_only() noexcept {
  for (std::size_t i = 0; i < slot_count_; ++i) {
    VaultEntry& entry = entry_at(i);
    if (entry.plaintext_ptr != nullptr && entry.plaintext_len > 0) {
      core::secure_zero(entry.plaintext_ptr, entry.plaintext_len);
      entry.plaintext_ptr = nullptr;
      entry.plaintext_len = 0;
    }
  }
  for (VaultEntry* page : overflow_pages_) {
    if (page != nullptr) {
      core::secure_zero(page, sizeof(VaultEntry) * kOverflowPageSlots);
    }
  }
  core::secure_zero(inline_entries_.data(), sizeof(inline_entries_));
  core::secure_zero(inline_summaries_.data(), sizeof(inline_summaries_));
  if (!overflow_summaries_.empty()) {
    core::secure_zero(overflow_summaries_.data(),
                      overflow_summaries_.size() * sizeof(SecretSlotSummary));
  }
}

SecretWipeReceipt SecretVault::wipe_session() noexcept {
  SecretWipeReceipt receipt;
  if (wiped_) {
    receipt.wiped = true;
    return receipt;
  }

  receipt.slots_wiped = static_cast<std::uint32_t>(slot_count_);
  for (std::size_t i = 0; i < slot_count_; ++i) {
    receipt.plaintext_bytes_wiped += entry_at(i).plaintext_len;
  }
  receipt.spillover_blocks_wiped = session_arena_.spillover_count();
  receipt.arena_inline_bytes_wiped = core::SessionArena::kInlineBytes;

  scrub_entries_only();
  overflow_pages_.clear();
  overflow_pages_.shrink_to_fit();
  overflow_summaries_.clear();
  overflow_summaries_.shrink_to_fit();
  slot_count_ = 0;
  session_arena_.wipe_and_reset();

  wiped_ = true;
  receipt.wiped = true;
  return receipt;
}

}  // namespace lexweir::pipeline
