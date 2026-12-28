#include "cpp_source_scanner.hpp"
#include "guard_test_harness.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace lexweir::guards {
namespace {

// Physical Architecture Layers (John Lakos Acyclic Physical Hierarchy + RFC §6.1)
enum class ModuleLayer : int {
  kCore = 0,      // src/core: std::pmr arenas, secure_zero, lock-free primitives
  kPipeline = 1,  // src/pipeline: PURE I/O-free algorithms (isolated from policy)
  kPolicy = 1,    // src/policy: RCU policy snapshot & YAML loader (isolated from pipeline)
  kAudit = 2,     // src/audit: HMAC hash-chained JSONL writer & metrics
  kNet = 3,       // src/net: Asio coroutines, llhttp, nghttp2 3-tier pools
  kCli = 4,       // src/cli: wrap / serve entrypoints
};

struct ModuleInfo {
  std::string name;
  ModuleLayer layer;
  bool is_hot_path;
};

std::optional<ModuleInfo> classify_src_module(std::string_view rel_from_src) {
  const std::size_t slash = rel_from_src.find('/');
  const std::string_view top =
      (slash == std::string_view::npos) ? rel_from_src : rel_from_src.substr(0, slash);

  if (top == "core") {
    return ModuleInfo{"core", ModuleLayer::kCore, true};
  }
  if (top == "pipeline") {
    return ModuleInfo{"pipeline", ModuleLayer::kPipeline, true};
  }
  if (top == "policy") {
    return ModuleInfo{"policy", ModuleLayer::kPolicy, false};
  }
  if (top == "audit") {
    return ModuleInfo{"audit", ModuleLayer::kAudit, false};
  }
  if (top == "net") {
    return ModuleInfo{"net", ModuleLayer::kNet, true};
  }
  if (top == "cli") {
    return ModuleInfo{"cli", ModuleLayer::kCli, false};
  }
  return std::nullopt;
}

bool is_allowed_module_dependency(const ModuleInfo& from, const ModuleInfo& to) noexcept {
  if (from.name == to.name) {
    return true;
  }
  // Level 1 peer isolation: pipeline and policy must NEVER depend on each other.
  if ((from.name == "pipeline" && to.name == "policy") ||
      (from.name == "policy" && to.name == "pipeline")) {
    return false;
  }
  // Audit (L2) depends only on Core (L0), never on Pipeline/Policy internals.
  if (from.name == "audit" && to.name != "core") {
    return false;
  }
  return static_cast<int>(to.layer) < static_cast<int>(from.layer);
}

struct GuardViolation {
  std::string rule_id;
  std::string rel_path;
  std::size_t line{1};
  std::string message;

