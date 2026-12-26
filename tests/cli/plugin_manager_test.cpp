#include "cli/plugin_manager.hpp"
#include "guard_test_harness.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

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
    EXPECT_TRUE(cfg_text.find("\"strict_model\": false") != std::string::npos);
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

TEST(PluginManagerTest, StrictModelDefaultsFalseAndPreservesExplicitTrue) {
  using namespace lexweir::cli;

  const std::string dir = make_temp_plugin_dir("strict_model");
  ManagedPluginSecrets sec{};
  std::string err;

  ASSERT_TRUE(ensure_plugin_runtime_files(dir, 4982, {}, sec, err));
  {
    std::ifstream cfg_in(dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"strict_model\": false") != std::string::npos);
  }

  // Explicitly enable strict_model in config.json and verify preservation across re-sync.
  {
    std::ifstream cfg_in(dir + "/config.json");
    std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                         std::istreambuf_iterator<char>());
    const std::size_t pos = cfg_text.find("\"strict_model\": false");
    ASSERT_TRUE(pos != std::string::npos);
    cfg_text.replace(pos, std::strlen("\"strict_model\": false"), "\"strict_model\": true");
    std::ofstream cfg_out(dir + "/config.json", std::ios::binary | std::ios::trunc);
    cfg_out << cfg_text;
  }

  ASSERT_TRUE(ensure_plugin_runtime_files(dir, 4982, {}, sec, err));
  {
    std::ifstream cfg_in(dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"strict_model\": true") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(PluginManagerTest, ClearProxyClearsConfigAndSidecarPoolAndImportsLargeCookie) {
  using namespace lexweir::cli;

  // Reject mutually exclusive --proxy and --clear-proxy with exit code 2.
  {
    char arg0[] = "lexweir";
    char arg1[] = "plugin";
    char arg2[] = "install";
    char arg3[] = "gemini-web";
    char arg4[] = "--proxy";
    char arg5[] = "http://127.0.0.1:7890";
    char arg6[] = "--clear-proxy";
    char* argv_install[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, nullptr};
    EXPECT_EQ(run_plugin_cli_command(7, argv_install), 2);

    char arg2_login[] = "login";
    char* argv_login[] = {arg0, arg1, arg2_login, arg3, arg4, arg5, arg6, nullptr};
    EXPECT_EQ(run_plugin_cli_command(7, argv_login), 2);
  }

  const std::string dir = make_temp_plugin_dir("clear_proxy_large_cookie");
  ManagedPluginSecrets sec{};
  std::string err;

  // 1. Persist a proxy first and confirm it is written into config.json.
  ASSERT_TRUE(ensure_plugin_runtime_files(
      dir, 4982, "http://127.0.0.1:7890", sec, err, false));
  {
    std::ifstream cfg_in(dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"proxy\": \"http://127.0.0.1:7890\"") != std::string::npos);
  }
  EXPECT_FALSE(ensure_plugin_runtime_files(
      dir, 4982, "http://127.0.0.1:7890", sec, err, true));

  // 2. Start a loopback stub sidecar server to verify proxy cleanup + >4096B cookie import.
  const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_TRUE(listen_fd >= 0);
  int yes = 1;
  (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  ASSERT_EQ(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
  ASSERT_EQ(::listen(listen_fd, 16), 0);

  socklen_t addr_len = sizeof(addr);
  ASSERT_EQ(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &addr_len), 0);
  const std::uint16_t stub_port = ntohs(addr.sin_port);

  std::atomic<bool> stop_stub{false};
  std::atomic<bool> saw_get_proxies{false};
  std::atomic<bool> saw_del_proxy_1{false};
  std::atomic<bool> saw_del_proxy_2{false};
  std::atomic<std::size_t> cookie_post_body_len{0};
  std::string captured_cookie_body;

  std::thread stub_thread([&]() {
    while (!stop_stub.load(std::memory_order_relaxed)) {
      pollfd pfd{};
      pfd.fd = listen_fd;
      pfd.events = POLLIN;
      const int pr = ::poll(&pfd, 1, 50);
      if (pr <= 0) {
        continue;
      }
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) {
        continue;
      }

      std::string raw_req;
      raw_req.reserve(8192);
      char buf[4096];
      std::size_t header_end = std::string::npos;
      std::size_t content_length = 0;
      for (;;) {
        const ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
        if (n <= 0) {
          break;
        }
        raw_req.append(buf, static_cast<std::size_t>(n));
        if (header_end == std::string::npos) {
          header_end = raw_req.find("\r\n\r\n");
          if (header_end != std::string::npos) {
            const std::string_view hdrs(raw_req.data(), header_end);
            const std::size_t cl_pos = hdrs.find("Content-Length:");
            if (cl_pos != std::string_view::npos) {
              std::size_t p = cl_pos + std::strlen("Content-Length:");
              while (p < hdrs.size() && (hdrs[p] == ' ' || hdrs[p] == '\t')) {
                ++p;
              }
              content_length = static_cast<std::size_t>(std::strtoull(hdrs.data() + p, nullptr, 10));
            }
          }
        }
        if (header_end != std::string::npos &&
            raw_req.size() >= header_end + 4 + content_length) {
          break;
        }
      }

      const std::size_t line_end = raw_req.find("\r\n");
      const std::string req_line =
          (line_end == std::string::npos) ? raw_req : raw_req.substr(0, line_end);
      std::string resp_body = "{}";
      if (req_line.rfind("GET /v1/models ", 0) == 0) {
        resp_body = "{\"data\":[{\"id\":\"gemini-4-neon\"}]}";
      } else if (req_line.rfind("GET /admin/api/proxies ", 0) == 0) {
        saw_get_proxies.store(true, std::memory_order_relaxed);
        resp_body =
            "{\"proxies\":[{\"id\":1,\"url\":\"http://127.0.0.1:7890\"},"
            "{\"id\":\"p2\",\"url\":\"http://127.0.0.1:7891\"}]}";
      } else if (req_line.rfind("DELETE /admin/api/proxies/1 ", 0) == 0) {
        saw_del_proxy_1.store(true, std::memory_order_relaxed);
        resp_body = "{\"deleted\":true}";
      } else if (req_line.rfind("DELETE /admin/api/proxies/p2 ", 0) == 0) {
        saw_del_proxy_2.store(true, std::memory_order_relaxed);
        resp_body = "{\"deleted\":true}";
      } else if (req_line.rfind("POST /admin/api/cookies ", 0) == 0) {
        if (header_end != std::string::npos) {
          captured_cookie_body = raw_req.substr(header_end + 4, content_length);
          cookie_post_body_len.store(captured_cookie_body.size(), std::memory_order_relaxed);
        }
        resp_body = "{\"ok\":true}";
      }

      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
          "Content-Length: " + std::to_string(resp_body.size()) + "\r\n\r\n" + resp_body;
      (void)::send(cfd, resp.data(), resp.size(), 0);
      (void)::close(cfd);
    }
  });

  // 3. Construct a >5000-byte cookie containing __Secure-1PSID and OSID.
  const std::string pad(4950, 'x');
  const std::string large_cookie =
      "SID=1; PAD=" + pad + "; __Secure-1PSID=psid_5k_token; OSID=osid_5k_token";
  ASSERT_TRUE(large_cookie.size() > 5000u);
  ASSERT_TRUE(validate_gemini_web_cookie_header(large_cookie, err));

  PluginLoginOptions login_opts{};
  login_opts.plugin_dir = dir;
  login_opts.raw_cookie = large_cookie;
  login_opts.clear_proxy = true;
  login_opts.sidecar_port = stub_port;
  login_opts.custom_binary_override = "/bin/true";

  std::vector<std::string> models;
  const bool ok = login_gemini_web_plugin(login_opts, models, err);

  stop_stub.store(true, std::memory_order_relaxed);
  stub_thread.join();
  (void)::close(listen_fd);

  ASSERT_TRUE(ok);
  ASSERT_EQ(models.size(), 1u);
  EXPECT_EQ(models[0], "gemini-4-neon");
  EXPECT_TRUE(saw_get_proxies.load());
  EXPECT_TRUE(saw_del_proxy_1.load());
  EXPECT_TRUE(saw_del_proxy_2.load());
  EXPECT_TRUE(cookie_post_body_len.load() > 5000u);
  EXPECT_TRUE(captured_cookie_body.find("OSID=osid_5k_token") != std::string::npos);
  EXPECT_TRUE(captured_cookie_body.find("__Secure-1PSID=psid_5k_token") != std::string::npos);

  {
    std::ifstream cfg_in(dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"proxy\": \"\"") != std::string::npos);
    EXPECT_TRUE(cfg_text.find("127.0.0.1:7890") == std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
