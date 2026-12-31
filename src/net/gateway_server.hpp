#pragma once

#include "core/arena.hpp"
#include "core/lock_free_ring.hpp"
#include "net/proxy_session.hpp"
#include "net/upstream_pool.hpp"
#include "policy/policy_loader.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lexweir::net {

inline constexpr std::uint8_t kStrippedHeaderAuthorization = 1u << 0;
inline constexpr std::uint8_t kStrippedHeaderXApiKey = 1u << 1;
inline constexpr std::uint8_t kStrippedHeaderXGoogApiKey = 1u << 2;
inline constexpr std::uint8_t kStrippedHeaderAnthropicBeta = 1u << 3;
inline constexpr std::uint8_t kStrippedHeaderAnthropicVersion = 1u << 4;

// Fixed-size, trivially copyable redacted traffic event assembled on L3 hot path
// with zero heap allocations and pushed asynchronously to L4 via lock-free ring.
// NEVER stores raw source code, prompt text, API keys, cookies, or PEM private keys.
struct RedactedTraceEvent {
  std::uint64_t seq{0};
  std::int64_t timestamp_unix_ms{0};
  std::uint64_t policy_rev{0};

  // Full RouteDecision observability fields
  bool allowed{true};
  std::uint16_t reject_http_status{0};
  std::array<char, 64> reject_code{};
  bool audit_logged_confidential{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  policy::WireProto ingress_proto{policy::WireProto::kOpenAiChat};
  policy::WireProto egress_proto{policy::WireProto::kOpenAiChat};
  policy::UpstreamToolMode tool_mode{policy::UpstreamToolMode::kNative};
  policy::UpstreamAuthMode effective_auth_mode{policy::UpstreamAuthMode::kPassthrough};
  bool strip_client_credentials{false};
  std::array<char, 128> stripped_subpath{};
  std::array<char, 128> forwarded_target{};

  // Upstream, trust tier & 429 failover fields
  std::array<char, 64> upstream_id{};
  policy::UpstreamTrustTier trust_tier{policy::UpstreamTrustTier::kPersonalPaid};
  bool failed_over{false};
  bool same_tier_failover{false};
  std::array<char, 64> failover_from_upstream{};
  bool blocked_cross_tier{false};
  std::uint16_t http_status{0};

  // Model & reasoning effort mapping
  std::array<char, 96> model_in{};
  std::array<char, 96> model_out{};
  std::array<char, 24> effort_in{};
  std::array<char, 24> effort_out{};

  // Stripped auth header bitmask (names only), confidential rule & synthetic flag
  std::uint8_t stripped_headers_mask{0};
  policy::ConfidentialRuleKind confidential_rule_kind{
      policy::ConfidentialRuleKind::kNone};
  bool synthetic_self_test{false};

  // Timing & overhead telemetry
  std::uint64_t gateway_overhead_us{0};
  std::uint64_t ttft_ms{0};
  std::uint64_t total_ms{0};

  // SSE / non-streaming usage counters
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};

  // Request structural block byte counts
  std::uint64_t system_bytes{0};
  std::uint64_t tools_bytes{0};
  std::uint64_t history_bytes{0};
  std::uint64_t current_turn_bytes{0};

  std::uint32_t shimmed_tool_calls{0};
};

struct GatewayMetricsSnapshot {
  std::uint64_t total_requests{0};
  std::uint64_t protocol_bridged_requests{0};
  std::uint64_t xml_shimmed_tool_calls{0};
  std::uint64_t policy_blocked_requests{0};
  std::uint64_t policy_audited_requests{0};
  std::uint64_t kill_switch_rejected_requests{0};
  std::uint64_t failover_requests{0};
  std::uint64_t upstream_502_errors{0};
  std::uint64_t total_ttft_us{0};
  std::uint64_t total_streamed_bytes{0};
  std::uint64_t gateway_overhead_p99_us{0};
  std::uint64_t dropped_trace_count{0};
};

// Shared-Nothing Multi-Agent Local Streaming Gateway Server (L3).
// - Zero mutexes on the data plane (atomic listener accept + worker-local pools & arenas).
// - Wires L1B AgentRouter & SIGHUP RcuGatewayPolicyManager + L1A ProtocolBridgeHook &
//   PromptToolShimHook (including chained Claude Code -> Gemini Web XML Tool Shim!)
//   + L3 dual-mode HTTP/TLS 1.3 zero-buffering streaming relay.
class GatewayServer {
 public:
  explicit GatewayServer(policy::RcuGatewayPolicyManager& policy_mgr,
                         UpstreamPool::DialCallback custom_dialer = {},
                         int io_timeout_ms = 180000,
                         int keepalive_idle_timeout_ms = 15000,
                         std::size_t trace_queue_capacity = 1024);

  GatewayServer(const GatewayServer&) = delete;
  GatewayServer& operator=(const GatewayServer&) = delete;

  ~GatewayServer();