  [[nodiscard]] std::string format() const {
    std::ostringstream oss;
    oss << "[" << rule_id << "] " << rel_path << ":" << line << ": " << message;
    return oss.str();
  }
};

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
  return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool matches_boost_component(std::string_view header,
                             std::string_view component_prefix) noexcept {
  if (!starts_with(header, component_prefix)) {
    return false;
  }
  const std::string_view suffix = header.substr(component_prefix.size());
  return suffix.empty() || suffix == ".hpp" || suffix == ".h" ||
         suffix.front() == '/' || suffix.front() == '_';
}

// Core stateless analyzer: inspects a single C++ translation unit given its
// path relative to `src/` (e.g. "pipeline/secret_vault.hpp").
// Pure function so both real repo sweeps and in-memory ablation tests share it!
std::vector<GuardViolation> analyze_src_file(std::string_view rel_from_src,
                                             std::string_view content) {
  std::vector<GuardViolation> violations;
  const auto mod_opt = classify_src_module(rel_from_src);
  if (!mod_opt.has_value()) {
    violations.push_back(GuardViolation{
        "UNKNOWN_MODULE",
        "src/" + std::string(rel_from_src),
        1,
        "File lives outside approved src/{core,pipeline,policy,audit,net,cli}/ hierarchy.",
    });
    return violations;
  }

  const ModuleInfo& mod = *mod_opt;
  const std::string display_path = "src/" + std::string(rel_from_src);
  const ScannedTranslationUnit tu = scan_cpp_source(content);

  // Rule 0 (John Lakos Self-Containment): Every non-main .cpp file under src/<mod>/<stem>.cpp
  // must #include "<mod>/<stem>.hpp" (or "<stem>.hpp") as its FIRST #include directive.
  if (rel_from_src.size() > 4 &&
      rel_from_src.substr(rel_from_src.size() - 4) == ".cpp" &&
      rel_from_src != "cli/main.cpp") {
    const std::string expected_full =
        std::string(rel_from_src.substr(0, rel_from_src.size() - 4)) + ".hpp";
    const std::size_t slash = expected_full.rfind('/');
    const std::string expected_short =
        (slash == std::string::npos) ? expected_full : expected_full.substr(slash + 1);

    if (tu.includes.empty() ||
        (tu.includes.front().header != expected_full &&
         tu.includes.front().header != expected_short)) {
      const std::size_t err_line = tu.includes.empty() ? 1 : tu.includes.front().line;
      violations.push_back(GuardViolation{
          "SELF_CONTAINED_HEADER",
          display_path,
          err_line,
          "Component .cpp must #include \"" + expected_full +
              "\" first to guarantee standalone header self-containment.",
      });
    }
  }

  // Inspect all #include directives
  for (const auto& inc : tu.includes) {
    // Rule 1: Global Banned Libraries (<regex> and conflicting/unsafe Boost components)
    if (inc.header == "regex") {
      violations.push_back(GuardViolation{
          "BANNED_STD_REGEX",
          display_path,
          inc.line,
          "Standard <regex> uses backtracking and risks catastrophic ReDoS; use Google RE2 (<re2/re2.h>).",
      });
    }
    if (matches_boost_component(inc.header, "boost/asio")) {
      violations.push_back(GuardViolation{
          "BANNED_BOOST_COMPONENT",
          display_path,
          inc.line,
          "Boost.Asio (<" + inc.header +
              ">) conflicts with ASIO_STANDALONE=1; use Standalone Asio (<asio.hpp>).",
      });
    }
    if (matches_boost_component(inc.header, "boost/regex")) {
      violations.push_back(GuardViolation{
          "BANNED_BOOST_COMPONENT",
          display_path,
          inc.line,
          "Boost.Regex (<" + inc.header +
              ">) uses backtracking and risks catastrophic ReDoS; use Google RE2 (<re2/re2.h>).",
      });
    }

    // Rule 2: Physical Layering DAG across internal src/ modules
    std::string normalized = inc.header;
    while (starts_with(normalized, "../")) {
      normalized.erase(0, 3);
    }
    if (starts_with(normalized, "./")) {
      normalized.erase(0, 2);
    }
    if (const auto target_mod = classify_src_module(normalized); target_mod.has_value()) {
      if (!is_allowed_module_dependency(mod, *target_mod)) {
        violations.push_back(GuardViolation{
            "PHYSICAL_LAYER_VIOLATION",
            display_path,
            inc.line,
            "Module '" + mod.name + "' (L" +
                std::to_string(static_cast<int>(mod.layer)) +
                ") must not #include \"" + inc.header + "\" from module '" +
                target_mod->name + "' (L" +
                std::to_string(static_cast<int>(target_mod->layer)) + ").",
        });
      }
    }

    // Rule 3: Pure I/O-Free Pipeline Isolation (src/pipeline/ must have ZERO I/O or network headers)
    if (mod.name == "pipeline") {
      static constexpr std::array<std::string_view, 15> kBannedPipelinePrefixes = {
          "asio.hpp",      "asio/",        "llhttp.h",      "nghttp2/",
          "openssl/ssl.h", "sys/socket.h", "sys/epoll.h",   "sys/event.h",
          "netinet/",      "arpa/inet.h",  "unistd.h",      "fstream",
          "filesystem",    "iostream",     "thread",
      };
      for (std::string_view banned : kBannedPipelinePrefixes) {
        if (inc.header == banned ||
            (banned.back() == '/' && starts_with(inc.header, banned))) {
          violations.push_back(GuardViolation{
              "PIPELINE_PURE_NO_IO",
              display_path,
              inc.line,
              "src/pipeline/ must remain 100% pure I/O-free for unit & fuzz testing; forbidden header <" +
                  inc.header + ">.",
          });
        }
      }
      static constexpr std::array<std::string_view, 4> kBannedPipelineBoostComponents = {
          "boost/filesystem",
          "boost/process",
          "boost/iostreams",
          "boost/beast",
      };
      for (std::string_view boost_comp : kBannedPipelineBoostComponents) {
        if (matches_boost_component(inc.header, boost_comp)) {
          violations.push_back(GuardViolation{
              "PIPELINE_PURE_NO_IO",
              display_path,
              inc.line,
              "src/pipeline/ must remain 100% pure I/O-free for unit & fuzz testing; forbidden Boost I/O header <" +
                  inc.header + ">.",
          });
        }
      }
    }

    // Rule 4A: Hot-path banned locking/threading headers (src/core, src/pipeline, src/net)
    if (mod.is_hot_path) {
      const bool is_banned_std_sync =
          inc.header == "mutex" || inc.header == "shared_mutex" ||
          inc.header == "condition_variable";
      const bool is_banned_boost_sync =
          matches_boost_component(inc.header, "boost/thread") ||
          matches_boost_component(inc.header, "boost/sync") ||
          matches_boost_component(inc.header, "boost/fiber");
      if (is_banned_std_sync || is_banned_boost_sync) {
        violations.push_back(GuardViolation{
            "HOTPATH_NO_MUTEX",
            display_path,
            inc.line,
            "Shared-Nothing hot-path module '" + mod.name +
                "' must not include <" + inc.header + ">; use thread-local state or RCU.",
        });
      }
    }
  }

  // Track namespace brace depth vs function/type brace depth heuristically so
  // namespace-scope eager RE2 objects (`namespace lexweir { static const RE2 kPat(...); }`)
  // are caught just like file-scope objects!
  for (const auto& line_entry : tu.lines) {
    const std::string_view code = line_entry.code;

    // Rule 4B: Hot-path banned locking primitives in code tokens
    if (mod.is_hot_path) {
      static constexpr std::array<std::string_view, 6> kBannedMutexTokens = {
          "mutex",      "shared_mutex", "lock_guard",
          "unique_lock","scoped_lock",  "condition_variable",
      };
      for (std::string_view tok : kBannedMutexTokens) {
        if (contains_identifier_token(code, tok)) {
          violations.push_back(GuardViolation{
              "HOTPATH_NO_MUTEX",
              display_path,
              line_entry.line,
              "Shared-Nothing hot-path module '" + mod.name +
                  "' must not use synchronization primitive '" + std::string(tok) + "'.",
          });
          break;
        }
      }
    }

    // Rule 5 (Magpie lazyre_test.go C++ equivalent):
    // Prohibit static or namespace-scope eager RE2 / std::regex construction at startup.
    // Patterns must live inside RCU PolicySnapshot or explicit arena-initialized instances.
    const bool has_re2_type =
        contains_identifier_token(code, "RE2") &&
        !starts_with(code, "#") &&
        code.find("class RE2") == std::string_view::npos &&
        code.find("struct RE2") == std::string_view::npos;

    if (has_re2_type) {
      const bool looks_like_static_or_global_init =
          (contains_identifier_token(code, "static") &&
           (code.find('(') != std::string_view::npos ||
            code.find('{') != std::string_view::npos)) ||
          (line_entry.brace_depth_at_start <= 1 &&
           code.find(';') != std::string_view::npos &&
           code.find('(') != std::string_view::npos &&
           !contains_identifier_token(code, "using") &&
           !contains_identifier_token(code, "typedef") &&
           code.find("->") == std::string_view::npos);

      if (looks_like_static_or_global_init) {
        violations.push_back(GuardViolation{
            "NO_EAGER_STATIC_REGEX",
            display_path,
            line_entry.line,
            "Static or namespace-scope RE2 compilation runs eagerly or leaks across sessions; "
            "compile patterns inside PolicySnapshot or explicit engine structs.",
        });
      }
    }

    // Rule 6 (Static Loopback-Only Bind Guard):
    // Prohibit wildcard bind tokens (INADDR_ANY, in6addr_any, IN6ADDR_ANY_INIT) in src/net/ and src/cli/.
    if (mod.name == "net" || mod.name == "cli") {
      static constexpr std::array<std::string_view, 3> kWildcardBindTokens = {
          "INADDR_ANY",
          "in6addr_any",
          "IN6ADDR_ANY_INIT",
      };
      for (std::string_view tok : kWildcardBindTokens) {
        if (contains_identifier_token(code, tok)) {
          violations.push_back(GuardViolation{
              "LOOPBACK_ONLY_BIND",
              display_path,
              line_entry.line,
              "Module '" + mod.name + "' must bind loopback-only (127.0.0.1 / ::1); "
              "wildcard bind token '" + std::string(tok) + "' is forbidden.",
          });
          break;
        }
      }
    }
  }

  // Rule 6B: Prohibit wildcard IPv4 bind literal "0.0.0.0" in code string literals
  // (ignoring comments) inside src/net/ and src/cli/.
  if (mod.name == "net" || mod.name == "cli") {
    for (const auto& lit : tu.string_literals) {
      if (contains_ipv4_wildcard(lit.value)) {
        violations.push_back(GuardViolation{
            "LOOPBACK_ONLY_BIND",
            display_path,
            lit.line,
            "Module '" + mod.name + "' must bind loopback-only (127.0.0.1 / ::1); "
            "wildcard bind string literal \"0.0.0.0\" is forbidden.",
        });
      }
    }
  }

  return violations;
}

fs::path& configured_repo_root() {
#if defined(LEXWEIR_SOURCE_DIR)
  static fs::path root = fs::path(LEXWEIR_SOURCE_DIR);
#else
  static fs::path root = fs::current_path();
#endif
  return root;
}

bool is_cpp_source_or_header(const fs::path& p) {
  const std::string ext = p.extension().string();
  return ext == ".hpp" || ext == ".h" || ext == ".cpp" || ext == ".cc";
}

}  // namespace
}  // namespace lexweir::guards

