#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "pipeline/context_slimming.hpp"
#include "pipeline/json_inspector.hpp"
#include "pipeline/secret_vault.hpp"
#include "pipeline/sse_restorer.hpp"

#include <simdjson.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace {

std::span<const std::byte> as_bytes(std::string_view sv) noexcept {
  return std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(sv.data()), sv.size());
}

std::string as_string(std::span<const std::byte> sp) {
  return std::string(reinterpret_cast<const char*>(sp.data()), sp.size());
}

class SpyAstHook final : public lexweir::pipeline::AstFoldingHook {
 public:
  explicit SpyAstHook(lexweir::pipeline::AstFoldStatus forced_status) noexcept
      : forced_status_(forced_status) {}

  [[nodiscard]] lexweir::pipeline::AstFoldOutcome fold_code(
      std::string_view /*source*/,
      std::string_view /*focus_symbol*/,
      std::uint32_t /*max_steps*/,
      lexweir::core::ChunkArena& /*chunk_arena*/) const noexcept override {
    ++call_count;
    lexweir::pipeline::AstFoldOutcome out;
    out.status = forced_status_;
    return out;
  }

  mutable std::uint32_t call_count{0};

 private:
  lexweir::pipeline::AstFoldStatus forced_status_;
};

std::string build_large_build_log(std::string_view extra_error_line = {}) {
  std::string log;
  log.reserve(12 * 1024);
  log.append("2026-12-31T10:00:00Z [INFO] Starting CMake ninja build target lexweir_all\n");
  log.append("2026-12-31T10:00:01Z [INFO] Configured C++20 compiler flags\n");
  for (int i = 0; i < 120; ++i) {
    log.append("[ ");
    log.append(std::to_string((i * 100) / 120));
    log.append("%] Building CXX object src/module_");
    log.append(std::to_string(i));
    log.append(".cpp.o [DEBUG] checking dependencies\n");
    if (i == 60 && !extra_error_line.empty()) {
      log.append(extra_error_line);
      log.push_back('\n');
    }
  }
  log.append("src/net/gateway.cpp:412:18: error: undefined reference to `lexweir::net::bind_loopback'\n");
  log.append("ninja: build stopped: subcommand failed.\n");
  log.append("2026-12-31T10:00:45Z [ERROR] Build FAILED with exit code 1\n");
  return log;
}

std::string build_multi_function_cpp_file() {
  return R"cpp(#include <cstdint>
#include <string_view>

int helper_alpha(int x) {
  int acc = x;
  acc += 1;
  acc *= 2;
  acc -= 3;
  acc ^= 7;
  acc += 11;
  acc *= 5;
  return acc;
}

int target_focus_func(int y) {
  int keep = y;
  keep += 10;
  keep *= 3;
  keep -= 4;
  keep += 9;
  keep *= 2;
  keep += 42;
  return keep;
}

int helper_beta(int z) {
  int val = z;
  val += 5;
  val *= 4;
  val -= 2;
  val ^= 13;
  val += 17;
  val *= 3;
  return val;
}
)cpp";
}

}  // namespace

