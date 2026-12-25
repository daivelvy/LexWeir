#include "core/arena.hpp"
#include "guard_test_harness.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#define LEXWEIR_NOINLINE __declspec(noinline)
#define LEXWEIR_EXPORT_NEW
#elif defined(__GNUC__) || defined(__clang__)
#define LEXWEIR_NOINLINE [[gnu::noinline]]
#define LEXWEIR_EXPORT_NEW __attribute__((visibility("default")))
#else
#define LEXWEIR_NOINLINE
#define LEXWEIR_EXPORT_NEW
#endif

// ==============================================================================
// Global Heap & Default PMR Allocation Trap
// (C++20 counterpart to Magpie's inittables_test.go)
//
// Cross-platform notes (Linux libstdc++ ELF vs macOS Apple Clang libc++ Mach-O):
// 1. Overloads scalar, array, and C++17 over-aligned (std::align_val_t) forms
//    with default symbol visibility so macOS dyld interposes libc++ calls.
// 2. Also installs a tracking std::pmr::set_default_resource() hook in scope so
//    any PMR spillover to default_resource is caught deterministically across OSes.
// 3. Uses escape_to_optimizer() in ablation tests so Clang -O2 N3664 heap-elision
//    does not dead-code-eliminate an unused test allocation.
// ==============================================================================
namespace {

thread_local bool g_track_heap = false;
thread_local std::size_t g_heap_alloc_count = 0;
thread_local std::size_t g_heap_alloc_bytes = 0;

template <typename T>
inline void escape_to_optimizer(const T* ptr) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  asm volatile("" : : "r"(ptr) : "memory");
#else
  volatile const void* sink = ptr;
  (void)sink;
#endif
}

void* tracked_aligned_alloc(std::size_t size, std::size_t alignment) {
  if (g_track_heap) {
    ++g_heap_alloc_count;
    g_heap_alloc_bytes += size;
  }
  if (size == 0) {
    size = 1;
  }
  if (alignment <= alignof(std::max_align_t)) {
    if (void* p = std::malloc(size)) {
      return p;
    }
    throw std::bad_alloc{};
  }
#if defined(_MSC_VER)
  if (void* p = _aligned_malloc(size, alignment)) {
    return p;
  }
#else
  void* p = nullptr;
  const std::size_t valid_align =
      std::max(alignment, sizeof(void*));
  if (posix_memalign(&p, valid_align, size) == 0 && p != nullptr) {
    return p;
  }
#endif
  throw std::bad_alloc{};
}

void tracked_free(void* p, bool over_aligned) noexcept {
  if (p == nullptr) {
    return;
  }
#if defined(_MSC_VER)
  if (over_aligned) {
    _aligned_free(p);
    return;
  }
#else
  (void)over_aligned;
#endif
  std::free(p);
}

class TrackingDefaultPmrResource final : public std::pmr::memory_resource {
 public:
  explicit TrackingDefaultPmrResource(std::pmr::memory_resource* upstream) noexcept
      : upstream_(upstream) {}

 private:
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    if (g_track_heap) {
      ++g_heap_alloc_count;
      g_heap_alloc_bytes += bytes;
    }
    return upstream_->allocate(bytes, alignment);
  }

  void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
    upstream_->deallocate(p, bytes, alignment);
  }

  [[nodiscard]] bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  std::pmr::memory_resource* upstream_;
};

struct ScopedHeapBudgetGuard {
  ScopedHeapBudgetGuard() noexcept
      : prev_default_(std::pmr::get_default_resource()),
        pmr_hook_(prev_default_) {
    std::pmr::set_default_resource(&pmr_hook_);
    g_heap_alloc_count = 0;
    g_heap_alloc_bytes = 0;
    g_track_heap = true;
  }

  ~ScopedHeapBudgetGuard() noexcept {
    g_track_heap = false;
    std::pmr::set_default_resource(prev_default_);
  }

  [[nodiscard]] std::size_t alloc_count() const noexcept { return g_heap_alloc_count; }
  [[nodiscard]] std::size_t alloc_bytes() const noexcept { return g_heap_alloc_bytes; }

 private:
  std::pmr::memory_resource* prev_default_;
  TrackingDefaultPmrResource pmr_hook_;
};