// ==============================================================================
// 1. Live Repository Sweep Test
// ==============================================================================
TEST(LexWeirArchGuards, AllProductionSourcesRespectPhysicalLayersAndBannedLibs) {
  using namespace lexweir::guards;

  const fs::path src_root = configured_repo_root() / "src";
  ASSERT_TRUE(fs::exists(src_root) && fs::is_directory(src_root))
      << "Could not locate src/ directory at: " << src_root.string();

  std::size_t scanned_files = 0;
  std::vector<GuardViolation> all_violations;

  for (const auto& entry : fs::recursive_directory_iterator(src_root)) {
    if (!entry.is_regular_file() || !is_cpp_source_or_header(entry.path())) {
      continue;
    }
    ++scanned_files;

    std::ifstream ifs(entry.path(), std::ios::binary);
    ASSERT_TRUE(ifs.is_open()) << "Failed to open " << entry.path().string();
    std::ostringstream buf;
    buf << ifs.rdbuf();

    const std::string rel =
        fs::relative(entry.path(), src_root).generic_string();
    auto file_violations = analyze_src_file(rel, buf.str());
    all_violations.insert(all_violations.end(),
                          file_violations.begin(),
                          file_violations.end());
  }

  EXPECT_TRUE(scanned_files >= 6)
      << "Expected at least 6 baseline C++ files under src/, found " << scanned_files;

  if (!all_violations.empty()) {
    std::ostringstream report;
    report << "Found " << all_violations.size()
           << " architecture / banned-library guard violation(s):\n";
    for (const auto& v : all_violations) {
      report << "  - " << v.format() << "\n";
    }
    EXPECT_TRUE(all_violations.empty()) << report.str();
  }
}

