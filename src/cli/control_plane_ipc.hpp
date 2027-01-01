#pragma once

#include "cli/agent_hosting.hpp"
#include "cli/control_plane_store.hpp"
#include "net/gateway_server.hpp"
#include "net/upstream_pool.hpp"
#include "policy/control_plane_protocol.hpp"
#include "policy/policy_loader.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace lexweir::cli {

enum class ControlPlaneTransportKind : std::uint8_t {
  kUnixDomainSocket = 0,
  // Reserved transport abstraction for Windows Named Pipe (`\\.\pipe\lexweir-ctl`).
  kWindowsNamedPipe = 1,
};

struct ControlPlaneEndpointConfig {
  ControlPlaneTransportKind transport{ControlPlaneTransportKind::kUnixDomainSocket};
  // Default UDS path: ~/.lexweir/ctl.sock (or Windows Named Pipe path when kWindowsNamedPipe).
  std::string endpoint_path;
  // Optional 0600 file where the session auth token is written while daemon is active.
  std::string token_file_path;
  // Optional path where compiled immutable policy.yaml snapshots are written atomically on publish.
  std::string policy_snapshot_path;
  // Optional external gateway PID to notify via SIGHUP after snapshot publish (0 = in-process only).
  pid_t target_gateway_pid{0};
  // Optional HOME override forwarded to reversible Agent hosting operations.
  std::string agent_home_dir_override;
  // Optional explicit expected peer UID (defaults to ::geteuid() when override_expected_uid == false).
  bool override_expected_uid{false};
  uid_t expected_uid{0};
  int io_timeout_ms{5000};
};

// Resolves default ~/.lexweir/ctl.sock path.
[[nodiscard]] std::string resolve_default_control_socket_path();

// Resolves default 0600 ctl.token path next to the given control socket path.
[[nodiscard]] std::string resolve_default_control_token_file_path(
    std::string_view control_sock_path);

// Transport-agnostic ControlPlane IPC Server implementing src/policy/control_plane_protocol.hpp
// over local Unix Domain Sockets (same-UID OS peer credentials + constant-time session token),
// with a reserved Windows Named Pipe adapter boundary.
class ControlPlaneIpcServer {
 public:
  using PeerUidResolver = std::function<bool(int client_fd, uid_t& uid_out)>;
  using SighupNotifier = std::function<bool(pid_t pid, std::string& error_out)>;

  ControlPlaneIpcServer(ControlPlaneStore& store,
                        policy::RcuGatewayPolicyManager& policy_mgr,
                        net::GatewayServer* gateway_server = nullptr,
                        policy::RcuGatewayPolicyManager::PostParseBinder policy_binder = {},
                        net::UpstreamPool::DialCallback probe_dialer = {});

  ControlPlaneIpcServer(const ControlPlaneIpcServer&) = delete;
  ControlPlaneIpcServer& operator=(const ControlPlaneIpcServer&) = delete;
  ~ControlPlaneIpcServer();