TEST(JsonInspectorTest, CopyOnWriteFastPathZeroCopyWhenNoRewriteTriggered) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kCleanOpenAiReq = R"({
    "model": "gpt-4o",
    "stream": true,
    "messages": [
      {"role": "system", "content": "You are a helpful C++20 coding assistant."},
      {"content": "Explain std::pmr::monotonic_buffer_resource.", "role": "user"},
      {"role": "assistant", "content": "It allocates sequentially from an inline buffer."}
    ]
  })";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  ContextSlimmer slimmer;
  PipelineMetrics metrics;
  ContextSlimmingReport slim_report;

  const auto input = as_bytes(kCleanOpenAiReq);
  const JsonInspectionResult res = JsonInspector::inspect_and_transform(
      input, ca, &vault, &slimmer, {}, &metrics, &slim_report);

  ASSERT_TRUE(res.ok);
  EXPECT_TRUE(res.cow_fast_path);
  EXPECT_FALSE(res.modified);
  EXPECT_EQ(res.spans_scanned, 3u);
  EXPECT_EQ(res.spans_modified, 0u);
  EXPECT_EQ(res.output_bytes.data(), input.data())
      << "CoW fast path MUST return zero-copy pointer into original request buffer!";
  EXPECT_EQ(res.output_bytes.size(), input.size());
  EXPECT_FALSE(metrics.copy_on_write_triggered);
  EXPECT_EQ(metrics.secrets_vaulted_count, 0u);
  EXPECT_EQ(slim_report.tokens_after_estimate, slim_report.tokens_before_estimate);
  EXPECT_EQ(slim_report.tokens_saved_log_compactor, 0u);
  EXPECT_EQ(slim_report.tokens_saved_ast_folding, 0u);
  EXPECT_FALSE(slim_report.failed_open);
}

TEST(JsonInspectorTest, CopyOnWriteVaultsSecretsAcrossEscapesAndToolInputs) {
  using namespace lexweir::pipeline;

  // Contains a Unicode-escaped '-' (\u002d) inside sk-proj-... and tool_use.input!
  const std::string gh_fixture =
      std::string("ghp_") + "9xK2mN5pQ8rS1tU4vW7xY0zA3cF6hL9nR2vB";
  const std::string anthropic_req =
      std::string(R"({
    "model": "claude-sonnet-4-5",
    "system": [{"type": "text", "text": "Follow AGENTS.md."}],
    "messages": [
      {
        "role": "user",
        "content": [
          {"type": "text", "text": "Key is sk\u002dproj-aB3dE6gH9jK2mN5pQ8rS1tU4vW7xY0zA"},
          {"type": "tool_result", "tool_use_id": "t1", "content": [{"type": "text", "text": "dsn=postgres://app:M9x#Qw2!Lp7kZ4vR@db.local:5432/prod"}]}
        ]
      },
      {
        "role": "assistant",
        "content": [
          {"type": "tool_use", "id": "t2", "name": "write_file", "input": {"body": "GH_TOKEN=)") +
      gh_fixture + R"("}}
        ]
      }
    ]
  })";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  PipelineMetrics metrics;

  const JsonInspectionResult res = JsonInspector::inspect_and_transform(
      as_bytes(anthropic_req), ca, &vault, nullptr, {}, &metrics, nullptr);

  ASSERT_TRUE(res.ok);
  EXPECT_FALSE(res.cow_fast_path);
  EXPECT_TRUE(res.modified);
  EXPECT_TRUE(metrics.copy_on_write_triggered);
  EXPECT_EQ(metrics.secrets_vaulted_count, 3u);
  EXPECT_EQ(vault.slot_count(), 3u);

  const std::string out_json = as_string(res.output_bytes);
  // Output MUST remain valid JSON and contain zero plaintext secrets
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  ASSERT_EQ(parser.parse(out_json).get(doc), simdjson::SUCCESS);
  EXPECT_TRUE(out_json.find("aB3dE6gH9jK2mN5pQ8rS1tU4vW7xY0zA") == std::string::npos);
  EXPECT_TRUE(out_json.find("M9x#Qw2!Lp7kZ4vR") == std::string::npos);
  EXPECT_TRUE(out_json.find(gh_fixture) == std::string::npos);
  EXPECT_TRUE(out_json.find("__LEXW_SEC_0001_") != std::string::npos);
  EXPECT_TRUE(out_json.find("__LEXW_SEC_0002_") != std::string::npos);
  EXPECT_TRUE(out_json.find("__LEXW_SEC_0003_") != std::string::npos);
}

