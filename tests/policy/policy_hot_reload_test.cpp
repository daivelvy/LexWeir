#include "guard_test_harness.hpp"
#include "policy/policy_loader.hpp"

#include <string_view>

TEST(PolicyHotReloadTest, ParsesZCodeDesktopAndGeminiWebSidecarPolicyCleanly) {
  using namespace lexweir::policy;

  static constexpr std::string_view kValidYaml = R"(
# LexWeir daemon configuration for ZCode Desktop & Claude Code
listen:
  host: 127.0.0.1
  port: 3425
  workers: 2

upstreams:
  - id: glm_official
    host: open.bigmodel.cn
    port: 443
    tls: true
    protocol: openai_chat
    tool_mode: native
    trust_tier: personal_paid
    auth_mode: passthrough

  - id: local_gemini_web
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: none

routes:
  - agent: zcode
    default_upstream: local_gemini_web
  - agent: claude
    default_upstream: glm_official
    override_model: glm-5.4
)";

  const auto res = parse_gateway_policy_yaml(kValidYaml, 1);
  ASSERT_TRUE(res.ok) << res.error_message;
  ASSERT_TRUE(res.policy != nullptr);
  EXPECT_EQ(res.policy->listen_host, "127.0.0.1");
  EXPECT_EQ(res.policy->listen_port, 3425);
  EXPECT_EQ(res.policy->workers, 2u);
  ASSERT_EQ(res.policy->upstreams.size(), 2u);

  const auto* zcode_up = res.policy->resolve_upstream_for_agent(AgentId::kZCode);
  ASSERT_TRUE(zcode_up != nullptr);
  EXPECT_EQ(zcode_up->id, "local_gemini_web");
  EXPECT_EQ(zcode_up->port, 4982);
  EXPECT_FALSE(zcode_up->tls);
  EXPECT_EQ(zcode_up->tool_mode, UpstreamToolMode::kXmlShim);
  EXPECT_EQ(zcode_up->trust_tier, UpstreamTrustTier::kWebSessionSidecar);
}

TEST(PolicyHotReloadTest, BrokenYamlOrMissingUpstreamKeepsOldSnapshotAndInFlightSessionsSafe) {
  using namespace lexweir::policy;

  static constexpr std::string_view kGen1Yaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: local_gemini_web
    host: 127.0.0.1
    port: 4982
    tls: false
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: none
routes:
  - agent: zcode
    default_upstream: local_gemini_web
)";

  const auto init = parse_gateway_policy_yaml(kGen1Yaml, 1);
  ASSERT_TRUE(init.ok);
  RcuGatewayPolicyManager mgr(init.policy);

  // Simulate an in-flight SSE stream holding shared_ptr to generation 1
  const auto in_flight_snapshot = mgr.active();
  ASSERT_EQ(in_flight_snapshot->generation, 1u);

  // SIGHUP #1: Broken policy.yaml referencing a non-existent upstream ID ("typo_missing_upstream")
  static constexpr std::string_view kBrokenRefYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: local_gemini_web
    host: 127.0.0.1
    port: 4982
routes:
  - agent: zcode
    default_upstream: typo_missing_upstream
)";

  const auto bad_reload = mgr.reload_from_yaml(kBrokenRefYaml);
  EXPECT_FALSE(bad_reload.ok)
      << "Broken upstream reference in policy.yaml was erroneously accepted!";
  EXPECT_TRUE(bad_reload.error_line > 0u);

  // Magpie TestBrokenFileIsKept invariant: active snapshot MUST still be generation 1!
  const auto after_bad = mgr.active();
  EXPECT_EQ(after_bad->generation, 1u);
  EXPECT_EQ(after_bad.get(), in_flight_snapshot.get());

  // SIGHUP #2: Valid generation 2 update atomically advances active() while in-flight keeps gen 1
  static constexpr std::string_view kGen2Yaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: intranet_vllm
    host: 10.0.10.50
    port: 8000
    tls: false
    protocol: openai_chat
    tool_mode: native
    trust_tier: local_private
    auth_mode: none
routes:
  - agent: zcode
    default_upstream: intranet_vllm
)";

  const auto good_reload = mgr.reload_from_yaml(kGen2Yaml);
  ASSERT_TRUE(good_reload.ok) << good_reload.error_message;

  const auto after_good = mgr.active();
  EXPECT_EQ(after_good->generation, 2u);
  EXPECT_EQ(after_good->resolve_upstream_for_agent(AgentId::kZCode)->id, "intranet_vllm");
  // In-flight SSE stream still safely reads generation 1 without dangling pointers or locks!
  EXPECT_EQ(in_flight_snapshot->generation, 1u);
  EXPECT_EQ(in_flight_snapshot->resolve_upstream_for_agent(AgentId::kZCode)->id, "local_gemini_web");
}

