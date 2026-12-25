#include "cli/wrap_command.hpp"
#include "guard_test_harness.hpp"
#include "policy/agent_router.hpp"

#include <array>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string find_env_val(const std::vector<lexweir::cli::EnvKeyValue>& kvs,
                         std::string_view key) {
  for (const auto& kv : kvs) {
    if (kv.key == key) {
      return kv.value;
    }
  }
  return {};
}

std::string strip_origin(std::string_view full_url) {
  const std::size_t sep = full_url.find("://");
  if (sep == std::string_view::npos) {
    return std::string(full_url);
  }
  const std::string_view rest = full_url.substr(sep + 3);
  const std::size_t slash = rest.find('/');
  return (slash == std::string_view::npos) ? std::string("/")
                                           : std::string(rest.substr(slash));
}

}  // namespace

TEST(WrapCommandTest, EnforcesExactV1TrailingRulesAndEndToEndRouteCompatibility) {
  using namespace lexweir::cli;
  using namespace lexweir::policy;

  EXPECT_EQ(detect_agent_from_command("/usr/local/bin/zcode"), AgentId::kZCode);
  EXPECT_EQ(detect_agent_from_command("claude"), AgentId::kClaudeCode);
  EXPECT_EQ(detect_agent_from_command("/opt/homebrew/bin/codex"), AgentId::kCodexCli);
  EXPECT_EQ(detect_agent_from_command("gemini"), AgentId::kGeminiCli);

  UpstreamEndpointPolicy upstream;
  upstream.id = "glm_official";
  upstream.host = "open.bigmodel.cn";
  upstream.port = 443;
  upstream.protocol = WireProto::kOpenAiChat;

  const std::array<IncomingHeaderView, 1> local_hdrs = {
      IncomingHeaderView{"Host", "127.0.0.1:51234"},
  };

  // 1. Claude Code: appends "/v1/messages" to ANTHROPIC_BASE_URL!
  // If ANTHROPIC_BASE_URL mistakenly ended with "/v1", evaluate_agent_route would
  // reject "/agent/claude/v1/v1/messages" with 400 duplicate_v1_prefix!
  const auto claude_env =
      build_agent_wrap_env_overrides(AgentId::kClaudeCode, "127.0.0.1", 51234);
  const std::string claude_base_path =
      strip_origin(find_env_val(claude_env, "ANTHROPIC_BASE_URL"));
  EXPECT_EQ(claude_base_path, "/agent/claude");

  const std::string claude_actual_request = claude_base_path + "/v1/messages";
  const auto claude_route = evaluate_agent_route(
      "127.0.0.1", claude_actual_request, local_hdrs, "{}", upstream);
  ASSERT_TRUE(claude_route.allowed) << "Claude Code base URL caused route rejection: "
                                    << claude_route.reject_code;
  EXPECT_EQ(claude_route.forwarded_target, "/v1/messages");

  // 2. Codex CLI: appends "/responses" to OPENAI_BASE_URL -> MUST have trailing "/v1"
  const auto codex_env =
      build_agent_wrap_env_overrides(AgentId::kCodexCli, "127.0.0.1", 51234);
  const std::string codex_base_path =
      strip_origin(find_env_val(codex_env, "OPENAI_BASE_URL"));
  EXPECT_EQ(codex_base_path, "/agent/codex/v1");

  const auto codex_route = evaluate_agent_route(
      "127.0.0.1", codex_base_path + "/responses", local_hdrs, "{}", upstream);
  ASSERT_TRUE(codex_route.allowed);
  EXPECT_EQ(codex_route.forwarded_target, "/v1/responses");

  // 3. ZCode CLI: injects both OPENAI_BASE_URL (.../v1) and ANTHROPIC_BASE_URL (no /v1)
  const auto zcode_env =
      build_agent_wrap_env_overrides(AgentId::kZCode, "127.0.0.1", 51234);
  EXPECT_EQ(strip_origin(find_env_val(zcode_env, "OPENAI_BASE_URL")), "/agent/zcode/v1");
  EXPECT_EQ(strip_origin(find_env_val(zcode_env, "ANTHROPIC_BASE_URL")), "/agent/zcode");
}

TEST(WrapCommandTest, SpawnsRealSubprocessWithInMemoryEnvOverridesAndZeroParentMutation) {
  using namespace lexweir::cli;
  using namespace lexweir::policy;

  const auto overrides =
      build_agent_wrap_env_overrides(AgentId::kZCode, "127.0.0.1", 43210);

  // Parent process environment MUST remain untouched
  EXPECT_TRUE(std::getenv("LEXWEIR_WRAPPED_AGENT") == nullptr);

  // Child /bin/sh verifies injected OPENAI_BASE_URL & LEXWEIR_WRAPPED_AGENT and exits 42
  const std::vector<std::string> child_cmd = {
      "/bin/sh",
      "-c",
      "test \"$LEXWEIR_WRAPPED_AGENT\" = \"zcode\" && "
      "case \"$OPENAI_BASE_URL\" in */agent/zcode/v1) exit 42 ;; *) exit 9 ;; esac",
  };
  const int rc = spawn_wrapped_agent_process(child_cmd, overrides);
  EXPECT_EQ(rc, 42);
  EXPECT_TRUE(std::getenv("LEXWEIR_WRAPPED_AGENT") == nullptr);

  WrapSessionSummary sum{};
  sum.total_requests = 2;
  sum.protocol_bridged_requests = 2;
  sum.xml_shimmed_tool_calls = 1;
  sum.total_ttft_us = 250000;
  sum.total_bytes_streamed = 16384;
  sum.child_exit_code = 0;
  const std::string line = format_wrap_exit_billing_line(AgentId::kZCode, sum);
  EXPECT_TRUE(line.find("agent=zcode") != std::string::npos);
  EXPECT_TRUE(line.find("avg_ttft_ms=125.00") != std::string::npos);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
