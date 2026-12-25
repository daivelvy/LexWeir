#pragma once

#include "core/arena.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace lexweir::policy {

enum class RouteTier : std::uint8_t {
  kTier1PublicCloud = 1,
  kTier2InternalLocal = 2,
  kTier3EnterpriseZdr = 3,
  kBlockFailClosed = 4,
};

struct PolicySnapshot {
  std::uint64_t generation{1};
  bool audit_only{false};
  bool enable_log_compactor{true};
  bool enable_secret_vault{true};
  bool enable_ast_folder{false};
};

// Lock-free RCU snapshot holder: SIGHUP control thread compiles a new immutable
// PolicySnapshot and atomically swaps it without introducing data-plane mutexes.
class RcuPolicyStore {
 public:
  explicit RcuPolicyStore(std::shared_ptr<const PolicySnapshot> initial) noexcept
      : active_(std::move(initial)) {}

  [[nodiscard]] std::shared_ptr<const PolicySnapshot> load() const noexcept {
    return active_.load(std::memory_order_acquire);
  }

  void publish(std::shared_ptr<const PolicySnapshot> next) noexcept {
    active_.store(std::move(next), std::memory_order_release);
  }

 private:
  std::atomic<std::shared_ptr<const PolicySnapshot>> active_;
};

}  // namespace lexweir::policy
