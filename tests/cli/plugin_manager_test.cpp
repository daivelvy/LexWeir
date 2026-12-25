#include "cli/plugin_manager.hpp"
#include "guard_test_harness.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::string make_temp_plugin_dir(std::string_view suffix) {
  const std::string p =
      "/tmp/lexweir_plugin_test_" + std::to_string(::getpid()) + "_" + std::string(suffix);
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p, ec);
  return p;
}

}  // namespace

TEST(PluginManagerTest, EnforcesPinnedSha256VerificationAndDeletesTamperedBinaries) {
  using namespace lexweir::cli;

  const std::string dir = make_temp_plugin_dir("sha256");
  const std::string fake_archive = dir + "/fake_sidecar_src.bin";
  {
    std::ofstream ofs(fake_archive, std::ios::binary);
    ofs << "#!/bin/sh\necho fake-gemini-web2api-go-v4.37.0\n";
  }

  const std::string real_sha = compute_file_sha256_hex(fake_archive);
  ASSERT_EQ(real_sha.size(), 64u);

  // 1. Tampered / mismatched SHA-256 MUST fail closed and leave zero installed binary!
  {
    PluginInstallOptions bad_opts{};
    bad_opts.plugin_dir = dir + "/install_root";
    bad_opts.local_archive_path = fake_archive;
    bad_opts.expected_sha256_override =
        "0000000000000000000000000000000000000000000000000000000000000000";

    std::string err;
    EXPECT_FALSE(install_gemini_web_plugin(bad_opts, err));
    EXPECT_TRUE(err.find("SHA-256") != std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(bad_opts.plugin_dir + "/bin/gemini-web2api-go"));
  }

  // 2. Exact SHA-256 match installs executable (0755) + 0600 secrets.json + 127.0.0.1 config.json!
  {
    PluginInstallOptions ok_opts{};
    ok_opts.plugin_dir = dir + "/install_root";
    ok_opts.local_archive_path = fake_archive;
    ok_opts.expected_sha256_override = real_sha;

    std::string err;
    ASSERT_TRUE(install_gemini_web_plugin(ok_opts, err));

    std::string verified_bin;
    ASSERT_TRUE(verify_installed_gemini_web_binary(
        ok_opts.plugin_dir, real_sha, verified_bin, err));
    EXPECT_TRUE(std::filesystem::exists(verified_bin));

    struct stat st_sec {};
    ASSERT_EQ(::stat((ok_opts.plugin_dir + "/secrets.json").c_str(), &st_sec), 0);
    EXPECT_EQ(st_sec.st_mode & 0777, 0600);

    struct stat st_cfg {};
    ASSERT_EQ(::stat((ok_opts.plugin_dir + "/config.json").c_str(), &st_cfg), 0);
    EXPECT_EQ(st_cfg.st_mode & 0777, 0600);

    std::ifstream cfg_in(ok_opts.plugin_dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"host\": \"127.0.0.1\"") != std::string::npos);
    EXPECT_TRUE(cfg_text.find("\"strict_model\": true") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(PluginManagerTest, ValidatesCookieKeysAndRefusesNonLoopbackPluginBindingOnSighup) {
  using namespace lexweir::cli;
  using namespace lexweir::policy;

  std::string err;
  // Missing OSID (classic mistake when copying cookies from main search domain)
  EXPECT_FALSE(validate_gemini_web_cookie_header(
      "__Secure-1PSID=abc123; __Secure-1PSIDTS=xyz789", err));
  EXPECT_TRUE(err.find("OSID") != std::string::npos);

  // Missing __Secure-1PSID
  EXPECT_FALSE(validate_gemini_web_cookie_header("OSID=osid_tok_123", err));
  EXPECT_TRUE(err.find("__Secure-1PSID") != std::string::npos);

  // Valid full Gemini Web session cookie header (including optional 'cookie:' prefix)
  EXPECT_TRUE(validate_gemini_web_cookie_header(
      "cookie: SID=1; __Secure-1PSID=psid_val; __Secure-1PSIDTS=ts_val; OSID=osid_val",
      err));

  // Policy binding + SIGHUP TestBrokenFileIsKept when non-loopback host is attempted
  const std::string dir = make_temp_plugin_dir("policy_bind");
  static constexpr std::string_view kValidYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: gw
    plugin: gemini-web
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: replace
routes:
  - agent: zcode
    default_upstream: gw
)";

  auto loaded = parse_gateway_policy_yaml(kValidYaml, 1);
  ASSERT_TRUE(loaded.ok);
  auto initial = std::make_shared<RuntimeGatewayPolicy>(*loaded.policy);
  ASSERT_TRUE(bind_managed_plugin_tokens_to_policy(dir, 4982, *initial, err));
  ASSERT_FALSE(initial->upstreams[0].upstream_bearer_token.empty());
  const std::string locked_token = initial->upstreams[0].upstream_bearer_token;

  RcuGatewayPolicyManager mgr(initial);

  // SIGHUP attempt binding managed plugin to LAN IP 192.168.1.99 MUST fail closed
  // and preserve generation 1 + original loopback upstream!
  static constexpr std::string_view kLanLeakYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: gw
    plugin: gemini-web
    host: 192.168.1.99
    port: 4982
    tls: false
routes:
  - agent: zcode
    default_upstream: gw
)";

  const auto rel = mgr.reload_from_yaml(
      kLanLeakYaml,
      [&](RuntimeGatewayPolicy& mut, std::string& berr) {
        return bind_managed_plugin_tokens_to_policy(dir, 4982, mut, berr);
      });
  EXPECT_FALSE(rel.ok);
  EXPECT_EQ(mgr.active()->generation, 1u);
  EXPECT_EQ(mgr.active()->upstreams[0].host, "127.0.0.1");
  EXPECT_EQ(mgr.active()->upstreams[0].upstream_bearer_token, locked_token);

  PluginInstallOptions dash_proxy{};
  dash_proxy.plugin_dir = dir + "/dash_test";
  dash_proxy.proxy_url = "-o/tmp/injected";
  EXPECT_FALSE(install_gemini_web_plugin(dash_proxy, err));

  const std::string real_sub = dir + "/real_target";
  const std::string sym_sub = dir + "/symlink_plugin_root";
  std::filesystem::create_directories(real_sub);
  std::filesystem::create_directory_symlink(real_sub, sym_sub);
  ManagedPluginSecrets sec{};
  EXPECT_FALSE(ensure_plugin_runtime_files(sym_sub, 4982, {}, sec, err));

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
