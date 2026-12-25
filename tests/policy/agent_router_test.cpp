#include "guard_test_harness.hpp"
#include "policy/agent_router.hpp"

#include <array>
#include <string_view>

namespace {

using namespace lexweir::policy;

UpstreamEndpointPolicy make_gemini_web_sidecar() {
  UpstreamEndpointPolicy u;
  u.id = "local_gemini_web";
  u.host = "127.0.0.1";
  u.port = 4982;
  u.tls = false;
  u.base_path_prefix = "/v1";
  u.protocol = WireProto::kOpenAiChat;
  u.tool_mode = UpstreamToolMode::kXmlShim;
  u.trust_tier = UpstreamTrustTier::kWebSessionSidecar;
  u.auth_mode = UpstreamAuthMode::kNone;
  return u;
}

UpstreamEndpointPolicy make_anthropic_official() {
  UpstreamEndpointPolicy u;
  u.id = "anthropic_official";
  u.host = "api.anthropic.com";
  u.port = 443;
  u.tls = true;
  u.base_path_prefix = "";
  u.protocol = WireProto::kAnthropicMessages;
  u.tool_mode = UpstreamToolMode::kNative;
  u.trust_tier = UpstreamTrustTier::kPublicCloud;
  u.auth_mode = UpstreamAuthMode::kPassthrough;
  return u;
}

}  // namespace

TEST(AgentRouterTest, RoutesZCodeClaudeCodexAndPreservesGeminiSseQueryVerbatim) {
  const std::array<IncomingHeaderView, 1> local_hdrs = {
      IncomingHeaderView{"Host", "127.0.0.1:3425"},
  };
  const auto sidecar = make_gemini_web_sidecar();

  // 1. ZCode CLI / Desktop ADE -> local_gemini_web (deduplicates /v1 prefix cleanly)
  const auto zcode_dec = evaluate_agent_route(
      "127.0.0.1",
      "/agent/zcode/v1/chat/completions",
      local_hdrs,
      R"({"model":"gemini-2.5-pro","stream":true})",
      sidecar);
  ASSERT_TRUE(zcode_dec.allowed);
  EXPECT_EQ(zcode_dec.agent, AgentId::kZCode);
  EXPECT_EQ(zcode_dec.ingress_proto, WireProto::kOpenAiChat);
  EXPECT_EQ(zcode_dec.forwarded_target, "/v1/chat/completions");
  EXPECT_TRUE(zcode_dec.strip_client_credentials);

  // 2. Claude Code -> Anthropic Official (same-protocol passthrough preserves auth)
  const auto claude_dec = evaluate_agent_route(
      "127.0.0.1",
      "/agent/claude/v1/messages?beta=true",
      local_hdrs,
      R"({"model":"claude-sonnet-4-5","stream":true})",
      make_anthropic_official());
  ASSERT_TRUE(claude_dec.allowed);
  EXPECT_EQ(claude_dec.agent, AgentId::kClaudeCode);
  EXPECT_EQ(claude_dec.ingress_proto, WireProto::kAnthropicMessages);
  EXPECT_EQ(claude_dec.forwarded_target, "/v1/messages?beta=true");
  EXPECT_FALSE(claude_dec.strip_client_credentials);
  EXPECT_FALSE(should_strip_downstream_auth_header("x-api-key", claude_dec));

  // 3. Gemini CLI -> preserves ?alt=sse query string verbatim!
  UpstreamEndpointPolicy gemini_up;
  gemini_up.id = "gemini_cloud";
  gemini_up.host = "generativelanguage.googleapis.com";
  gemini_up.protocol = WireProto::kGeminiGenerate;
  gemini_up.auth_mode = UpstreamAuthMode::kPassthrough;

  const auto gemini_dec = evaluate_agent_route(
      "127.0.0.1",
      "/agent/gemini/v1beta/models/gemini-2.5-pro:streamGenerateContent?alt=sse",
      local_hdrs,
      R"({"contents":[]})",
      gemini_up);
  ASSERT_TRUE(gemini_dec.allowed);
  EXPECT_EQ(gemini_dec.agent, AgentId::kGeminiCli);
  EXPECT_EQ(gemini_dec.ingress_proto, WireProto::kGeminiGenerate);
  EXPECT_EQ(
      gemini_dec.forwarded_target,
      "/v1beta/models/gemini-2.5-pro:streamGenerateContent?alt=sse");

  // 4. Rejects accidental /v1/v1/messages when ANTHROPIC_BASE_URL erroneously ends with /v1
  const auto dup_v1 = evaluate_agent_route(
      "127.0.0.1",
      "/agent/claude/v1/v1/messages",
      local_hdrs,
      "{}",
      make_anthropic_official());
  EXPECT_FALSE(dup_v1.allowed);
  EXPECT_EQ(dup_v1.reject_http_status, 400);
  EXPECT_EQ(dup_v1.reject_code, "duplicate_v1_prefix");
}

