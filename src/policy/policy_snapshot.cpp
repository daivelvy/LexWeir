#include "policy/policy_snapshot.hpp"

namespace lexweir::policy {

// Verifies C++20 std::atomic<std::shared_ptr<T>> instantiation on target toolchain.
std::shared_ptr<const PolicySnapshot> make_default_policy_snapshot() {
  return std::make_shared<const PolicySnapshot>();
}

}  // namespace lexweir::policy
