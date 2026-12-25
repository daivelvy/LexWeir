#include "net/upstream_tier.hpp"

namespace lexweir::net {

static_assert(tier_label(policy::RouteTier::kBlockFailClosed) == "blocked_fail_closed");

}  // namespace lexweir::net