TEST(JsonInspectorTest, RejectsMalformedAndHostileDeeplyNestedJsonGracefully) {
  using namespace lexweir::pipeline;

  lexweir::core::ChunkArena ca;

  static constexpr std::string_view kMalformed = "{\"messages\": [{\"role\": \"user\", \"content\": \"unterminated";
  const auto r1 = JsonInspector::inspect_and_transform(as_bytes(kMalformed), ca);
  EXPECT_FALSE(r1.ok);
  EXPECT_TRUE(r1.cow_fast_path);
  EXPECT_EQ(r1.output_bytes.data(), reinterpret_cast<const std::byte*>(kMalformed.data()));

  // Deep nesting > kMaxNestingDepth (64)
  std::string deep(128, '[');
  deep.append(128, ']');
  const auto r2 = JsonInspector::inspect_and_transform(as_bytes(deep), ca);
  EXPECT_FALSE(r2.ok);
  EXPECT_EQ(r2.error_reason, "json_max_nesting_depth_exceeded");
}

TEST(ContextSlimmingTest, LogCompactorCompactsOver4KbLogsAndPreservesDiagnostics) {
  using namespace lexweir::pipeline;

  lexweir::core::ChunkArena ca;
  ContextSlimmer slimmer;

  // Under 4KB log must stay untouched
  const std::string short_log = "[INFO] line 1\n[ERROR] line 2\n";
  const ContextSlimResult short_res =
      slimmer.slim_text(short_log, SpanRole::kToolResultOutput, ca);
  EXPECT_FALSE(short_res.modified);
  EXPECT_EQ(short_res.output.data(), short_log.data());
  EXPECT_EQ(short_res.report.tokens_saved_log_compactor, 0u);
  EXPECT_EQ(short_res.report.tokens_after_estimate, short_res.report.tokens_before_estimate);

  // Over 4KB build log must compact noisy middle while keeping error diagnostics & tail
  const std::string big_log = build_large_build_log();
  ASSERT_TRUE(big_log.size() > 4096u);

  const ContextSlimResult big_res =
      slimmer.slim_text(big_log, SpanRole::kToolResultOutput, ca);
  ASSERT_TRUE(big_res.modified);
  EXPECT_TRUE(big_res.report.log_compactor_applied);
  EXPECT_FALSE(big_res.report.ast_folding_applied);
  EXPECT_FALSE(big_res.report.failed_open);
  EXPECT_EQ(big_res.report.fallback_reason, SlimmingFallbackReason::kNone);
  EXPECT_TRUE(big_res.report.log_lines_compacted > 50u);
  EXPECT_TRUE(big_res.report.tokens_saved_log_compactor > 0u);
  EXPECT_EQ(big_res.report.tokens_saved_ast_folding, 0u);
  EXPECT_EQ(big_res.report.tokens_after_estimate,
            big_res.report.tokens_before_estimate - big_res.report.tokens_saved_log_compactor);
  EXPECT_TRUE(big_res.output.size() < big_log.size());
  EXPECT_TRUE(big_res.output.find("undefined reference to `lexweir::net::bind_loopback'") !=
              std::string_view::npos);
  EXPECT_TRUE(big_res.output.find("Build FAILED with exit code 1") != std::string_view::npos);

  // Over 4KB ordinary non-log prose must remain untouched
  std::string prose;
  for (int i = 0; i < 120; ++i) {
    prose.append("Paragraph ");
    prose.append(std::to_string(i));
    prose.append(" describes architectural principles of clean memory layouts.\n");
  }
  ASSERT_TRUE(prose.size() > 4096u);
  const ContextSlimResult prose_res = slimmer.slim_text(prose, SpanRole::kUserText, ca);
  EXPECT_FALSE(prose_res.modified);
  EXPECT_EQ(prose_res.report.tokens_saved_log_compactor, 0u);
}

