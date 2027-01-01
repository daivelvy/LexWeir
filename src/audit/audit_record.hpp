#pragma once

#include "core/secure_zero.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace lexweir::audit {

// Canonical 4-tier Trust-Tier numbering strictly aligned with
// src/policy/agent_router.hpp (`UpstreamTrustTier`):
//   0 = local_private       (local/intranet private model, highest trust)
//   1 = enterprise_zdr      (enterprise Zero-Data-Retention API)
//   2 = personal_paid       (personal paid / public commercial cloud API)
//   3 = web_session_sidecar (consumer web-session sidecar, lowest trust)
// Kept self-contained in L2 (zero dependency on L1B src/policy/).
enum class AuditTrustTier : std::uint8_t {
  kLocalPrivate = 0,
  kEnterpriseZdr = 1,
  kPersonalPaid = 2,
  kWebSessionSidecar = 3,
};

[[nodiscard]] constexpr std::uint8_t audit_trust_tier_rank(
    AuditTrustTier tier) noexcept {
  return static_cast<std::uint8_t>(tier);
}

[[nodiscard]] constexpr bool is_valid_audit_trust_tier(
    std::uint8_t raw_tier) noexcept {
  return raw_tier <= static_cast<std::uint8_t>(AuditTrustTier::kWebSessionSidecar);
}

[[nodiscard]] constexpr std::string_view audit_trust_tier_label(
    AuditTrustTier tier) noexcept {
  switch (tier) {
    case AuditTrustTier::kLocalPrivate:
      return "local_private";
    case AuditTrustTier::kEnterpriseZdr:
      return "enterprise_zdr";
    case AuditTrustTier::kPersonalPaid:
      return "personal_paid";
    case AuditTrustTier::kWebSessionSidecar:
      return "web_session_sidecar";
  }
  return "unknown";
}

[[nodiscard]] constexpr bool parse_audit_trust_tier(
    std::string_view label,
    AuditTrustTier& tier_out) noexcept {
  if (label == "local_private") {
    tier_out = AuditTrustTier::kLocalPrivate;
    return true;
  }
  if (label == "enterprise_zdr") {
    tier_out = AuditTrustTier::kEnterpriseZdr;
    return true;
  }
  if (label == "personal_paid") {
    tier_out = AuditTrustTier::kPersonalPaid;
    return true;
  }
  if (label == "web_session_sidecar") {
    tier_out = AuditTrustTier::kWebSessionSidecar;
    return true;
  }
  return false;
}

template <std::size_t N>
inline void copy_audit_fixed_string(std::array<char, N>& dst,
                                    std::string_view src) noexcept {
  static_assert(N > 0, "fixed audit string buffer must have non-zero capacity");
  dst.fill('\0');
  const std::size_t copy_len = std::min(src.size(), N - 1);
  if (copy_len > 0) {
    std::memcpy(dst.data(), src.data(), copy_len);
  }
  dst[copy_len] = '\0';
}

template <std::size_t N>
[[nodiscard]] inline std::string_view view_audit_fixed_string(
    const std::array<char, N>& src) noexcept {
  std::size_t len = 0;
  while (len < N && src[len] != '\0') {
    ++len;
  }
  return std::string_view(src.data(), len);
}

// Per-decision fixed-size tamper-evident audit metadata (trivially copyable for
// lock-free MPSC ring transport; NEVER stores raw source code, prompts, or secrets).
struct AuditDecisionRecord {
  std::uint64_t timestamp_unix_ms{0};
  std::uint64_t gateway_overhead_us{0};
  std::uint64_t policy_rev{0};
  std::uint32_t secrets_vaulted_count{0};
  std::uint32_t tokens_saved_estimate{0};
  std::uint16_t http_status{0};
  std::uint8_t routed_tier{
      static_cast<std::uint8_t>(AuditTrustTier::kPersonalPaid)};
  std::array<char, 32> agent{};
  std::array<char, 32> decision{};
  std::array<char, 96> reason_code{};
  std::array<char, 128> upstream_id{};
  std::array<char, 65> request_sha256_hex{};
  std::array<char, 65> entry_hmac_hex{};
};

}  // namespace lexweir::audit