// ==============================================================================
// 2. Break-It-On-Purpose In-Memory Self-Ablation Suite (Anti-False-Green)
// ==============================================================================
TEST(LexWeirArchGuards, AblationCatchesUpwardAndPeerLayerIncludes) {
  using namespace lexweir::guards;

  // Pipeline (L1) attempting to include Net (L3) -> MUST FAIL
  const auto upward = analyze_src_file(
      "pipeline/sse_restorer.hpp",
      "#pragma once\n#include \"net/upstream_tier.hpp\"\n");
  ASSERT_EQ(upward.size(), 1u);
  EXPECT_EQ(upward[0].rule_id, "PHYSICAL_LAYER_VIOLATION");

  // Pipeline (L1A) attempting to include peer Policy (L1B) -> MUST FAIL
  const auto peer = analyze_src_file(
      "pipeline/secret_vault.hpp",
      "#pragma once\n#include \"policy/policy_snapshot.hpp\"\n");
  ASSERT_EQ(peer.size(), 1u);
  EXPECT_EQ(peer[0].rule_id, "PHYSICAL_LAYER_VIOLATION");
}

TEST(LexWeirArchGuards, AblationCatchesBannedStdRegexAndBoostComponents) {
  using namespace lexweir::guards;

  const auto std_re = analyze_src_file(
      "policy/glob_compiler.hpp",
      "#pragma once\n#include <regex>\n");
  ASSERT_EQ(std_re.size(), 1u);
  EXPECT_EQ(std_re[0].rule_id, "BANNED_STD_REGEX");

  const auto boost_asio = analyze_src_file(
      "net/listener.hpp",
      "#pragma once\n#include <boost/asio.hpp>\n#include <boost/asio/io_context.hpp>\n");
  ASSERT_EQ(boost_asio.size(), 2u);
  EXPECT_EQ(boost_asio[0].rule_id, "BANNED_BOOST_COMPONENT");
  EXPECT_EQ(boost_asio[1].rule_id, "BANNED_BOOST_COMPONENT");

  const auto boost_regex = analyze_src_file(
      "policy/glob_compiler.hpp",
      "#pragma once\n#include <boost/regex.hpp>\n#include <boost/regex/v5/regex.hpp>\n");
  ASSERT_EQ(boost_regex.size(), 2u);
  EXPECT_EQ(boost_regex[0].rule_id, "BANNED_BOOST_COMPONENT");
  EXPECT_EQ(boost_regex[1].rule_id, "BANNED_BOOST_COMPONENT");
}