TEST(PolicyHotReload, ParsesAndValidatesReasoningRouteMappingFields) {
  using namespace lexweir::policy;
  static constexpr std::string_view kValidReasoningYaml = R"(
upstreams:
  - id: external_web2api
    host: 127.0.0.1
    port: 8888
    tls: false
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: replace
routes:
  - agent: zcode
    default_upstream: external_web2api
    override_model: gemini-3.1-pro
    reasoning_model_suffix: "@think=high"
    reasoning_effort_max: high
  - agent: default
    default_upstream: external_web2api
    reasoning_override_model: gemini-3.1-pro-thinking
    reasoning_effort_max: high
)";

  const auto res = parse_gateway_policy_yaml(kValidReasoningYaml, 1);
  ASSERT_TRUE(res.ok) << res.error_message;
  ASSERT_TRUE(res.policy != nullptr);

  const auto* zcode_route = res.policy->resolve_route_for_agent(AgentId::kZCode);
  ASSERT_TRUE(zcode_route != nullptr);
  EXPECT_EQ(zcode_route->override_model, "gemini-3.1-pro");
  EXPECT_EQ(zcode_route->reasoning_model_suffix, "@think=high");
  EXPECT_EQ(zcode_route->reasoning_effort_max, "high");

  // Unlisted agent falls back to default route binding
  const auto* codex_route = res.policy->resolve_route_for_agent(AgentId::kCodexCli);
  ASSERT_TRUE(codex_route != nullptr);
  EXPECT_EQ(codex_route->reasoning_override_model, "gemini-3.1-pro-thinking");
  EXPECT_EQ(codex_route->reasoning_effort_max, "high");

  // Invalid reasoning_effort_max fails with exact line diagnostic
  static constexpr std::string_view kBadEffortYaml = R"(
upstreams:
  - id: external_web2api
    host: 127.0.0.1
    port: 8888
    tls: false
routes:
  - agent: zcode
    default_upstream: external_web2api
    reasoning_effort_max: ultra_mega
)";
  const auto bad = parse_gateway_policy_yaml(kBadEffortYaml, 2);
  EXPECT_FALSE(bad.ok);
  EXPECT_TRUE(bad.error_line > 0u);
  EXPECT_TRUE(bad.error_message.find("reasoning_effort_max") != std::string::npos);
}

