#pragma once

#include "core/arena.hpp"
#include "net/proxy_session.hpp"
#include "net/upstream_pool.hpp"
#include "policy/policy_loader.hpp"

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

  // Services an accepted client stream FD through the full L1B -> L1A -> L3 pipeline.
  // Public so zero-network AF_UNIX socketpair E2E tests exercise 100% identical logic.
  void serve_client_connection(int client_fd,
                               UpstreamPool& worker_pool,
                               core::SessionArena& session_arena,
                               core::ChunkArena& chunk_arena) noexcept;

  [[nodiscard]] GatewayMetricsSnapshot metrics_snapshot() const noexcept;

 private:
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
  std::vector<std::thread> workers_{};

  std::atomic<std::uint64_t> total_requests_{0};
  std::atomic<std::uint64_t> bridged_requests_{0};
  std::atomic<std::uint64_t> shimmed_tool_calls_{0};
  std::atomic<std::uint64_t> blocked_requests_{0};
  std::atomic<std::uint64_t> policy_audited_requests_{0};
  std::atomic<std::uint64_t> upstream_502_errors_{0};
  std::atomic<std::uint64_t> total_ttft_us_{0};
  std::atomic<std::uint64_t> total_streamed_bytes_{0};
};

}  // namespace lexweir::net
