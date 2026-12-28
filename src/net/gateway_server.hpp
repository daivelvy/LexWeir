#pragma once

#include "core/arena.hpp"
#include "net/proxy_session.hpp"
#include "net/upstream_pool.hpp"
#include "policy/policy_loader.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lexweir::net {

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
                         int keepalive_idle_timeout_ms = 15000);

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

 private:
  static constexpr std::size_t kMaxCooldownSlots = 64;

  struct AtomicCooldownSlot {
    std::atomic<std::uint64_t> id_hash{0};
    std::atomic<std::int64_t> until_steady_ms{0};
  };

  void worker_accept_loop() noexcept;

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
};

}  // namespace lexweir::net
