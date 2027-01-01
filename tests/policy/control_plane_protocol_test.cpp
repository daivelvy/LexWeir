#include "policy/control_plane_protocol.hpp"

#include "guard_test_harness.hpp"
#include "policy/policy_loader.hpp"

#include <string_view>

TEST(ControlPlaneProtocolTest, LocksVersionOpsErrorsAndThreeLevelFieldPermissions) {
  using namespace lexweir::policy;

  EXPECT_EQ(kControlPlaneProtocolVersion, 1u);
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kStatusQuery), "status_query");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kValidateDraft), "validate_draft");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kPublishPolicy), "publish_policy");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kSetKillSwitch), "set_kill_switch");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kProbeUpstream), "probe_upstream");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kListFieldPermissions),
            "list_field_permissions");

  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kOk), "ok");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kPolicySyntaxError),
            "policy_syntax_error");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kPolicyReferenceError),
            "policy_reference_error");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kPolicyConstraintViolation),
            "policy_constraint_violation");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kRevisionConflict),
            "revision_conflict");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kGatewayKilled),
            "gateway_killed");

  // Enterprise 3-level governance: editable | constrained | locked
  EXPECT_EQ(field_permission_label(FieldPermissionLevel::kEditable), "editable");
  EXPECT_EQ(field_permission_label(FieldPermissionLevel::kConstrained), "constrained");
  EXPECT_EQ(field_permission_label(FieldPermissionLevel::kLocked), "locked");
  EXPECT_TRUE(is_field_mutation_permitted(FieldPermissionLevel::kEditable));
  EXPECT_TRUE(is_field_mutation_permitted(FieldPermissionLevel::kConstrained));
  EXPECT_FALSE(is_field_mutation_permitted(FieldPermissionLevel::kLocked));

  ControlStatusResponse status{};
  status.gateway_running = true;
  status.kill_switch_active = false;
  status.no_cross_tier_failover = true;
  status.active_rev = 7;
  status.listen_host = "127.0.0.1";
  status.listen_port = 3425;
  status.field_permissions.push_back(FieldPermissionDescriptor{
      "no_cross_tier_failover",
      FieldPermissionLevel::kLocked,
      "must_be_true",
      "enterprise_admin",
      "Cross-tier failover is locked by organization security policy",
  });
  status.field_permissions.push_back(FieldPermissionDescriptor{
      "routes.zcode.confidential_min_tier",
      FieldPermissionLevel::kConstrained,
      "tier<=enterprise_zdr",
      "enterprise_admin",
      "Confidential code cannot leave Tier 0/1",
  });
  status.field_permissions.push_back(FieldPermissionDescriptor{
      "routes.zcode.override_model",
      FieldPermissionLevel::kEditable,
      "",
      "",
      "",
  });

  ASSERT_EQ(status.field_permissions.size(), 3u);
  EXPECT_FALSE(is_field_mutation_permitted(status.field_permissions[0].level));
  EXPECT_TRUE(is_field_mutation_permitted(status.field_permissions[1].level));
  EXPECT_TRUE(is_field_mutation_permitted(status.field_permissions[2].level));
}

TEST(ControlPlaneProtocolTest, DraftValidationAndOptimisticCasPublishTrackMonotonicRev) {
  using namespace lexweir::policy;

  static constexpr std::string_view kRev1Yaml = R"(
no_cross_tier_failover: true
upstreams:
  - id: corp_zdr_a
    host: zdr-a.corp.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 2
    cooldown_sec: 45
routes:
  - agent: zcode
    default_upstream: corp_zdr_a
    allowed_tiers: [local_private, enterprise_zdr]
    confidential_min_tier: enterprise_zdr
)";

  const auto init = parse_gateway_policy_yaml(kRev1Yaml, 1);
  ASSERT_TRUE(init.ok) << init.error_message;
  RcuGatewayPolicyManager mgr(init.policy);
  EXPECT_EQ(mgr.rev(), 1u);

  // Dry-run draft validation succeeds without mutating active rev()
  static constexpr std::string_view kRev2Yaml = R"(
no_cross_tier_failover: true
upstreams:
  - id: corp_local
    host: 127.0.0.1
    port: 8000
    tls: false
    protocol: openai_chat
    trust_tier: local_private
    weight: 3
    cooldown_sec: 30
