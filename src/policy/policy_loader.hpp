#pragma once

#include "policy/agent_router.hpp"
#include "policy/policy_snapshot.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::policy {

struct AgentRouteBinding {
  AgentId agent{AgentId::kUnknown};
  std::string default_upstream_id;
  std::string override_model;
  std::string reasoning_override_model;
  std::string reasoning_model_suffix;
  std::string reasoning_effort_max;
};

struct RuntimeGatewayPolicy {
  std::uint64_t generation{1};
  std::string listen_host{"127.0.0.1"};
  std::uint16_t listen_port{3425};
  std::uint32_t workers{2};
  bool audit_only{false};
  std::vector<UpstreamEndpointPolicy> upstreams;
  std::vector<AgentRouteBinding> routes;

  [[nodiscard]] const UpstreamEndpointPolicy* find_upstream_by_id(
      std::string_view id) const noexcept;

  [[nodiscard]] const AgentRouteBinding* resolve_route_for_agent(
      AgentId agent) const noexcept;

  [[nodiscard]] const UpstreamEndpointPolicy* resolve_upstream_for_agent(
      AgentId agent) const noexcept;
};

struct PolicyLoadResult {
  bool ok{false};
  std::size_t error_line{0};
  std::string error_message;
  std::shared_ptr<const RuntimeGatewayPolicy> policy{};
};

// Parses and validates policy.yaml (listen, upstreams, routes) with exact line
// diagnostics and strict referential integrity checks across route upstream IDs.
[[nodiscard]] PolicyLoadResult parse_gateway_policy_yaml(
    std::string_view yaml_text,
    std::uint64_t next_generation = 1);

// Lock-free RCU runtime policy holder supporting atomic SIGHUP hot-reload.
// Enforces Magpie's TestBrokenFileIsKept rule: any invalid YAML, broken route
// reference, or failed post-parse plugin binder leaves the active immutable
// snapshot completely intact while in-flight SSE sessions finish cleanly.
class RcuGatewayPolicyManager {
 public:
  using PostParseBinder =
      std::function<bool(RuntimeGatewayPolicy&, std::string& error_out)>;

  explicit RcuGatewayPolicyManager(
      std::shared_ptr<const RuntimeGatewayPolicy> initial) noexcept;

  [[nodiscard]] std::shared_ptr<const RuntimeGatewayPolicy> active() const noexcept;

  [[nodiscard]] PolicyLoadResult reload_from_yaml(
      std::string_view yaml_text,
      const PostParseBinder& binder = {});

 private:
  void store_snapshot(std::shared_ptr<const RuntimeGatewayPolicy> next) noexcept;

  std::atomic<std::uint64_t> generation_{1};
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
  std::atomic<std::shared_ptr<const RuntimeGatewayPolicy>> current_;
#else
  mutable std::atomic_flag spin_ = ATOMIC_FLAG_INIT;
  std::shared_ptr<const RuntimeGatewayPolicy> current_;
#endif
};

}  // namespace lexweir::policy
