#pragma once

#include "core/secure_zero.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace lexweir::audit {

// Per-decision tamper-evident audit metadata (never stores raw source code).
struct AuditDecisionRecord {
  std::uint64_t timestamp_unix_ms{0};
  std::uint64_t gateway_overhead_us{0};
  std::uint32_t secrets_vaulted_count{0};
  std::uint32_t tokens_saved_estimate{0};
  std::uint8_t routed_tier{1};
  std::array<char, 65> request_sha256_hex{};
  std::array<char, 65> entry_hmac_hex{};
};

}  // namespace lexweir::audit