  // Binds TCP listener on bind_host:bind_port (pass port == 0 for ephemeral
  // port assignment in `lexweir wrap`) and starts Shared-Nothing worker threads.
  [[nodiscard]] bool start_tcp_listener(std::string_view bind_host,
                                        std::uint16_t bind_port,
                                        std::uint32_t worker_count = 1);

  void stop() noexcept;

  [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
  [[nodiscard]] bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  // Lock-free atomic emergency Kill Switch: when active, every new proxied
  // request fails closed with 503 gateway_killed; disabling restores forwarding
  // immediately without restarting listeners or dropping policy snapshots.
  void set_kill_switch(bool active) noexcept {
    kill_switch_active_.store(active, std::memory_order_release);
  }
  [[nodiscard]] bool is_kill_switch_active() const noexcept {
    return kill_switch_active_.load(std::memory_order_acquire);
  }

  // Lock-free per-upstream 429 cooldown tracking (zero mutex, fixed capacity,
  // steady_clock milliseconds).
  [[nodiscard]] static std::int64_t current_steady_ms() noexcept;
  void mark_upstream_cooldown(std::string_view upstream_id,
                              std::uint32_t cooldown_sec,
                              std::int64_t now_steady_ms) noexcept;
  [[nodiscard]] std::int64_t upstream_cooldown_until_ms(
      std::string_view upstream_id) const noexcept;
  void clear_upstream_cooldowns() noexcept;

  // Services an accepted client stream FD through the full L1B -> L1A -> L3 pipeline.
  // Public so zero-network AF_UNIX socketpair E2E tests exercise 100% identical logic.
  void serve_client_connection(int client_fd,
                               UpstreamPool& worker_pool,
                               core::SessionArena& session_arena,
                               core::ChunkArena& chunk_arena) noexcept;

  [[nodiscard]] GatewayMetricsSnapshot metrics_snapshot() const noexcept;

  // Lock-free redacted trace queue controls (L3 -> L4 asynchronous delivery).
  // Enabled by L4 control plane when attached; overflow drops non-critically
  // without ever blocking L3 request forwarding.
  void set_trace_emission_enabled(bool enabled) noexcept {
    trace_emission_enabled_.store(enabled, std::memory_order_release);
  }
  [[nodiscard]] bool is_trace_emission_enabled() const noexcept {
    return trace_emission_enabled_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool pop_trace_event(RedactedTraceEvent& out) noexcept;
  [[nodiscard]] std::uint64_t dropped_trace_count() const noexcept;
  [[nodiscard]] std::uint64_t gateway_overhead_p99_us() const noexcept;

 private:
  static constexpr std::size_t kMaxCooldownSlots = 64;
  static constexpr std::size_t kOverheadSampleWindow = 512;

  struct AtomicCooldownSlot {
    std::atomic<std::uint64_t> id_hash{0};
    std::atomic<std::int64_t> until_steady_ms{0};
  };

  void worker_accept_loop() noexcept;
  void emit_trace_event(RedactedTraceEvent& ev) noexcept;

  policy::RcuGatewayPolicyManager& policy_mgr_;
  UpstreamPool::DialCallback custom_dialer_;
  int io_timeout_ms_;
  int keepalive_idle_timeout_ms_;

  std::uint64_t nonce_k0_{0};
  std::uint64_t nonce_k1_{0};

  std::atomic<int> listen_fd_{-1};
  std::string active_listen_host_{"127.0.0.1"};
  std::uint16_t bound_port_{0};
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> kill_switch_active_{false};
  std::vector<std::thread> workers_{};

  std::array<AtomicCooldownSlot, kMaxCooldownSlots> cooldown_slots_{};
  std::atomic<std::uint64_t> failover_rr_counter_{0};

  std::atomic<std::uint64_t> total_requests_{0};
  std::atomic<std::uint64_t> bridged_requests_{0};
  std::atomic<std::uint64_t> shimmed_tool_calls_{0};
  std::atomic<std::uint64_t> blocked_requests_{0};
  std::atomic<std::uint64_t> policy_audited_requests_{0};
  std::atomic<std::uint64_t> kill_switch_rejected_requests_{0};
  std::atomic<std::uint64_t> failover_requests_{0};
  std::atomic<std::uint64_t> upstream_502_errors_{0};
  std::atomic<std::uint64_t> total_ttft_us_{0};
  std::atomic<std::uint64_t> total_streamed_bytes_{0};

  std::array<std::atomic<std::uint64_t>, kOverheadSampleWindow> overhead_samples_{};
  std::atomic<std::uint64_t> overhead_sample_seq_{0};
  std::atomic<std::uint64_t> trace_seq_{0};
  std::atomic<std::int64_t> last_trace_ts_ms_{0};
  std::atomic<bool> trace_emission_enabled_{false};
  std::unique_ptr<core::LockFreeRingBuffer<RedactedTraceEvent>> trace_queue_;
};

}  // namespace lexweir::net
