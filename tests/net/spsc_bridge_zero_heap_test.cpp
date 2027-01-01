#include "core/lock_free_ring.hpp"
#include "guard_test_harness.hpp"
#include "net/gateway_server.hpp"
#include "pipeline/context_slimming.hpp"
#include "pipeline/secret_vault.hpp"
#include "pipeline/sse_restorer.hpp"
#include "policy/policy_loader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <new>
#include <span>
#include <string>
#include <string_view>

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
  const std::size_t valid_align = std::max(alignment, sizeof(void*));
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

lexweir::pipeline::SecretSlotSummary make_sample_slot(std::string_view slot_id,
                                                      std::string_view masked,
                                                      std::size_t orig_len,
                                                      std::uint32_t occ) noexcept {
  lexweir::pipeline::SecretSlotSummary s{};
  std::memcpy(s.slot_id.data(),
              slot_id.data(),
              std::min(slot_id.size(), s.slot_id.size()));
  s.detector_kind = lexweir::pipeline::SecretDetectorKind::kProviderApiKey;
  s.charset_class = lexweir::pipeline::CharsetClass::kMixed;
  s.shannon_entropy = 4.35;
  s.masked_preview_len = std::min(masked.size(), s.masked_preview.size());
  std::memcpy(s.masked_preview.data(), masked.data(), s.masked_preview_len);
  s.original_byte_len = orig_len;
  s.occurrences = occ;
  return s;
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

TEST(SpscBridgeZeroHeapTest,
     SpscRingAndRedactionSummaryPopulationMaintainZeroGlobalHeapAllocations) {
  using namespace lexweir;

  core::SpscRingBuffer<net::RedactedTraceEvent> ring(16);
  ASSERT_EQ(ring.capacity(), 16u);

  const std::array<pipeline::SecretSlotSummary, 2> slots = {
      make_sample_slot("__LEXW_SEC_0001_", "****7788", 42, 2),
      make_sample_slot("__LEXW_SEC_0002_", "****", 8, 1),
  };
  pipeline::RestorerChannelTelemetry restorer_tel{};
  restorer_tel.total_restored = 5;
  restorer_tel.per_channel_restored[0] = 1;
  restorer_tel.per_channel_restored[1] = 2;
  restorer_tel.per_channel_restored[2] = 1;
  restorer_tel.per_channel_restored[3] = 1;
  restorer_tel.unknown_placeholders_passthrough = 1;
  restorer_tel.holdback_flushes = 2;
  restorer_tel.max_hold_bytes_observed = 15;

  pipeline::SecretWipeReceipt wipe{};
  wipe.wiped = true;
  wipe.slots_wiped = 2;
  wipe.plaintext_bytes_wiped = 50;
  wipe.arena_inline_bytes_wiped = core::SessionArena::kInlineBytes;
  wipe.spillover_blocks_wiped = 0;

  pipeline::ContextSlimmingReport slim{};
  slim.tokens_before_estimate = 1800;
  slim.tokens_after_estimate = 600;
  slim.tokens_saved_log_compactor = 1200;
  slim.log_lines_compacted = 140;
  slim.log_compactor_applied = true;

  {
    ScopedHeapBudgetGuard heap_guard;
    net::RedactedTraceEvent out{};
    for (std::uint64_t i = 1; i <= 10000; ++i) {
      net::RedactedTraceEvent ev{};
      ev.seq = i;
      ev.http_status = 200;
      net::populate_trace_redaction_summary_zero_heap(
          ev, slots, restorer_tel, wipe, slim, 1767300000000LL);
      ASSERT_TRUE(ring.try_push(ev));
      ASSERT_TRUE(ring.try_pop(out));
      escape_to_optimizer(&out);
    }

    EXPECT_EQ(heap_guard.alloc_count(), 0u)
        << "L3 SPSC summary population + try_push/try_pop leaked global heap allocations!";
    EXPECT_EQ(heap_guard.alloc_bytes(), 0u);
    EXPECT_EQ(out.seq, 10000u);
    EXPECT_EQ(out.vault_slots_count, 2u);
    EXPECT_EQ(std::string_view(out.vault_slots[0].masked_preview.data(),
                               out.vault_slots[0].masked_preview_len),
              "****7788");
    EXPECT_EQ(std::string_view(out.vault_slots[1].masked_preview.data(),
                               out.vault_slots[1].masked_preview_len),
              "****");
    EXPECT_EQ(out.restorer_stats.total_restored, 5u);
    EXPECT_EQ(out.restorer_stats.anthropic_input_json_delta_restored, 2u);
    EXPECT_TRUE(out.wipe_receipt.wiped);
    EXPECT_EQ(out.slimming_summary.tokens_saved_log_compactor, 1200u);

    // Overflow drops non-blockingly and counts drops with 0 heap allocations.
    for (std::uint64_t i = 0; i < 24; ++i) {
      net::RedactedTraceEvent ev{};
      ev.seq = i + 1;
      const bool pushed = ring.try_push(ev);
      if (i < 16) {
        EXPECT_TRUE(pushed);
      } else {
        EXPECT_FALSE(pushed);
      }
    }
    EXPECT_EQ(ring.dropped_count(), 8u);
    EXPECT_EQ(heap_guard.alloc_count(), 0u);
  }
}

TEST(SpscBridgeZeroHeapTest, GatewayServerEmitSpscTracePathAllocatesZeroHeap) {
  using namespace lexweir;

  static constexpr std::string_view kYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
upstreams:
  - id: local_vllm
    host: 127.0.0.1
    port: 8000
    tls: false
    protocol: openai_chat
    trust_tier: local_private
    auth_mode: none
routes:
  - agent: zcode
    default_upstream: local_vllm
)";
  const auto parsed = policy::parse_gateway_policy_yaml(kYaml, 1);
  ASSERT_TRUE(parsed.ok) << parsed.error_message;
  policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);
  net::GatewayServer gateway(policy_mgr, {}, 5000, 5000, /*trace_queue_capacity=*/64);
  gateway.set_trace_emission_enabled(true);

  const std::array<pipeline::SecretSlotSummary, 1> slots = {
      make_sample_slot("__LEXW_SEC_0001_", "****9988", 36, 1),
  };
  pipeline::RestorerChannelTelemetry restorer_tel{};
  restorer_tel.total_restored = 1;
  restorer_tel.per_channel_restored[2] = 1;
  pipeline::SecretWipeReceipt wipe{};
  wipe.wiped = true;
  wipe.slots_wiped = 1;
  wipe.plaintext_bytes_wiped = 36;
  wipe.arena_inline_bytes_wiped = core::SessionArena::kInlineBytes;
  pipeline::ContextSlimmingReport slim{};
  slim.tokens_before_estimate = 500;
  slim.tokens_after_estimate = 250;
  slim.tokens_saved_log_compactor = 250;
  slim.log_compactor_applied = true;

  {
    ScopedHeapBudgetGuard heap_guard;
    net::RedactedTraceEvent popped{};
    for (int i = 0; i < 5000; ++i) {
      net::RedactedTraceEvent ev{};
      ev.policy_rev = 1;
      ev.agent = policy::AgentId::kZCode;
      ev.http_status = 200;
      ev.gateway_overhead_us = 120;
      net::populate_trace_redaction_summary_zero_heap(
          ev, slots, restorer_tel, wipe, slim, 1767300001000LL);
      ASSERT_TRUE(gateway.emit_spsc_trace_event(ev));
      ASSERT_TRUE(gateway.pop_trace_event(popped));
      escape_to_optimizer(&popped);
    }

    EXPECT_EQ(heap_guard.alloc_count(), 0u)
        << "GatewayServer::emit_spsc_trace_event allocated on global heap!";
    EXPECT_EQ(heap_guard.alloc_bytes(), 0u);
    EXPECT_EQ(popped.seq, 5000u);
    EXPECT_EQ(popped.vault_slots_count, 1u);
    EXPECT_EQ(popped.restorer_stats.openai_delta_content_restored, 1u);
    EXPECT_TRUE(popped.wipe_receipt.wiped);
    EXPECT_EQ(popped.slimming_summary.tokens_saved_log_compactor, 250u);

    // Fill 64 slots + 10 overflow pushes -> zero blocking, zero heap, dropped == 10.
    for (int i = 0; i < 74; ++i) {
      net::RedactedTraceEvent ev{};
      ev.http_status = 200;
      const bool ok = gateway.emit_spsc_trace_event(ev);
      if (i < 64) {
        EXPECT_TRUE(ok);
      } else {
        EXPECT_FALSE(ok);
      }
    }
    EXPECT_EQ(gateway.dropped_trace_count(), 10u);
    EXPECT_EQ(heap_guard.alloc_count(), 0u);
  }
}

TEST(SpscBridgeZeroHeapTest, AblationSelfTestProvesGlobalHeapTrapCatchesEscape) {
  ScopedHeapBudgetGuard heap_guard;
  std::string escaped(128, 'Z');
  escape_to_optimizer(escaped.data());
  ASSERT_EQ(escaped.size(), 128u);
  EXPECT_TRUE(heap_guard.alloc_count() >= 1u)
      << "Global heap trap failed to detect escaped heap allocation!";
  EXPECT_TRUE(heap_guard.alloc_bytes() >= 128u);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