TEST(LexWeirArchGuards, AblationCatchesPipelineIoAndHotPathMutexes) {
  using namespace lexweir::guards;

  const auto io_in_pipeline = analyze_src_file(
      "pipeline/ast_folder.hpp",
      "#pragma once\n#include <asio.hpp>\n#include <fstream>\n");
  EXPECT_EQ(io_in_pipeline.size(), 2u);

  const auto boost_io_in_pipeline = analyze_src_file(
      "pipeline/file_reader.hpp",
      "#pragma once\n"
      "#include <boost/filesystem.hpp>\n"
      "#include <boost/process/v2/process.hpp>\n"
      "#include <boost/iostreams/stream.hpp>\n"
      "#include <boost/beast/http.hpp>\n");
  ASSERT_EQ(boost_io_in_pipeline.size(), 4u);
  for (const auto& v : boost_io_in_pipeline) {
    EXPECT_EQ(v.rule_id, "PIPELINE_PURE_NO_IO");
  }

  const auto mutex_in_net = analyze_src_file(
      "net/connection_pool.hpp",
      "#pragma once\n#include <mutex>\nstruct Pool { std::mutex mu_; };\n");
  EXPECT_TRUE(mutex_in_net.size() >= 2u);
  EXPECT_EQ(mutex_in_net[0].rule_id, "HOTPATH_NO_MUTEX");

  const auto boost_thread_hdr = analyze_src_file(
      "net/connection_pool.hpp",
      "#pragma once\n#include <boost/thread.hpp>\n");
  ASSERT_EQ(boost_thread_hdr.size(), 1u);
  EXPECT_EQ(boost_thread_hdr[0].rule_id, "HOTPATH_NO_MUTEX");

  const auto boost_thread_mutex = analyze_src_file(
      "net/connection_pool.hpp",
      "#pragma once\n#include <boost/thread/mutex.hpp>\n");
  ASSERT_TRUE(boost_thread_mutex.size() >= 1u);
  for (const auto& v : boost_thread_mutex) {
    EXPECT_EQ(v.rule_id, "HOTPATH_NO_MUTEX");
  }

  const auto boost_sync_and_fiber = analyze_src_file(
      "core/worker_state.hpp",
      "#pragma once\n"
      "#include <boost/sync/semaphore.hpp>\n"
      "#include <boost/fiber/all.hpp>\n");
  ASSERT_EQ(boost_sync_and_fiber.size(), 2u);
  EXPECT_EQ(boost_sync_and_fiber[0].rule_id, "HOTPATH_NO_MUTEX");
  EXPECT_EQ(boost_sync_and_fiber[1].rule_id, "HOTPATH_NO_MUTEX");
}

TEST(LexWeirArchGuards, AllowsModularApprovedBoostHeaders) {
  using namespace lexweir::guards;

  const auto net_modular = analyze_src_file(
      "net/url_router.hpp",
      "#pragma once\n"
      "#include <boost/url.hpp>\n"
      "#include <boost/unordered/unordered_flat_map.hpp>\n"
      "#include <boost/pfr.hpp>\n");
  EXPECT_TRUE(net_modular.empty());

  const auto pipeline_modular = analyze_src_file(
      "pipeline/header_index.hpp",
      "#pragma once\n"
      "#include <boost/url.hpp>\n"
      "#include <boost/unordered/unordered_flat_map.hpp>\n"
      "#include <boost/pfr.hpp>\n");
  EXPECT_TRUE(pipeline_modular.empty());
}