  // Optional test hooks (default to real OS getpeereid/SO_PEERCRED and ::kill(pid, SIGHUP)).
  void set_peer_uid_resolver_for_test(PeerUidResolver resolver);
  void set_sighup_notifier_for_test(SighupNotifier notifier);
  void set_supported_capabilities_mask_for_test(std::uint64_t mask) noexcept {
    supported_capabilities_mask_.store(mask, std::memory_order_release);
  }
  [[nodiscard]] std::uint64_t supported_capabilities_mask() const noexcept {
    return supported_capabilities_mask_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t blocked_plaintext_write_count() const noexcept {
    return blocked_plaintext_writes_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] bool start(const ControlPlaneEndpointConfig& config,
                           std::string& error_out);
  void stop() noexcept;

  [[nodiscard]] bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::string endpoint_path() const;
  [[nodiscard]] std::string session_token() const;
  [[nodiscard]] ControlPlaneTransportKind transport_kind() const noexcept {
    return config_.transport;
  }

  // Handles one authenticated or unauthenticated IPC frame directly (also invoked by UDS loop).
  [[nodiscard]] std::string dispatch_json_request(std::string_view raw_json,
                                                  bool peer_uid_authorized,
                                                  uid_t peer_uid);

  // Drains any queued lock-free L3 RedactedTraceEvents via the single L4 writer.
  void flush_pending_traces();

 private:
  void accept_loop() noexcept;
  void worker_loop() noexcept;
  void trace_writer_loop() noexcept;
  void drain_gateway_traces() noexcept;
  void handle_client_fd(int client_fd) noexcept;
  [[nodiscard]] bool verify_session_token(std::string_view candidate) const noexcept;

  [[nodiscard]] std::string handle_status_query(
      bool include_upstreams,
      bool include_field_permissions,
      bool include_routes = true,
      bool has_client_capabilities_mask = false,
      std::uint64_t client_capabilities_mask = 0);
  [[nodiscard]] std::string handle_validate_draft(std::string_view yaml_text);
  [[nodiscard]] std::string handle_publish_policy(std::string_view yaml_text,
                                                  std::uint64_t expected_rev);
  [[nodiscard]] std::string handle_set_kill_switch(bool active,
                                                   std::string_view reason);
  [[nodiscard]] std::string handle_probe_upstream(std::string_view upstream_id,
                                                  std::uint32_t timeout_ms);
  [[nodiscard]] std::string handle_list_field_permissions();
  [[nodiscard]] std::string handle_query_traffic_list(
      const policy::TrafficListQueryRequest& req);
  [[nodiscard]] std::string handle_query_traffic_xray_detail(std::uint64_t seq);
  [[nodiscard]] std::string handle_query_cost_and_quota_metrics(
      const policy::CostAndQuotaMetricsRequest& req);
  [[nodiscard]] std::string handle_put_credential(std::string_view id,
                                                  std::string_view kind,
                                                  std::string_view secret);
  [[nodiscard]] std::string handle_list_credentials();
  [[nodiscard]] std::string handle_delete_credential(std::string_view id);
  [[nodiscard]] std::string handle_agent_hosting(std::string_view op,
                                                 std::string_view agent_name,
                                                 std::string_view target_path_override,
                                                 bool force_overwrite_drift);

  ControlPlaneStore& store_;
  policy::RcuGatewayPolicyManager& policy_mgr_;
  net::GatewayServer* gateway_server_{nullptr};
  policy::RcuGatewayPolicyManager::PostParseBinder policy_binder_;
  net::UpstreamPool::DialCallback probe_dialer_;

  ControlPlaneEndpointConfig config_{};
  PeerUidResolver peer_uid_resolver_;
  SighupNotifier sighup_notifier_;

  mutable std::mutex state_mu_;
  mutable std::mutex publish_mu_;
  mutable std::mutex hosting_mu_;
  ScrubbedSecret session_token_;
  std::atomic<int> listen_fd_{-1};
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};
  std::thread accept_thread_;

  std::mutex queue_mu_;
  std::condition_variable queue_cv_;
  std::deque<int> pending_fds_;
  std::vector<int> active_client_fds_;
  std::vector<std::thread> workers_;

  std::mutex trace_drain_mu_;
  std::mutex trace_cv_mu_;
  std::condition_variable trace_stop_cv_;
  std::thread trace_writer_thread_;
  std::atomic<std::uint64_t> supported_capabilities_mask_{
      policy::kMvp12BridgeCapabilitiesMask};
  std::atomic<std::uint64_t> rejected_trace_writes_{0};
  std::atomic<std::uint64_t> blocked_plaintext_writes_{0};
};

// Lightweight UDS IPC client for CLI commands, Studio integration, and E2E tests.
class ControlPlaneIpcClient {
 public:
  explicit ControlPlaneIpcClient(std::string socket_path,
                                 std::string session_token = {},
                                 int timeout_ms = 5000);
  ~ControlPlaneIpcClient() = default;

  [[nodiscard]] bool send_json(std::string_view request_json,
                               std::string& response_json_out,
                               std::string& error_out) const;

 private:
  std::string socket_path_;
  ScrubbedSecret session_token_;
  int timeout_ms_;
};

}  // namespace lexweir::cli
