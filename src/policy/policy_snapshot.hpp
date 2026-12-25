#pragma once

#include "core/arena.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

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
// Uses C++20 std::atomic<std::shared_ptr<T>> when available (libstdc++ / MSVC),
// with a zero-<mutex> std::atomic_flag fallback for AppleClang libc++ which
// does not yet ship the P0718R2 std::atomic<std::shared_ptr<T>> specialization.
class RcuPolicyStore {
 public:
  explicit RcuPolicyStore(std::shared_ptr<const PolicySnapshot> initial) noexcept
      : active_(std::move(initial)) {}

  [[nodiscard]] std::shared_ptr<const PolicySnapshot> load() const noexcept {
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
    return active_.load(std::memory_order_acquire);
#else
    while (spin_.test_and_set(std::memory_order_acquire)) {
    }
    std::shared_ptr<const PolicySnapshot> copy = active_;
    spin_.clear(std::memory_order_release);
    return copy;
#endif
  }

  void publish(std::shared_ptr<const PolicySnapshot> next) noexcept {
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
    active_.store(std::move(next), std::memory_order_release);
#else
    while (spin_.test_and_set(std::memory_order_acquire)) {
    }
    active_ = std::move(next);
    spin_.clear(std::memory_order_release);
#endif
  }

 private:
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
  std::atomic<std::shared_ptr<const PolicySnapshot>> active_;
#else
  mutable std::atomic_flag spin_ = ATOMIC_FLAG_INIT;
  std::shared_ptr<const PolicySnapshot> active_;
#endif
};

}  // namespace lexweir::policy
