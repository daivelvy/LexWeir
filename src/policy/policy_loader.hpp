#pragma once

#include "policy/agent_router.hpp"
#include "policy/policy_snapshot.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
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
  std::uint8_t allowed_tiers_mask{kAllTrustTiersMask};
  bool has_explicit_allowed_tiers{false};
  UpstreamTrustTier confidential_min_tier{UpstreamTrustTier::kEnterpriseZdr};
};

struct UpstreamCooldownView {
  std::string_view upstream_id;
  std::int64_t cooldown_until_ms{0};
};

struct FailoverSelectionResult {
  const UpstreamEndpointPolicy* selected{nullptr};
  bool failed_over{false};
  bool same_tier_failover{false};
  std::string_view failover_from_upstream_id{};
  bool blocked_cross_tier{false};
  bool confidential_payload{false};
  ConfidentialRuleKind confidential_rule_kind{ConfidentialRuleKind::kNone};
  bool audit_logged_confidential{false};
  std::uint16_t reject_http_status{0};
  std::string_view reject_code{};
};

struct RuntimeGatewayPolicy {
  std::uint64_t generation{1};
  std::string listen_host{"127.0.0.1"};
  std::uint16_t listen_port{3425};
  std::uint32_t workers{2};
  bool audit_only{false};
  bool no_cross_tier_failover{true};
  std::vector<UpstreamEndpointPolicy> upstreams;
  std::vector<AgentRouteBinding> routes;

  [[nodiscard]] std::uint64_t rev() const noexcept { return generation; }

  [[nodiscard]] const UpstreamEndpointPolicy* find_upstream_by_id(
      std::string_view id) const noexcept;

  [[nodiscard]] const AgentRouteBinding* resolve_route_for_agent(
      AgentId agent) const noexcept;

  [[nodiscard]] const UpstreamEndpointPolicy* resolve_upstream_for_agent(
      AgentId agent) const noexcept;

  // Selects an eligible upstream for `agent` honoring 429 cooldowns, weighted
  // same-tier failover, `allowed_tiers`, `confidential_min_tier`, and
  // `no_cross_tier_failover` with zero heap allocations and zero locks.
  [[nodiscard]] FailoverSelectionResult select_upstream_with_failover(
      AgentId agent,
      std::string_view request_body,
      std::span<const UpstreamCooldownView> cooldowns,
      std::int64_t now_ms,
      std::uint64_t rr_hint = 0) const noexcept;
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

  // Monotonically increasing RCU snapshot revision number.
  [[nodiscard]] std::uint64_t rev() const noexcept;

  // Dry-run validates a candidate YAML draft without mutating active() or rev().
  [[nodiscard]] PolicyLoadResult validate_yaml_draft(
      std::string_view yaml_text) const;

  [[nodiscard]] PolicyLoadResult reload_from_yaml(
      std::string_view yaml_text,
      const PostParseBinder& binder = {});

  // Optimistic CAS reload: if expected_rev > 0 and active rev() != expected_rev,
  // fails closed with revision_conflict without mutating active().
  [[nodiscard]] PolicyLoadResult reload_from_yaml_cas(
      std::string_view yaml_text,
      std::uint64_t expected_rev,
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