routes:
  - agent: zcode
    default_upstream: corp_local
    allowed_tiers: [local_private]
    confidential_min_tier: local_private
)";
  const auto dry = mgr.validate_yaml_draft(kRev2Yaml);
  ASSERT_TRUE(dry.ok) << dry.error_message;
  EXPECT_EQ(mgr.rev(), 1u);
  EXPECT_EQ(mgr.active()->resolve_upstream_for_agent(AgentId::kZCode)->id, "corp_zdr_a");

  // Optimistic CAS publish with stale expected_rev MUST fail closed without mutating rev()
  const auto stale_cas = mgr.reload_from_yaml_cas(kRev2Yaml, /*expected_rev=*/99);
  EXPECT_FALSE(stale_cas.ok);
  EXPECT_TRUE(stale_cas.error_message.find("revision_conflict") != std::string::npos);
  EXPECT_EQ(mgr.rev(), 1u);

  // Optimistic CAS publish with matching expected_rev=1 advances rev() to 2
  const auto ok_cas = mgr.reload_from_yaml_cas(kRev2Yaml, /*expected_rev=*/1);
  ASSERT_TRUE(ok_cas.ok) << ok_cas.error_message;
  EXPECT_EQ(mgr.rev(), 2u);
  EXPECT_EQ(mgr.active()->rev(), 2u);
  EXPECT_EQ(mgr.active()->resolve_upstream_for_agent(AgentId::kZCode)->id, "corp_local");

  // Populate ControlPlane publish / kill-switch / probe response DTOs cleanly
  PolicyPublishResponse pub_resp{};
  pub_resp.ok = ok_cas.ok;
  pub_resp.previous_rev = 1;
  pub_resp.published_rev = mgr.rev();
  EXPECT_EQ(pub_resp.published_rev, 2u);

  KillSwitchToggleResponse ks_resp{};
  ks_resp.ok = true;
  ks_resp.previous_active = false;
  ks_resp.active = true;
  ks_resp.active_rev = mgr.rev();
  EXPECT_TRUE(ks_resp.active);

  ProbeResponse probe_resp{};
  probe_resp.ok = true;
  probe_resp.reachable = true;
  probe_resp.http_status = 200;
  probe_resp.latency_ms = 3;
  probe_resp.active_rev = mgr.rev();
  EXPECT_TRUE(probe_resp.reachable);
}