TEST(AgentRouterTest, StripsSubscriptionCredentialsOnCrossChannelAndWebSidecarRoutes) {
  const std::array<IncomingHeaderView, 2> hdrs = {
      IncomingHeaderView{"Host", "127.0.0.1:3425"},
      IncomingHeaderView{"Authorization", "Bearer sk-ant-oat01-live-subscription"},
  };

  // Claude Code bridged to local_gemini_web MUST strip Authorization, x-api-key, anthropic-beta
  const auto dec = evaluate_agent_route(
      "127.0.0.1",
      "/agent/claude/v1/messages",
      hdrs,
      R"({"model":"claude-sonnet-4-5","messages":[]})",
      make_gemini_web_sidecar());
  ASSERT_TRUE(dec.allowed);
  EXPECT_TRUE(dec.strip_client_credentials);
  EXPECT_TRUE(should_strip_downstream_auth_header("Authorization", dec));
  EXPECT_TRUE(should_strip_downstream_auth_header("x-api-key", dec));
  EXPECT_TRUE(should_strip_downstream_auth_header("x-goog-api-key", dec));
  EXPECT_TRUE(should_strip_downstream_auth_header("anthropic-beta", dec));
  EXPECT_FALSE(should_strip_downstream_auth_header("content-type", dec));
}

TEST(AgentRouterTest, BlocksConfidentialCodeAndPrivateKeysFromWebSessionSidecar) {
  const std::array<IncomingHeaderView, 1> hdrs = {
      IncomingHeaderView{"Host", "127.0.0.1:3425"},
  };

  const auto blocked_conf = evaluate_agent_route(
      "127.0.0.1",
      "/agent/zcode/v1/chat/completions",
      hdrs,
      R"({"messages":[{"role":"user","content":"// @confidential\nfloat CalcCritDamage();"}]})",
      make_gemini_web_sidecar());
  EXPECT_FALSE(blocked_conf.allowed);
  EXPECT_EQ(blocked_conf.reject_http_status, 403);
  EXPECT_EQ(blocked_conf.reject_code, "confidential_blocked_on_web_sidecar");

  const auto blocked_pem = evaluate_agent_route(
      "127.0.0.1",
      "/agent/zcode/v1/chat/completions",
      hdrs,
      R"({"messages":[{"role":"user","content":"-----BEGIN OPENSSH PRIVATE KEY-----"}]})",
      make_gemini_web_sidecar());
  EXPECT_FALSE(blocked_pem.allowed);
  EXPECT_EQ(blocked_pem.reject_http_status, 403);
}

TEST(AgentRouterTest, BlocksLoopbackDnsRebindingAndCrossOriginBrowserRequests) {
  const auto sidecar = make_gemini_web_sidecar();

  // Host header rebind attempt
  const std::array<IncomingHeaderView, 1> evil_host = {
      IncomingHeaderView{"Host", "attacker-rebind.example:3425"},
  };
  const auto host_blocked = evaluate_agent_route(
      "127.0.0.1", "/v1/chat/completions", evil_host, "{}", sidecar);
  EXPECT_FALSE(host_blocked.allowed);
  EXPECT_EQ(host_blocked.reject_http_status, 403);
  EXPECT_EQ(host_blocked.reject_code, "dns_rebinding_blocked");

  // Cross-site browser Origin header attempt against localhost listener
  const std::array<IncomingHeaderView, 2> evil_origin = {
      IncomingHeaderView{"Host", "127.0.0.1:3425"},
      IncomingHeaderView{"Origin", "https" "://malicious-page.example"},
  };
  const auto origin_blocked = evaluate_agent_route(
      "127.0.0.1", "/v1/chat/completions", evil_origin, "{}", sidecar);
  EXPECT_FALSE(origin_blocked.allowed);
  EXPECT_EQ(origin_blocked.reject_http_status, 403);
  EXPECT_EQ(origin_blocked.reject_code, "dns_rebinding_blocked");
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