TEST(ContextSlimmingTest, AstFoldingIsStrictlyOptInAndFoldsNonFocalBodiesWhenEnabled) {
  using namespace lexweir::pipeline;

  // Hard invariant: default config MUST keep AST folding disabled
  ContextSlimmingConfig default_cfg;
  EXPECT_FALSE(default_cfg.enable_ast_folding);

  const std::string code = build_multi_function_cpp_file();
  lexweir::core::ChunkArena ca;

  // Default slimmer must NEVER invoke even an explicitly attached AST hook
  SpyAstHook spy(AstFoldStatus::kTimeout);
  ContextSlimmer default_slimmer(default_cfg, &spy);
  const ContextSlimResult off_res =
      default_slimmer.slim_text(code, SpanRole::kUserText, ca, "target_focus_func");
  EXPECT_EQ(spy.call_count, 0u);
  EXPECT_FALSE(off_res.modified);
  EXPECT_FALSE(off_res.report.ast_folding_applied);
  EXPECT_EQ(off_res.report.tokens_saved_ast_folding, 0u);

  // Opt-In enabled: fold non-focal helper_alpha & helper_beta, keep target_focus_func intact
  ContextSlimmingConfig opt_in_cfg;
  opt_in_cfg.enable_ast_folding = true;
  opt_in_cfg.ast_fold_min_bytes = 64;

  ContextSlimmer opt_in_slimmer(opt_in_cfg);
  const ContextSlimResult on_res =
      opt_in_slimmer.slim_text(code, SpanRole::kUserText, ca, "target_focus_func");
  ASSERT_TRUE(on_res.modified);
  EXPECT_TRUE(on_res.report.ast_folding_applied);
  EXPECT_FALSE(on_res.report.failed_open);
  EXPECT_EQ(on_res.report.ast_functions_folded, 2u);
  EXPECT_TRUE(on_res.report.tokens_saved_ast_folding > 0u);
  EXPECT_EQ(on_res.report.tokens_after_estimate,
            on_res.report.tokens_before_estimate - on_res.report.tokens_saved_ast_folding);
  EXPECT_TRUE(on_res.output.find("target_focus_func") != std::string_view::npos);
  EXPECT_TRUE(on_res.output.find("keep += 42;") != std::string_view::npos)
      << "1-hop focus symbol body MUST stay unfolded!";
  EXPECT_TRUE(on_res.output.find("folded") != std::string_view::npos);
  EXPECT_TRUE(on_res.output.find("acc ^= 7;") == std::string_view::npos);
}

TEST(ContextSlimmingTest, FailOpenLosslessFallbackOnParseErrorTimeoutAndBudgetExceeded) {
  using namespace lexweir::pipeline;

  lexweir::core::ChunkArena ca;

  // 1. Parse error (unbalanced brace) -> Fail-Open with exact original output
  ContextSlimmingConfig parse_cfg;
  parse_cfg.enable_ast_folding = true;
  parse_cfg.ast_fold_min_bytes = 16;
  ContextSlimmer parse_slimmer(parse_cfg);

  const std::string broken_cpp =
      "int broken_fn(int a) {\n  int x = a + 1;\n  x += 2;\n  x += 3;\n  x += 4;\n  x += 5;\n  return x;\n";
  const ContextSlimResult parse_res =
      parse_slimmer.slim_text(broken_cpp, SpanRole::kUserText, ca);
  EXPECT_FALSE(parse_res.modified);
  EXPECT_TRUE(parse_res.report.failed_open);
  EXPECT_EQ(parse_res.report.fallback_reason, SlimmingFallbackReason::kParseError);
  EXPECT_EQ(parse_res.output, broken_cpp);
  EXPECT_EQ(parse_res.report.tokens_after_estimate, parse_res.report.tokens_before_estimate);

  // 2. Timeout from AST folding hook -> Fail-Open with exact original output
  SpyAstHook timeout_hook(AstFoldStatus::kTimeout);
  ContextSlimmer timeout_slimmer(parse_cfg, &timeout_hook);
  const std::string valid_cpp = build_multi_function_cpp_file();
  const ContextSlimResult timeout_res =
      timeout_slimmer.slim_text(valid_cpp, SpanRole::kUserText, ca);
  EXPECT_EQ(timeout_hook.call_count, 1u);
  EXPECT_FALSE(timeout_res.modified);
  EXPECT_TRUE(timeout_res.report.failed_open);
  EXPECT_EQ(timeout_res.report.fallback_reason, SlimmingFallbackReason::kTimeout);
  EXPECT_EQ(timeout_res.output, valid_cpp);

  // 3. Budget exceeded on step cap -> Fail-Open lossless fallback
  ContextSlimmingConfig tight_cfg;
  tight_cfg.enable_ast_folding = true;
  tight_cfg.ast_fold_min_bytes = 16;
  tight_cfg.max_processing_steps = 10;
  ContextSlimmer budget_slimmer(tight_cfg);
  const ContextSlimResult budget_res =
      budget_slimmer.slim_text(valid_cpp, SpanRole::kUserText, ca);
  EXPECT_FALSE(budget_res.modified);
  EXPECT_TRUE(budget_res.report.failed_open);
  EXPECT_EQ(budget_res.report.fallback_reason, SlimmingFallbackReason::kBudgetExceeded);
  EXPECT_EQ(budget_res.output, valid_cpp);

  // 4. Budget exceeded on LogCompactor byte cap -> Fail-Open lossless fallback
  ContextSlimmingConfig log_budget_cfg;
  log_budget_cfg.log_budget_max_bytes = 5000;
  ContextSlimmer log_budget_slimmer(log_budget_cfg);
  const std::string big_log = build_large_build_log();
  ASSERT_TRUE(big_log.size() > 5000u);
  const ContextSlimResult log_budget_res =
      log_budget_slimmer.slim_text(big_log, SpanRole::kToolResultOutput, ca);
  EXPECT_FALSE(log_budget_res.modified);
  EXPECT_TRUE(log_budget_res.report.failed_open);
  EXPECT_EQ(log_budget_res.report.fallback_reason, SlimmingFallbackReason::kBudgetExceeded);
  EXPECT_EQ(log_budget_res.output, big_log);
}