TEST(PolicyHotReload, ParsesFourTierTrustModelPoolFieldsAndEnforcesNoCrossTierFailover) {
  using namespace lexweir::policy;

  static constexpr std::string_view kFourTierYaml = R"(
no_cross_tier_failover: true
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: local_vllm
    host: 127.0.0.1
    port: 8000
    tls: false
    protocol: openai_chat
    trust_tier: local_private
    weight: 3
    cooldown_sec: 30

  - id: zdr_primary
    host: zdr-a.corp.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 4
    cooldown_sec: 60

  - id: zdr_backup_heavy
    host: zdr-b.corp.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 3
    cooldown_sec: 60

  - id: zdr_backup_light
    host: zdr-c.corp.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
    weight: 1
    cooldown_sec: 60

  - id: paid_openai
    host: api.openai.com
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: personal_paid
    weight: 2
    cooldown_sec: 45

  - id: web_sidecar
    host: 127.0.0.1
    port: 4982
    tls: false
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: passthrough
    weight: 1
    cooldown_sec: 90

routes:
  - agent: zcode
    default_upstream: zdr_primary
    allowed_tiers: [local_private, enterprise_zdr, personal_paid, web_session_sidecar]
    confidential_min_tier: enterprise_zdr
  - agent: claude
    default_upstream: local_vllm
    allowed_tiers:
      - local_private
      - enterprise_zdr
    confidential_min_tier: local_private
  - agent: codex
    default_upstream: paid_openai
    allowed_tiers: [local_private, enterprise_zdr, personal_paid]
    confidential_min_tier: enterprise_zdr
  - agent: gemini
    default_upstream: web_sidecar
    allowed_tiers: [local_private, enterprise_zdr, personal_paid, web_session_sidecar]
    confidential_min_tier: enterprise_zdr
)";

  const auto res = parse_gateway_policy_yaml(kFourTierYaml, 1);
  ASSERT_TRUE(res.ok) << res.error_message;
  ASSERT_TRUE(res.policy != nullptr);
  EXPECT_TRUE(res.policy->no_cross_tier_failover);

  // Verify 4-tier parsing, pooling fields, and Tier 3 forced auth_mode: replace
  const auto* local_u = res.policy->find_upstream_by_id("local_vllm");
  const auto* zdr_u = res.policy->find_upstream_by_id("zdr_primary");
  const auto* paid_u = res.policy->find_upstream_by_id("paid_openai");
  const auto* web_u = res.policy->find_upstream_by_id("web_sidecar");
  ASSERT_TRUE(local_u && zdr_u && paid_u && web_u);
  EXPECT_EQ(local_u->trust_tier, UpstreamTrustTier::kLocalPrivate);
  EXPECT_EQ(local_u->weight, 3u);
  EXPECT_EQ(local_u->cooldown_sec, 30u);
  EXPECT_EQ(zdr_u->trust_tier, UpstreamTrustTier::kEnterpriseZdr);
  EXPECT_EQ(zdr_u->weight, 4u);
  EXPECT_EQ(zdr_u->cooldown_sec, 60u);
  EXPECT_EQ(paid_u->trust_tier, UpstreamTrustTier::kPersonalPaid);
  EXPECT_EQ(web_u->trust_tier, UpstreamTrustTier::kWebSessionSidecar);
  EXPECT_EQ(web_u->auth_mode, UpstreamAuthMode::kReplace);

  // Verify inline & block allowed_tiers + confidential_min_tier
  const auto* zcode_route = res.policy->resolve_route_for_agent(AgentId::kZCode);
  const auto* claude_route = res.policy->resolve_route_for_agent(AgentId::kClaudeCode);
  ASSERT_TRUE(zcode_route && claude_route);
  EXPECT_EQ(zcode_route->confidential_min_tier, UpstreamTrustTier::kEnterpriseZdr);
  EXPECT_TRUE(trust_tier_in_mask(UpstreamTrustTier::kWebSessionSidecar,
                                 zcode_route->allowed_tiers_mask));
  EXPECT_EQ(claude_route->confidential_min_tier, UpstreamTrustTier::kLocalPrivate);
  EXPECT_TRUE(trust_tier_in_mask(UpstreamTrustTier::kLocalPrivate,
                                 claude_route->allowed_tiers_mask));
  EXPECT_TRUE(trust_tier_in_mask(UpstreamTrustTier::kEnterpriseZdr,
                                 claude_route->allowed_tiers_mask));
  EXPECT_FALSE(trust_tier_in_mask(UpstreamTrustTier::kPersonalPaid,
                                  claude_route->allowed_tiers_mask));

  // Same-tier 429 cooldown failover: when zdr_primary cools down, weighted selection
  // switches within Tier 1 (3:1 between zdr_backup_heavy and zdr_backup_light).
  const std::int64_t now_ms = 10000;
  const UpstreamCooldownView cd_primary[] = {
      {"zdr_primary", now_ms + 60000},
  };
  const auto fo0 = res.policy->select_upstream_with_failover(
      AgentId::kZCode, R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      cd_primary, now_ms, /*rr_hint=*/0);
  ASSERT_TRUE(fo0.selected != nullptr);
  EXPECT_TRUE(fo0.failed_over);
  EXPECT_EQ(fo0.selected->id, "zdr_backup_heavy");
  EXPECT_EQ(fo0.selected->trust_tier, UpstreamTrustTier::kEnterpriseZdr);

  const auto fo3 = res.policy->select_upstream_with_failover(
      AgentId::kZCode, R"({"messages":[{"role":"user","content":"normal"}]})",
      cd_primary, now_ms, /*rr_hint=*/3);
  ASSERT_TRUE(fo3.selected != nullptr);
  EXPECT_TRUE(fo3.failed_over);
  EXPECT_EQ(fo3.selected->id, "zdr_backup_light");

  // All Tier 1 upstreams cooling down: with no_cross_tier_failover=true, MUST NOT
  // downgrade to Tier 2 (paid_openai) or Tier 3 (web_sidecar), AND MUST NOT circuit-break
  // or emit a bogus 400 confidential_* error—falls back to primary (zdr_primary) so
  // upstream 429 passes through verbatim for client-side backoff!
  const UpstreamCooldownView cd_all_zdr[] = {
      {"zdr_primary", now_ms + 60000},
      {"zdr_backup_heavy", now_ms + 60000},
      {"zdr_backup_light", now_ms + 60000},
  };
  const auto exhausted_normal = res.policy->select_upstream_with_failover(
      AgentId::kZCode, R"({"messages":[{"role":"user","content":"normal"}]})",
      cd_all_zdr, now_ms, 0);
  ASSERT_TRUE(exhausted_normal.selected != nullptr);
  EXPECT_EQ(exhausted_normal.selected->id, "zdr_primary");
  EXPECT_FALSE(exhausted_normal.failed_over);
  EXPECT_TRUE(exhausted_normal.blocked_cross_tier);
  EXPECT_EQ(exhausted_normal.reject_http_status, 0);

  const auto exhausted_conf = res.policy->select_upstream_with_failover(
      AgentId::kZCode, R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      cd_all_zdr, now_ms, 0);
  ASSERT_TRUE(exhausted_conf.selected != nullptr);
  EXPECT_EQ(exhausted_conf.selected->id, "zdr_primary");
  EXPECT_FALSE(exhausted_conf.failed_over);
  EXPECT_TRUE(exhausted_conf.blocked_cross_tier);
  EXPECT_EQ(exhausted_conf.reject_http_status, 0);

  // Even when no_cross_tier_failover=false, @confidential MUST STILL NEVER downgrade
  // to Tier 2 (personal_paid) or Tier 3 (web_session_sidecar), and MUST NOT emit 400
  // because zdr_primary already satisfies confidential_min_tier!
  auto relaxed_pol = std::make_shared<RuntimeGatewayPolicy>(*res.policy);
  relaxed_pol->no_cross_tier_failover = false;
  const UpstreamCooldownView cd_tier0_and_1[] = {
      {"local_vllm", now_ms + 30000},
      {"zdr_primary", now_ms + 60000},
      {"zdr_backup_heavy", now_ms + 60000},
      {"zdr_backup_light", now_ms + 60000},
  };
  const auto relaxed_conf_fallback = relaxed_pol->select_upstream_with_failover(
      AgentId::kZCode,
      R"({"messages":[{"role":"user","content":"-----BEGIN PRIVATE KEY-----"}]})",
      cd_tier0_and_1, now_ms, 0);
  ASSERT_TRUE(relaxed_conf_fallback.selected != nullptr);
  EXPECT_EQ(relaxed_conf_fallback.selected->id, "zdr_primary");
  EXPECT_FALSE(relaxed_conf_fallback.failed_over);
  EXPECT_TRUE(relaxed_conf_fallback.blocked_cross_tier);
  EXPECT_EQ(relaxed_conf_fallback.reject_http_status, 0);

  // Non-confidential request with no_cross_tier_failover=false may fall back to Tier 2 (paid_openai)
  const auto relaxed_normal_ok = relaxed_pol->select_upstream_with_failover(
      AgentId::kZCode, R"({"messages":[{"role":"user","content":"public doc"}]})",
      cd_tier0_and_1, now_ms, 0);
  ASSERT_TRUE(relaxed_normal_ok.selected != nullptr);
  EXPECT_TRUE(relaxed_normal_ok.failed_over);
  EXPECT_EQ(relaxed_normal_ok.selected->id, "paid_openai");

  // Genuine Tier insufficiency (primary itself is Tier 2 or Tier 3 under default
  // confidential_min_tier: enterprise_zdr) MUST fail closed with HTTP 400 confidential_*!
  const auto tier2_conf_blocked = res.policy->select_upstream_with_failover(
      AgentId::kCodexCli,
      R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      {}, now_ms, 0);
  EXPECT_TRUE(tier2_conf_blocked.selected == nullptr);
  EXPECT_TRUE(tier2_conf_blocked.blocked_cross_tier);
  EXPECT_EQ(tier2_conf_blocked.reject_http_status, 400);
  EXPECT_EQ(tier2_conf_blocked.reject_code, "confidential_blocked_cross_tier");

  const auto tier3_conf_blocked = res.policy->select_upstream_with_failover(
      AgentId::kGeminiCli,
      R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      {}, now_ms, 0);
  EXPECT_TRUE(tier3_conf_blocked.selected == nullptr);
  EXPECT_TRUE(tier3_conf_blocked.blocked_cross_tier);
  EXPECT_EQ(tier3_conf_blocked.reject_http_status, 400);
  EXPECT_EQ(tier3_conf_blocked.reject_code, "confidential_blocked_on_web_sidecar");

  // Even with no_cross_tier_failover=false, when all Tier 0/1 peers are cooling down,
  // a Tier 2 primary still fails closed with 400 confidential_blocked_cross_tier (never leaks to Tier 2).
  const auto relaxed_tier2_conf_blocked = relaxed_pol->select_upstream_with_failover(
      AgentId::kCodexCli,
      R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      cd_tier0_and_1, now_ms, 0);
  EXPECT_TRUE(relaxed_tier2_conf_blocked.selected == nullptr);
  EXPECT_EQ(relaxed_tier2_conf_blocked.reject_http_status, 400);
  EXPECT_EQ(relaxed_tier2_conf_blocked.reject_code, "confidential_blocked_cross_tier");

  // Single-upstream pool: even if primary appears in cooldowns, select_upstream_with_failover
  // still routes to primary without 503 circuit-breaking or 400 confidential_*!
  static constexpr std::string_view kSoloYaml = R"(
