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

// Bounded, wait-free Single-Producer Single-Consumer (SPSC) ring buffer.
// - Zero CAS instructions, zero synchronization primitives, zero heap allocations
//   on try_push / try_pop (slot buffer is allocated once on construction).
// - Dedicated cache-line padding for producer/consumer indices and cached peer
//   watermarks to avoid false sharing on L3 Shared-Nothing worker hot paths.
// - Never blocks the producer: when full, try_push returns false and atomically
//   increments dropped_count().
template <typename T>
class SpscRingBuffer {
  static_assert(std::is_trivially_copyable_v<T>,
                "SpscRingBuffer<T> requires trivially copyable fixed-size T");

 public:
  explicit SpscRingBuffer(std::size_t requested_capacity = 1024) {
    std::size_t cap = 2;
    while (cap < requested_capacity && cap < (std::size_t{1} << 20)) {
      cap <<= 1;
    }
    capacity_ = cap;
    mask_ = cap - 1;
    slots_ = std::make_unique<T[]>(capacity_);
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
  }

  SpscRingBuffer(const SpscRingBuffer&) = delete;
  SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;

  // Single-producer wait-free enqueue (zero heap, zero CAS).
  [[nodiscard]] bool try_push(const T& item) noexcept {
    const std::size_t head = head_.load(std::memory_order_relaxed);
    if ((head - cached_tail_) >= capacity_) {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if ((head - cached_tail_) >= capacity_) {
        dropped_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
      }
    }
    slots_[head & mask_] = item;
    head_.store(head + 1, std::memory_order_release);
    pushed_count_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }

  // Single-consumer wait-free dequeue (zero heap, zero CAS).
  [[nodiscard]] bool try_pop(T& out) noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    if (cached_head_ == tail) {
      cached_head_ = head_.load(std::memory_order_acquire);
      if (cached_head_ == tail) {
        return false;
      }
    }
    out = slots_[tail & mask_];
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] std::size_t approximate_size() const noexcept {
    const std::size_t h = head_.load(std::memory_order_acquire);
    const std::size_t t = tail_.load(std::memory_order_acquire);
    return (h >= t) ? (h - t) : 0;
  }
  [[nodiscard]] std::uint64_t pushed_count() const noexcept {
    return pushed_count_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t dropped_count() const noexcept {
    return dropped_count_.load(std::memory_order_relaxed);
  }

 private:
  std::size_t capacity_{0};
  std::size_t mask_{0};
  std::unique_ptr<T[]> slots_;

  alignas(64) std::atomic<std::size_t> head_{0};
  std::size_t cached_tail_{0};
  alignas(64) std::atomic<std::size_t> tail_{0};
  std::size_t cached_head_{0};
  alignas(64) std::atomic<std::uint64_t> pushed_count_{0};
  alignas(64) std::atomic<std::uint64_t> dropped_count_{0};
};

}  // namespace lexweir::core