bool raw_span_contains(std::span<const std::byte> haystack,
                       std::string_view needle) noexcept {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const auto* begin = reinterpret_cast<const char*>(haystack.data());
  const auto* end = begin + haystack.size();
  return std::search(begin, end, needle.begin(), needle.end()) != end;
}

}  // namespace

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new(std::size_t size) {
  return tracked_aligned_alloc(size, alignof(std::max_align_t));
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new[](std::size_t size) {
  return tracked_aligned_alloc(size, alignof(std::max_align_t));
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new(std::size_t size,
                                                       std::align_val_t al) {
  return tracked_aligned_alloc(size, static_cast<std::size_t>(al));
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new[](std::size_t size,
                                                         std::align_val_t al) {
  return tracked_aligned_alloc(size, static_cast<std::size_t>(al));
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p) noexcept {
  tracked_free(p, false);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p,
                                                         std::size_t) noexcept {
  tracked_free(p, false);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p) noexcept {
  tracked_free(p, false);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p,
                                                           std::size_t) noexcept {
  tracked_free(p, false);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p,
                                                         std::align_val_t) noexcept {
  tracked_free(p, true);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p,
                                                         std::size_t,
                                                         std::align_val_t) noexcept {
  tracked_free(p, true);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p,
                                                           std::align_val_t) noexcept {
  tracked_free(p, true);
}

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p,
                                                           std::size_t,
                                                           std::align_val_t) noexcept {
  tracked_free(p, true);
}

// ==============================================================================
// Guard Test 1: Steady-State SSE ChunkArena Performs Zero Global Heap Allocations
// ==============================================================================
TEST(LexWeirArenaBudgetGuards, ChunkArenaSteadyStateTenThousandFramesZeroHeap) {
  lexweir::core::ChunkArena chunk_arena;

  ScopedHeapBudgetGuard heap_guard;

  // Simulate 10,000 consecutive SSE delta JSON frames parsed, transformed,
  // and flushed within the 32KB inline buffer.
  for (int frame = 0; frame < 10000; ++frame) {
    std::pmr::string sse_frame(chunk_arena.resource());
    sse_frame.reserve(2048);
    sse_frame.append(
        "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"");
    sse_frame.append("mysql://prod_user:__AIGW_SEC_0001_@10.20.30.40:3306/billing");
    sse_frame.append("\"}}\n\n");
    escape_to_optimizer(sse_frame.data());

    std::pmr::vector<std::size_t> token_offsets(chunk_arena.resource());
    token_offsets.reserve(16);
    for (std::size_t idx = 0; idx < 8; ++idx) {
      token_offsets.push_back(idx * 32);
    }
    escape_to_optimizer(token_offsets.data());

    // Immediate reset after simulated co_await async_write
    chunk_arena.reset_chunk();
  }

  EXPECT_EQ(heap_guard.alloc_count(), 0u)
      << "ChunkArena leaked allocations to global ::operator new during steady-state SSE streaming!";
  EXPECT_EQ(heap_guard.alloc_bytes(), 0u);
}

// ==============================================================================
// Guard Test 2: SessionArena Secret Vault Zero Heap Within 16KB + Physical Wipe
// ==============================================================================
TEST(LexWeirArenaBudgetGuards, SessionArenaZeroHeapAndPhysicalCanaryWipe) {
  static constexpr std::string_view kCanarySecret =
      "sk-live-CANARY-99887766554433221100-SECRET";
  // Even after std::pmr::unsynchronized_pool_resource overwrites the first 8 bytes
  // with an intrusive free-list pointer on libc++, the tail bytes would linger
  // in memory unless wipe_and_reset() physically zeroes the inline buffer!
  static constexpr std::string_view kCanaryTail = "CANARY-99887766554433221100-SECRET";
  static constexpr std::string_view kPlaceholder = "__AIGW_SEC_0001_";

  lexweir::core::SessionArena session_arena;

  {
    ScopedHeapBudgetGuard heap_guard;

    std::pmr::vector<std::pair<std::pmr::string, std::pmr::string>> vault_entries(
        session_arena.resource());
    vault_entries.reserve(8);
    vault_entries.emplace_back(
        std::pmr::string(kPlaceholder, session_arena.resource()),
        std::pmr::string(kCanarySecret, session_arena.resource()));
    escape_to_optimizer(vault_entries.data());

    EXPECT_EQ(heap_guard.alloc_count(), 0u)
        << "SessionArena allocated on global heap despite fitting well inside 16KB inline capacity!";
    EXPECT_EQ(session_arena.spillover_count(), 0u);

    // Verify full plaintext canary resides in inline backing buffer while live
    ASSERT_TRUE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret))
        << "Precondition failed: live canary secret was not placed in SessionArena inline buffer.";
  }

  // Verify residual tail bytes still linger after container destructor BEFORE physical wipe
  ASSERT_TRUE(raw_span_contains(session_arena.raw_inline_view(), kCanaryTail))
      << "Expected residual canary tail bytes in pool memory prior to physical wipe.";

  // Trigger session teardown wipe and prove physical memory bytes are scrubbed
  session_arena.wipe_and_reset();

  EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanarySecret))
      << "CRITICAL SECURITY REGRESSION: Full canary secret survived SessionArena::wipe_and_reset()!";
  EXPECT_FALSE(raw_span_contains(session_arena.raw_inline_view(), kCanaryTail))
      << "CRITICAL SECURITY REGRESSION: Residual canary tail survived SessionArena::wipe_and_reset()!";
}

// ==============================================================================
// Guard Test 3: Ablation Proof That Heap Trap Actually Catches Escaped Allocations
// ==============================================================================
TEST(LexWeirArenaBudgetGuards, AblationProvesGlobalHeapTrapCatchesNonPmrEscape) {
  ScopedHeapBudgetGuard heap_guard;

  // Deliberately allocate a non-SSO std::string (> 32 bytes) on default global heap
  // and prevent Clang N3664 Heap Allocation Elision from optimizing it away.
  std::string escaped_heap_string(128, 'X');
  escape_to_optimizer(escaped_heap_string.data());
  ASSERT_EQ(escaped_heap_string.size(), 128u);

  EXPECT_TRUE(heap_guard.alloc_count() >= 1u)
      << "Heap allocation trap failed to detect an escaped global heap allocation!";
  EXPECT_TRUE(heap_guard.alloc_bytes() >= 128u);
}

int main(int argc, char** argv) {
#if defined(LEXWEIR_HAS_GTEST)
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
#else
  (void)argc;
  (void)argv;
  return lexweir::guards::harness::run_all_tests();
#endif
}