no_cross_tier_failover: true
upstreams:
  - id: solo_zdr
    host: zdr.corp.internal
    port: 443
    tls: true
    protocol: openai_chat
    trust_tier: enterprise_zdr
routes:
  - agent: zcode
    default_upstream: solo_zdr
    confidential_min_tier: enterprise_zdr
)";
  const auto solo_res = parse_gateway_policy_yaml(kSoloYaml, 1);
  ASSERT_TRUE(solo_res.ok) << solo_res.error_message;
  const UpstreamCooldownView cd_solo[] = {{"solo_zdr", now_ms + 60000}};
  const auto solo_sel = solo_res.policy->select_upstream_with_failover(
      AgentId::kZCode,
      R"({"messages":[{"role":"user","content":"// @confidential\nsecret"}]})",
      cd_solo, now_ms, 0);
  ASSERT_TRUE(solo_sel.selected != nullptr);
  EXPECT_EQ(solo_sel.selected->id, "solo_zdr");
  EXPECT_FALSE(solo_sel.failed_over);
  EXPECT_EQ(solo_sel.reject_http_status, 0);
}

TEST(PolicyHotReload, RejectsInvalidTrustTierOutOfRangePortAndDanglingRefWithExactLineAndKeepsRev) {
  using namespace lexweir::policy;

  static constexpr std::string_view kGoodYaml = R"(
upstreams:
  - id: primary
    host: 127.0.0.1
    port: 8000
    tls: false
    trust_tier: local_private
routes:
  - agent: zcode
    default_upstream: primary
)";
  const auto init = parse_gateway_policy_yaml(kGoodYaml, 1);
  ASSERT_TRUE(init.ok);
  RcuGatewayPolicyManager mgr(init.policy);
  EXPECT_EQ(mgr.rev(), 1u);

  // 1. Invalid trust_tier on exact line 6
  static constexpr std::string_view kBadTier =
      "upstreams:\n"
      "  - id: primary\n"
      "    host: 127.0.0.1\n"
      "    port: 8000\n"
      "    tls: false\n"
      "    trust_tier: untrusted_bogus\n";
  const auto bad_tier = mgr.reload_from_yaml(kBadTier);
  EXPECT_FALSE(bad_tier.ok);
  EXPECT_EQ(bad_tier.error_line, 6u);
  EXPECT_EQ(mgr.rev(), 1u);
  EXPECT_EQ(mgr.active().get(), init.policy.get());

  // 2. Out-of-range port on exact line 4
  static constexpr std::string_view kBadPort =
      "upstreams:\n"
      "  - id: primary\n"
      "    host: 127.0.0.1\n"
      "    port: 70000\n";
  const auto bad_port = mgr.reload_from_yaml(kBadPort);
  EXPECT_FALSE(bad_port.ok);
  EXPECT_EQ(bad_port.error_line, 4u);
  EXPECT_EQ(mgr.rev(), 1u);

  // 3. Dangling default_upstream on exact line 7
  static constexpr std::string_view kDanglingRef =
      "upstreams:\n"
      "  - id: primary\n"
      "    host: 127.0.0.1\n"
      "    port: 8000\n"
      "routes:\n"
      "  - agent: zcode\n"
      "    default_upstream: does_not_exist\n";
  const auto bad_ref = mgr.reload_from_yaml(kDanglingRef);
  EXPECT_FALSE(bad_ref.ok);
  EXPECT_EQ(bad_ref.error_line, 7u);
  EXPECT_EQ(mgr.rev(), 1u);

  // 4. Subsequent valid reload monotonically advances rev() -> 2
  const auto good2 = mgr.reload_from_yaml(kGoodYaml);
  ASSERT_TRUE(good2.ok);
  EXPECT_EQ(mgr.rev(), 2u);
  EXPECT_EQ(mgr.active()->rev(), 2u);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