TEST(ControlPlaneProtocolTest,
     LocksMvp11ObservabilityOpsCapabilitiesConservedMathAndRuleKinds) {
  using namespace lexweir::policy;

  // Backward-compatible protocol v1 + new Ops 7 & 8
  EXPECT_EQ(kControlPlaneProtocolVersion, 1u);
  EXPECT_EQ(static_cast<std::uint8_t>(ControlPlaneOp::kQueryTrafficList), 7u);
  EXPECT_EQ(static_cast<std::uint8_t>(ControlPlaneOp::kQueryCostAndQuotaMetrics), 8u);
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kQueryTrafficList),
            "query_traffic_list");
  EXPECT_EQ(control_plane_op_label(ControlPlaneOp::kQueryCostAndQuotaMetrics),
            "query_cost_and_quota_metrics");
  EXPECT_EQ(control_plane_error_label(ControlPlaneErrorCode::kRedactionViolation),
            "redaction_violation");

  // Capability bitmask negotiation
  EXPECT_TRUE((kAllMvp11CapabilitiesMask & kCapabilityCoreControlPlane) != 0u);
  EXPECT_TRUE((kAllMvp11CapabilitiesMask & kCapabilityTrafficListQuery) != 0u);
  EXPECT_TRUE((kAllMvp11CapabilitiesMask & kCapabilityCostAndQuotaMetrics) != 0u);
  EXPECT_TRUE((kAllMvp11CapabilitiesMask & kCapabilityRedactedTrafficPipeline) != 0u);
  EXPECT_TRUE((kAllMvp11CapabilitiesMask & kCapabilitySyntheticSelfTestFilter) != 0u);

  // Filter / window / group labels
  EXPECT_EQ(traffic_status_filter_label(TrafficStatusFilter::kBlocked), "blocked");
  EXPECT_EQ(traffic_status_filter_label(TrafficStatusFilter::kFailover429), "failover_429");
  EXPECT_EQ(traffic_status_filter_label(TrafficStatusFilter::kConfidential), "confidential");
  EXPECT_EQ(traffic_status_filter_label(TrafficStatusFilter::kSlow), "slow");
  EXPECT_EQ(metrics_time_window_label(MetricsTimeWindow::kLast24Hours), "24h");
  EXPECT_EQ(metrics_time_window_label(MetricsTimeWindow::kLast7Days), "7d");
  EXPECT_EQ(metrics_time_window_label(MetricsTimeWindow::kLast30Days), "30d");
  EXPECT_EQ(metrics_group_by_label(MetricsGroupBy::kTier), "tier");
  EXPECT_EQ(metrics_group_by_label(MetricsGroupBy::kAgent), "agent");
  EXPECT_EQ(metrics_group_by_label(MetricsGroupBy::kUpstream), "upstream");

  // Confidential rule classification
  EXPECT_EQ(detect_confidential_rule_kind("-----BEGIN RSA PRIVATE KEY-----\nMIIE"),
            ConfidentialRuleKind::kPemPrivateKey);
  EXPECT_EQ(detect_confidential_rule_kind("read .env.prod please"),
            ConfidentialRuleKind::kEnvProd);
  EXPECT_EQ(detect_confidential_rule_kind("edit src/combat/formulas/dmg.cpp"),
            ConfidentialRuleKind::kProtectedPath);
  EXPECT_EQ(detect_confidential_rule_kind("// @confidential\nint secret = 1;"),
            ConfidentialRuleKind::kConfidentialCommentTag);
  EXPECT_EQ(detect_confidential_rule_kind("Mentioning `@confidential` in markdown prose"),
            ConfidentialRuleKind::kNone);

  // Exact 100.00% (10000 bps) conservation on non-terminating thirds (1:1:1:0)
  PromptCompositionBreakdown thirds{};
  thirds.system_bytes = 100;
  thirds.tools_bytes = 100;
  thirds.history_bytes = 100;
  thirds.current_turn_bytes = 0;
  const auto alloc = distribute_conserved_u64<4>({100, 100, 100, 0}, 1000);
  EXPECT_EQ(alloc[0] + alloc[1] + alloc[2] + alloc[3], 1000u);
  thirds.system_tokens = alloc[0];
  thirds.tools_tokens = alloc[1];
  thirds.history_tokens = alloc[2];
  thirds.current_turn_tokens = alloc[3];
  finalize_prompt_composition_breakdown(thirds);
  EXPECT_EQ(thirds.system_pct_bps + thirds.tools_pct_bps +
                thirds.history_pct_bps + thirds.current_turn_pct_bps,
            10000u);
  EXPECT_EQ(thirds.current_turn_pct_bps, 0u);

  // Arbitrary prime weights conservation (7:11:13:19)
  const auto prime_bps = compute_conserved_ratio_bps<4>({7, 11, 13, 19});
  EXPECT_EQ(prime_bps[0] + prime_bps[1] + prime_bps[2] + prime_bps[3], 10000u);

  // Zero-input conservation returns all zeros
  PromptCompositionBreakdown empty{};
  finalize_prompt_composition_breakdown(empty);
  EXPECT_EQ(empty.system_pct_bps + empty.tools_pct_bps +
                empty.history_pct_bps + empty.current_turn_pct_bps,
            0u);

  // FailoverSelectionResult records failover_from_upstream_id & same_tier_failover
  static constexpr std::string_view kFailoverYaml = R"(
no_cross_tier_failover: true
upstreams:
  - id: corp_zdr_a
    host: zdr-a.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 2
    cooldown_sec: 60
  - id: corp_zdr_b
    host: zdr-b.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 2
    cooldown_sec: 60
routes:
  - agent: zcode
    default_upstream: corp_zdr_a
)";
  const auto loaded = parse_gateway_policy_yaml(kFailoverYaml, 1);
  ASSERT_TRUE(loaded.ok) << loaded.error_message;
  const UpstreamCooldownView cd[1] = {{"corp_zdr_a", 5000}};
  const auto sel = loaded.policy->select_upstream_with_failover(
      AgentId::kZCode, "{\"messages\":[]}", cd, /*now_ms=*/1000, /*rr_hint=*/0);
  ASSERT_TRUE(sel.selected != nullptr);
  EXPECT_EQ(sel.selected->id, "corp_zdr_b");
  EXPECT_TRUE(sel.failed_over);
  EXPECT_TRUE(sel.same_tier_failover);
  EXPECT_EQ(sel.failover_from_upstream_id, "corp_zdr_a");
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