TEST(ContextSlimmingTest, EndToEndJsonInspectorCompactsLogAndVaultsSurvivingSecret) {
  using namespace lexweir::pipeline;

  const std::string secret =
      std::string("sk-") + "live-LOGSLIM-99887766554433221100-END";
  const std::string big_log = build_large_build_log(
      "2026-12-31T10:00:22Z [ERROR] auth probe failed with key=" + secret);

  // Build valid OpenAI request JSON containing the >4KB build log in role: tool
  lexweir::core::ChunkArena build_arena;
  ArenaJsonWriter req_writer(build_arena, big_log.size() + 512);
  req_writer.append_raw(
      "{\"model\":\"gpt-4o\",\"messages\":[{\"role\":\"user\",\"content\":\"Fix this build error\"},"
      "{\"role\":\"tool\",\"content\":");
  req_writer.append_escaped_string(big_log);
  req_writer.append_raw("}]}");
  const std::string req_json(req_writer.as_string_view());

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  ContextSlimmer slimmer;
  PipelineMetrics metrics;
  ContextSlimmingReport report;

  const JsonInspectionResult res = JsonInspector::inspect_and_transform(
      as_bytes(req_json), ca, &vault, &slimmer, {}, &metrics, &report);

  ASSERT_TRUE(res.ok);
  EXPECT_FALSE(res.cow_fast_path);
  EXPECT_TRUE(res.modified);
  EXPECT_TRUE(report.log_compactor_applied);
  EXPECT_TRUE(report.tokens_saved_log_compactor > 0u);
  EXPECT_EQ(metrics.secrets_vaulted_count, 1u);
  EXPECT_EQ(vault.slot_count(), 1u);

  const std::string transformed = as_string(res.output_bytes);
  EXPECT_TRUE(transformed.size() < req_json.size());
  EXPECT_TRUE(transformed.find(secret) == std::string::npos);
  EXPECT_TRUE(transformed.find("__LEXW_SEC_0001_") != std::string::npos);

  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  ASSERT_EQ(parser.parse(transformed).get(doc), simdjson::SUCCESS);
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  return lexweir::guards::harness::run_all_tests();
}
