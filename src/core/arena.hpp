#pragma once

#include "core/secure_zero.hpp"

#include <array>
#include <cstddef>
#include <memory_resource>
#include <span>
#include <vector>

namespace lexweir::core {

// Tracking upstream resource used by SessionArena so any spillover chunks
// beyond the 16KB inline buffer are also registered and physically wiped
// with secure_zero() before deallocation.
class SecureTrackingResource final : public std::pmr::memory_resource {
 public:
  explicit SecureTrackingResource(
      std::pmr::memory_resource* upstream = std::pmr::get_default_resource()) noexcept
      : upstream_(upstream) {}

  SecureTrackingResource(const SecureTrackingResource&) = delete;
  SecureTrackingResource& operator=(const SecureTrackingResource&) = delete;

  ~SecureTrackingResource() override { wipe_all_spillovers(); }

  void wipe_all_spillovers() noexcept {
    for (const auto& blk : blocks_) {
      secure_zero(blk.ptr, blk.bytes);
      upstream_->deallocate(blk.ptr, blk.bytes, blk.alignment);
    }
    blocks_.clear();
  }

  [[nodiscard]] std::size_t spillover_block_count() const noexcept {
    return blocks_.size();
  }

 private:
  struct AllocationRecord {
    void* ptr;
    std::size_t bytes;
    std::size_t alignment;
  };

  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    void* p = upstream_->allocate(bytes, alignment);
    blocks_.push_back(AllocationRecord{p, bytes, alignment});
    return p;
  }

  void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
    secure_zero(p, bytes);
    for (auto it = blocks_.begin(); it != blocks_.end(); ++it) {
      if (it->ptr == p) {
        blocks_.erase(it);
        break;
      }
    }
    upstream_->deallocate(p, bytes, alignment);
  }

  [[nodiscard]] bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  std::pmr::memory_resource* upstream_;
  std::vector<AllocationRecord> blocks_;
};

// Tier 1 Arena: Holds session-scoped secret vault bidirectional mappings and
// routing metadata (16KB inline stack/object buffer). Physically scrubs all
// inline + spillover memory on wipe_and_reset() or destruction.
class SessionArena {
 public:
  static constexpr std::size_t kInlineBytes = 16 * 1024;

  explicit SessionArena(
      std::pmr::memory_resource* upstream = std::pmr::get_default_resource()) noexcept
      : secure_upstream_(upstream),
        monotonic_(inline_buf_.data(), inline_buf_.size(), &secure_upstream_),
        pool_(&monotonic_) {}

  SessionArena(const SessionArena&) = delete;
  SessionArena& operator=(const SessionArena&) = delete;

  ~SessionArena() { wipe_inline_and_spillovers(); }

  [[nodiscard]] std::pmr::memory_resource* resource() noexcept { return &pool_; }

  void wipe_and_reset() noexcept {
    pool_.release();
    monotonic_.release();
    wipe_inline_and_spillovers();
  }

  [[nodiscard]] std::span<const std::byte> raw_inline_view() const noexcept {
    return std::span<const std::byte>(inline_buf_.data(), inline_buf_.size());
  }

  [[nodiscard]] std::size_t spillover_count() const noexcept {
    return secure_upstream_.spillover_block_count();
  }

 private:
  void wipe_inline_and_spillovers() noexcept {
    secure_zero(inline_buf_.data(), inline_buf_.size());
    secure_upstream_.wipe_all_spillovers();
  }

  alignas(std::max_align_t) std::array<std::byte, kInlineBytes> inline_buf_{};
  SecureTrackingResource secure_upstream_;
  std::pmr::monotonic_buffer_resource monotonic_;
  std::pmr::unsynchronized_pool_resource pool_;
};

// Tier 2 Arena: Scratch arena for a single SSE delta frame parse & rewrite
// (32KB inline buffer). Reset immediately after co_await async_write so long-lived
// SSE streams maintain flat RSS physical memory with zero steady-state heap traffic.
class ChunkArena {
 public:
  static constexpr std::size_t kInlineBytes = 32 * 1024;

  explicit ChunkArena(
      std::pmr::memory_resource* upstream = std::pmr::get_default_resource()) noexcept
      : monotonic_(inline_buf_.data(), inline_buf_.size(), upstream) {}

  ChunkArena(const ChunkArena&) = delete;
  ChunkArena& operator=(const ChunkArena&) = delete;

  ~ChunkArena() = default;

  [[nodiscard]] std::pmr::memory_resource* resource() noexcept { return &monotonic_; }

  void reset_chunk() noexcept { monotonic_.release(); }

 private:
  alignas(std::max_align_t) std::array<std::byte, kInlineBytes> inline_buf_{};
  std::pmr::monotonic_buffer_resource monotonic_;
};

}  // namespace lexweir::core
