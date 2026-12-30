#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace lexweir::core {

// Bounded, lock-free MPSC/MPMC ring buffer (Dmitry Vyukov sequence-counter design).
// - Zero synchronization primitives (safe for Shared-Nothing L0/L3 hot paths).
// - Allocates slot array ONCE at construction; zero heap allocations on try_push/try_pop.
// - Never blocks producers: when full, try_push returns false and increments dropped_count().
template <typename T>
class LockFreeRingBuffer {
  static_assert(std::is_trivially_copyable_v<T>,
                "LockFreeRingBuffer<T> requires trivially copyable fixed-size T");

 public:
  explicit LockFreeRingBuffer(std::size_t requested_capacity = 1024) {
    std::size_t cap = 2;
    while (cap < requested_capacity && cap < (std::size_t{1} << 20)) {
      cap <<= 1;
    }
    capacity_ = cap;
    mask_ = cap - 1;
    slots_ = std::make_unique<Slot[]>(capacity_);
    for (std::size_t i = 0; i < capacity_; ++i) {
      slots_[i].sequence.store(i, std::memory_order_relaxed);
    }
    enqueue_pos_.store(0, std::memory_order_relaxed);
    dequeue_pos_.store(0, std::memory_order_relaxed);
  }

  LockFreeRingBuffer(const LockFreeRingBuffer&) = delete;
  LockFreeRingBuffer& operator=(const LockFreeRingBuffer&) = delete;

  [[nodiscard]] bool try_push(const T& item) noexcept {
    std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = slots_[pos & mask_];
      const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
      const std::intptr_t diff =
          static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
      if (diff == 0) {
        if (enqueue_pos_.compare_exchange_weak(
                pos, pos + 1, std::memory_order_relaxed)) {
          slot.value = item;
          slot.sequence.store(pos + 1, std::memory_order_release);
          pushed_count_.fetch_add(1, std::memory_order_relaxed);
          return true;
        }
      } else if (diff < 0) {
        dropped_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
      } else {
        pos = enqueue_pos_.load(std::memory_order_relaxed);
      }
    }
  }

  [[nodiscard]] bool try_pop(T& out) noexcept {
    std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = slots_[pos & mask_];
      const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
      const std::intptr_t diff =
          static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos + 1);
      if (diff == 0) {
        if (dequeue_pos_.compare_exchange_weak(
                pos, pos + 1, std::memory_order_relaxed)) {
          out = slot.value;
          slot.sequence.store(pos + mask_ + 1, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        return false;
      } else {
        pos = dequeue_pos_.load(std::memory_order_relaxed);
      }
    }
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] std::uint64_t pushed_count() const noexcept {
    return pushed_count_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t dropped_count() const noexcept {
    return dropped_count_.load(std::memory_order_relaxed);
  }

 private:
  struct alignas(64) Slot {
    std::atomic<std::size_t> sequence{0};
    T value{};
  };

  std::size_t capacity_{0};
  std::size_t mask_{0};
  std::unique_ptr<Slot[]> slots_;
  alignas(64) std::atomic<std::size_t> enqueue_pos_{0};
  alignas(64) std::atomic<std::size_t> dequeue_pos_{0};
  alignas(64) std::atomic<std::uint64_t> pushed_count_{0};
  alignas(64) std::atomic<std::uint64_t> dropped_count_{0};
};

}  // namespace lexweir::core