TEST(LexWeirArchGuards, AblationCatchesEagerStaticRe2AndIgnoresCommentsAndStrings) {
  using namespace lexweir::guards;

  // Namespace-scope eager RE2 construction -> MUST FAIL (Magpie lazyre_test port)
  const auto eager_re2 = analyze_src_file(
      "pipeline/secret_vault.hpp",
      "#pragma once\n"
      "namespace lexweir::pipeline {\n"
      "static const re2::RE2 kAwsKeyPattern(\"AKIA[0-9A-Z]{16}\");\n"
      "}\n");
  ASSERT_EQ(eager_re2.size(), 1u);
  EXPECT_EQ(eager_re2[0].rule_id, "NO_EAGER_STATIC_REGEX");

  // Mentions of <regex>, <boost/asio.hpp>, and std::mutex inside comments & raw strings
  // MUST NOT trigger false positives!
  const auto clean_with_comments = analyze_src_file(
      "pipeline/doc_note.hpp",
      "#pragma once\n"
      "// Never #include <regex> or use std::mutex in hot paths!\n"
      "/* Also forbid #include <boost/asio.hpp> and net/upstream_tier.hpp */\n"
      "inline constexpr const char* kDoc = R\"doc(#include <regex> std::mutex)doc\";\n");
  EXPECT_TRUE(clean_with_comments.empty());
}

TEST(LexWeirArchGuards, AblationCatchesWildcardBindInNetAndCliAndAllowsLoopback) {
  using namespace lexweir::guards;

  // Wildcard bind identifiers in src/net/ and src/cli/ -> MUST FAIL
  const auto net_inaddr_any = analyze_src_file(
      "net/listener.hpp",
      "#pragma once\n"
      "inline unsigned long bind_addr() { return INADDR_ANY; }\n");
  ASSERT_EQ(net_inaddr_any.size(), 1u);
  EXPECT_EQ(net_inaddr_any[0].rule_id, "LOOPBACK_ONLY_BIND");

  const auto cli_in6addr_any = analyze_src_file(
      "cli/serve.hpp",
      "#pragma once\n"
      "inline auto bind_v6() { return in6addr_any; }\n");
  ASSERT_EQ(cli_in6addr_any.size(), 1u);
  EXPECT_EQ(cli_in6addr_any[0].rule_id, "LOOPBACK_ONLY_BIND");

  // Wildcard bind string literals ("0.0.0.0" and raw strings) in src/net/ and src/cli/ -> MUST FAIL
  const auto net_zero_ip = analyze_src_file(
      "net/listener.hpp",
      "#pragma once\n"
      "inline constexpr const char* kHost = \"0.0.0.0\";\n");
  ASSERT_EQ(net_zero_ip.size(), 1u);
  EXPECT_EQ(net_zero_ip[0].rule_id, "LOOPBACK_ONLY_BIND");

  const auto cli_zero_ip_raw = analyze_src_file(
      "cli/console.hpp",
      "#pragma once\n"
      "inline constexpr const char* kBind = R\"(0.0.0.0:18080)\";\n");
  ASSERT_EQ(cli_zero_ip_raw.size(), 1u);
  EXPECT_EQ(cli_zero_ip_raw[0].rule_id, "LOOPBACK_ONLY_BIND");

  // Loopback bindings, non-wildcard subnets ("10.0.0.0"), and comments mentioning
  // INADDR_ANY / in6addr_any / "0.0.0.0" -> MUST PASS
  const auto clean_loopback = analyze_src_file(
      "net/loopback_listener.hpp",
      "#pragma once\n"
      "// Never bind INADDR_ANY, in6addr_any, or \"0.0.0.0\" on local endpoints.\n"
      "/* Reject \"0.0.0.0\" at review time too. */\n"
      "inline constexpr const char* kLoopback = \"127.0.0.1\";\n"
      "inline constexpr const char* kPrivateNet = \"10.0.0.0\";\n"
      "inline unsigned long loopback_v4() { return INADDR_LOOPBACK; }\n");
  EXPECT_TRUE(clean_loopback.empty());
}

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--repo-root" && i + 1 < argc) {
      lexweir::guards::configured_repo_root() = fs::path(argv[++i]);
    }
  }
#if defined(LEXWEIR_HAS_GTEST)
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
#else
  return lexweir::guards::harness::run_all_tests();
#endif
}
