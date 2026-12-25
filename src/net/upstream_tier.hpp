#pragma once

#include "audit/audit_record.hpp"
#include "core/arena.hpp"
#include "pipeline/pipeline_types.hpp"
#include "policy/policy_snapshot.hpp"

#include <cstdint>
#include <string_view>

namespace lexweir::net {

struct WorkerEndpointConfig {
  std::string_view bind_host{"127.0.0.1"};
  std::uint16_t bind_port{0};
};

[[nodiscard]] constexpr std::string_view tier_label(policy::RouteTier tier) noexcept {
  switch (tier) {
    case policy::RouteTier::kTier1PublicCloud:
      return "tier1_public_cloud";
    case policy::RouteTier::kTier2InternalLocal:
      return "tier2_internal_local";
    case policy::RouteTier::kTier3EnterpriseZdr:
      return "tier3_enterprise_zdr";
    case policy::RouteTier::kBlockFailClosed:
      return "blocked_fail_closed";
  }
  return "unknown";
}

}  // namespace lexweir::net
