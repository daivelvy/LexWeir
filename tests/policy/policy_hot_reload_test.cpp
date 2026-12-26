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
    trust_tier: public_cloud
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
    trust_tier: internal_trusted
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

int main() {
  return lexweir::guards::harness::run_all_tests();
}
