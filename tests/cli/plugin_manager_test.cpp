#include "cli/plugin_manager.hpp"
#include "guard_test_harness.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

std::string make_temp_plugin_dir(std::string_view suffix) {
  const std::string p =
      "/tmp/lexweir_plugin_test_" + std::to_string(::getpid()) + "_" + std::string(suffix);
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p, ec);
  return p;
}

int run_cmd(const std::vector<std::string>& args) {
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (const auto& s : args) {
    argv.push_back(const_cast<char*>(s.c_str()));
  }
  argv.push_back(nullptr);
  pid_t pid = -1;
  if (::posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) {
    return -1;
  }
  int st = 0;
  while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

std::uint16_t pick_free_loopback_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return 0;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    (void)::close(fd);
    return 0;
  }
  socklen_t len = sizeof(addr);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    (void)::close(fd);
    return 0;
  }
  const std::uint16_t port = ntohs(addr.sin_port);
  (void)::close(fd);
  return port;
}

}  // namespace

TEST(PluginManagerTest, EnforcesPinnedSha256VerificationTarGzExtractionAndLegacyCleanup) {
  using namespace lexweir::cli;

  const std::string dir = make_temp_plugin_dir("sha256_targz");
  const auto asset = current_platform_gemini_web_asset();
  ASSERT_FALSE(asset.platform_key.empty());
  ASSERT_EQ(asset.expected_sha256_hex.size(), 64u);
  EXPECT_TRUE(asset.asset_filename.find("gemini-web2api-v0.2.4-") == 0);

  // Build a synthetic .tar.gz matching the Mag1cFall/Gemini-Web2API v0.2.4 layout.
  const std::string pkg_dir_name = std::string(
      asset.asset_filename.substr(0, asset.asset_filename.size() - std::strlen(".tar.gz")));
  const std::string stage_src = dir + "/src_pkg";
  std::filesystem::create_directories(stage_src + "/" + pkg_dir_name);
  const std::string inner_bin = stage_src + "/" + pkg_dir_name + "/gemini-web2api";
  {
    std::ofstream ofs(inner_bin, std::ios::binary);
    ofs << "#!/bin/sh\necho fake-Mag1cFall-Gemini-Web2API-v0.2.4\n";
  }
  ASSERT_EQ(::chmod(inner_bin.c_str(), 0755), 0);

  const std::string fake_archive = dir + "/" + std::string(asset.asset_filename);
  ASSERT_EQ(run_cmd({"tar", "-czf", fake_archive, "-C", stage_src, pkg_dir_name}), 0);

  const std::string real_sha = compute_file_sha256_hex(fake_archive);
  ASSERT_EQ(real_sha.size(), 64u);

  // Plant a legacy gemini-web2api-go binary to verify upgrade removes it.
  const std::string install_root = dir + "/install_root";
  std::filesystem::create_directories(install_root + "/bin");
  const std::string legacy_bin = install_root + "/bin/gemini-web2api-go";
  {
    std::ofstream ofs(legacy_bin, std::ios::binary);
    ofs << "#!/bin/sh\necho legacy-v4.37.0\n";
  }
  ASSERT_TRUE(std::filesystem::exists(legacy_bin));

  // 1. Tampered / mismatched SHA-256 MUST fail closed and leave zero installed binary!
  {
    PluginInstallOptions bad_opts{};
    bad_opts.plugin_dir = install_root;
    bad_opts.local_archive_path = fake_archive;
    bad_opts.expected_sha256_override =
        "0000000000000000000000000000000000000000000000000000000000000000";

    std::string err;
    EXPECT_FALSE(install_gemini_web_plugin(bad_opts, err));
    EXPECT_TRUE(err.find("SHA-256") != std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(install_root + "/bin/gemini-web2api"));
  }

  // 2. Exact SHA-256 match extracts bin/gemini-web2api (0755), writes manifest + 0600 secrets/config,
  //    creates auth/ (0700), and removes legacy bin/gemini-web2api-go!
  {
    PluginInstallOptions ok_opts{};
    ok_opts.plugin_dir = install_root;
    ok_opts.local_archive_path = fake_archive;
    ok_opts.expected_sha256_override = real_sha;

    std::string err;
    ASSERT_TRUE(install_gemini_web_plugin(ok_opts, err));

    std::string verified_bin;
    ASSERT_TRUE(verify_installed_gemini_web_binary(
        install_root, real_sha, verified_bin, err));
    EXPECT_TRUE(std::filesystem::exists(verified_bin));
    EXPECT_TRUE(verified_bin.ends_with("/bin/gemini-web2api"));
    EXPECT_FALSE(std::filesystem::exists(legacy_bin));
    EXPECT_TRUE(std::filesystem::is_directory(install_root + "/auth"));

    struct stat st_sec {};
    ASSERT_EQ(::stat((install_root + "/secrets.json").c_str(), &st_sec), 0);
    EXPECT_EQ(st_sec.st_mode & 0777, 0600);

    struct stat st_cfg {};
    ASSERT_EQ(::stat((install_root + "/config.json").c_str(), &st_cfg), 0);
    EXPECT_EQ(st_cfg.st_mode & 0777, 0600);

    std::ifstream cfg_in(install_root + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"host\": \"127.0.0.1\"") != std::string::npos);
    EXPECT_TRUE(cfg_text.find("\"open_ui\": false") != std::string::npos);
    EXPECT_TRUE(cfg_text.find("\"save_history\": false") != std::string::npos);

    // 3. Post-install binary tampering MUST fail verify_installed_gemini_web_binary!
    {
      std::ofstream tamper(verified_bin, std::ios::binary | std::ios::app);
      tamper << "# tampered\n";
    }
    std::string dummy_bin;
    EXPECT_FALSE(verify_installed_gemini_web_binary(
        install_root, real_sha, dummy_bin, err));
    EXPECT_TRUE(err.find("SHA-256") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(PluginManagerTest, RejectsTarGzPathTraversalArchive) {
  using namespace lexweir::cli;

  const std::string dir = make_temp_plugin_dir("tar_traversal");
  const std::string evil_tar = dir + "/evil.tar.gz";
  const std::string py_code =
      "import io, sys, tarfile\n"
      "with tarfile.open(sys.argv[1], 'w:gz') as tf:\n"
      "    ti = tarfile.TarInfo('../escape_gemini_web2api')\n"
      "    data = b'pwned'\n"
      "    ti.size = len(data)\n"
      "    tf.addfile(ti, io.BytesIO(data))\n";
  ASSERT_EQ(run_cmd({"python3", "-c", py_code, evil_tar}), 0);

  const std::string evil_sha = compute_file_sha256_hex(evil_tar);
  ASSERT_EQ(evil_sha.size(), 64u);

  PluginInstallOptions opts{};
  opts.plugin_dir = dir + "/install_root";
  opts.local_archive_path = evil_tar;
  opts.expected_sha256_override = evil_sha;

  std::string err;
  EXPECT_FALSE(install_gemini_web_plugin(opts, err));
  EXPECT_TRUE(err.find("unsafe tar archive member") != std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(opts.plugin_dir + "/bin/gemini-web2api"));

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
    reasoning_effort_max: high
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

TEST(PluginManagerTest, SpawnsHeadlessSidecarWithZeroArgvSecretsAndSanitizedEnv) {
  using namespace lexweir::cli;
  using namespace lexweir::policy;

  const std::string dir = make_temp_plugin_dir("spawn_env");
  const std::uint16_t port = pick_free_loopback_port();
  ASSERT_TRUE(port > 0);

  const std::string dump_file = dir + "/spawn_dump.json";
  const std::string stub_bin = dir + "/stub_gemini_web2api.py";
  {
    std::ofstream ofs(stub_bin, std::ios::binary);
    ofs << "#!/usr/bin/env python3\n"
           "import http.server, json, os, signal, sys\n"
           "dump_path = '" << dump_file << "'\n"
           "listen_idx = sys.argv.index('--listen') + 1\n"
           "host, port_s = sys.argv[listen_idx].rsplit(':', 1)\n"
           "info = {\n"
           "  'argv': sys.argv,\n"
           "  'cwd': os.getcwd(),\n"
           "  'PROXY_API_KEY': os.environ.get('PROXY_API_KEY', ''),\n"
           "  'ADMIN_AUTH_ENABLED': os.environ.get('ADMIN_AUTH_ENABLED', ''),\n"
           "  'ADMIN_USERNAME': os.environ.get('ADMIN_USERNAME', ''),\n"
           "  'ADMIN_PASSWORD': os.environ.get('ADMIN_PASSWORD', ''),\n"
           "  'GEMINI_SAVE_HISTORY': os.environ.get('GEMINI_SAVE_HISTORY', ''),\n"
           "  'OPEN_UI': os.environ.get('OPEN_UI', ''),\n"
           "  'LISTEN_ADDR': os.environ.get('LISTEN_ADDR', ''),\n"
           "  'GEMINI_AUTH_STATES': os.environ.get('GEMINI_AUTH_STATES', ''),\n"
           "  'PROXY': os.environ.get('PROXY', ''),\n"
           "}\n"
           "with open(dump_path, 'w') as f:\n"
           "    json.dump(info, f)\n"
           "class H(http.server.BaseHTTPRequestHandler):\n"
           "    def log_message(self, *args): pass\n"
           "    def do_GET(self):\n"
           "        if self.path == '/readyz':\n"
           "            b = b'{\"status\":\"ok\",\"accounts\":1,\"available\":1,\"version\":\"v0.2.4\"}'\n"
           "            self.send_response(200)\n"
           "            self.send_header('Content-Type', 'application/json')\n"
           "            self.send_header('Content-Length', str(len(b)))\n"
           "            self.end_headers()\n"
           "            self.wfile.write(b)\n"
           "        elif self.path == '/v1/models':\n"
           "            b = b'{\"data\":[{\"id\":\"gemini-4-neon\"}]}'\n"
           "            self.send_response(200)\n"
           "            self.send_header('Content-Type', 'application/json')\n"
           "            self.send_header('Content-Length', str(len(b)))\n"
           "            self.end_headers()\n"
           "            self.wfile.write(b)\n"
           "        else:\n"
           "            self.send_response(404)\n"
           "            self.end_headers()\n"
           "srv = http.server.HTTPServer((host, int(port_s)), H)\n"
           "signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))\n"
           "srv.serve_forever()\n";
  }
  ASSERT_EQ(::chmod(stub_bin.c_str(), 0755), 0);

  const std::string stub_sha = compute_file_sha256_hex(stub_bin);
  PluginInstallOptions iopts{};
  iopts.plugin_dir = dir;
  iopts.local_archive_path = stub_bin;
  iopts.sidecar_port = port;
  iopts.expected_sha256_override = stub_sha;
  std::string err;
  ASSERT_TRUE(install_gemini_web_plugin(iopts, err));

  ManagedPluginSecrets sec{};
  ASSERT_TRUE(ensure_plugin_runtime_files(dir, port, {}, sec, err));

  RuntimeGatewayPolicy pol{};
  UpstreamEndpointPolicy up{};
  up.id = "local_gemini_web";
  up.host = "127.0.0.1";
  up.port = port;
  up.managed_plugin = "gemini-web";
  pol.upstreams.push_back(up);

  ManagedSidecarSupervisor sup;
  ASSERT_TRUE(sup.start_for_policy(pol, dir, false, err, {}, stub_sha));
  EXPECT_TRUE(sup.owns_child());
  EXPECT_EQ(print_gemini_web_plugin_status(dir, port, stub_sha), 0);

  std::ifstream din(dump_file);
  ASSERT_TRUE(din.is_open());
  const std::string dump((std::istreambuf_iterator<char>(din)),
                         std::istreambuf_iterator<char>());
  // Verify zero secret leakage in argv!
  const std::size_t argv_pos = dump.find("\"argv\":");
  const std::size_t cwd_pos = dump.find("\"cwd\":");
  ASSERT_TRUE(argv_pos != std::string::npos && cwd_pos != std::string::npos);
  const std::string argv_slice = dump.substr(argv_pos, cwd_pos - argv_pos);
  EXPECT_TRUE(argv_slice.find("--listen") != std::string::npos);
  EXPECT_TRUE(argv_slice.find("127.0.0.1:" + std::to_string(port)) != std::string::npos);
  EXPECT_TRUE(argv_slice.find("--open-ui=false") != std::string::npos);
  EXPECT_TRUE(argv_slice.find(sec.api_key) == std::string::npos);
  EXPECT_TRUE(argv_slice.find(sec.admin_token) == std::string::npos);

  // Verify sanitized envp values!
  EXPECT_TRUE(dump.find("\"PROXY_API_KEY\": \"" + sec.api_key + "\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"ADMIN_AUTH_ENABLED\": \"true\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"ADMIN_USERNAME\": \"admin\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"ADMIN_PASSWORD\": \"" + sec.admin_token + "\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"GEMINI_SAVE_HISTORY\": \"false\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"OPEN_UI\": \"false\"") != std::string::npos);
  EXPECT_TRUE(dump.find("\"LISTEN_ADDR\": \"127.0.0.1:" + std::to_string(port) + "\"") != std::string::npos);

  sup.stop();
  EXPECT_FALSE(sup.owns_child());

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(PluginManagerTest, ClearProxyUpdatesConfigAndSidecarAndImportsLargeCookieViaAdminApi) {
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

  // 2. Start a loopback stub Mag1cFall/Gemini-Web2API server to verify:
  //    /readyz (503 pre-login) + POST /api/auth/login (gw_admin cookie)
  //    + PUT /api/config (clear proxy) + POST /api/accounts/import/cookie (>5000B cookie).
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
  std::atomic<bool> saw_readyz{false};
  std::atomic<bool> saw_auth_login{false};
  std::atomic<bool> saw_put_config_clear_proxy{false};
  std::atomic<bool> saw_import_with_admin_cookie{false};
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
      const std::string req_hdrs =
          (header_end == std::string::npos) ? raw_req : raw_req.substr(0, header_end);
      const std::string req_body =
          (header_end == std::string::npos) ? std::string()
                                            : raw_req.substr(header_end + 4, content_length);

      std::string status_line = "HTTP/1.1 200 OK";
      std::string extra_hdrs;
      std::string resp_body = "{}";
      if (req_line.rfind("GET /readyz ", 0) == 0) {
        saw_readyz.store(true, std::memory_order_relaxed);
        status_line = "HTTP/1.1 503 Service Unavailable";
        resp_body = "{\"status\":\"not_ready\",\"accounts\":0,\"available\":0,\"version\":\"v0.2.4\"}";
      } else if (req_line.rfind("GET /v1/models ", 0) == 0) {
        resp_body = "{\"data\":[{\"id\":\"gemini-4-neon\"},{\"id\":\"gemini-4-carbon\"}]}";
      } else if (req_line.rfind("POST /api/auth/login ", 0) == 0) {
        if (req_body.find("\"username\":\"admin\"") != std::string::npos &&
            req_body.find(sec.admin_token) != std::string::npos) {
          saw_auth_login.store(true, std::memory_order_relaxed);
          extra_hdrs = "Set-Cookie: gw_admin=stub_sess_tok_99; HttpOnly; Path=/\r\n";
          resp_body = "{\"ok\":true}";
        } else {
          status_line = "HTTP/1.1 401 Unauthorized";
          resp_body = "{\"error\":\"bad_creds\"}";
        }
      } else if (req_line.rfind("PUT /api/config ", 0) == 0) {
        if (req_hdrs.find("Cookie: gw_admin=stub_sess_tok_99") != std::string::npos &&
            req_body.find("\"proxy\":\"\"") != std::string::npos) {
          saw_put_config_clear_proxy.store(true, std::memory_order_relaxed);
          resp_body = "{\"ok\":true}";
        } else {
          status_line = "HTTP/1.1 401 Unauthorized";
        }
      } else if (req_line.rfind("POST /api/accounts/import/cookie ", 0) == 0) {
        if (req_hdrs.find("Cookie: gw_admin=stub_sess_tok_99") != std::string::npos) {
          saw_import_with_admin_cookie.store(true, std::memory_order_relaxed);
          captured_cookie_body = req_body;
          cookie_post_body_len.store(captured_cookie_body.size(), std::memory_order_relaxed);
          resp_body = "{\"ok\":true}";
        } else {
          status_line = "HTTP/1.1 401 Unauthorized";
        }
      }

      const std::string resp =
          status_line + "\r\nContent-Type: application/json\r\nConnection: close\r\n" +
          extra_hdrs + "Content-Length: " + std::to_string(resp_body.size()) +
          "\r\n\r\n" + resp_body;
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
  ASSERT_EQ(models.size(), 2u);
  EXPECT_EQ(models[0], "gemini-4-neon");
  EXPECT_EQ(models[1], "gemini-4-carbon");
  EXPECT_TRUE(saw_readyz.load());
  EXPECT_TRUE(saw_auth_login.load());
  EXPECT_TRUE(saw_put_config_clear_proxy.load());
  EXPECT_TRUE(saw_import_with_admin_cookie.load());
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

TEST(PluginManagerTest, DefaultPolicyUsesFourWorkersAndHighReasoningCeiling) {
  using namespace lexweir::cli;
  using namespace lexweir::policy;

  const std::string managed_yaml =
      make_default_gemini_web_policy_yaml("127.0.0.1", 4982, 3425, true);
  const auto managed_loaded = parse_gateway_policy_yaml(managed_yaml, 1);
  ASSERT_TRUE(managed_loaded.ok);
  EXPECT_EQ(managed_loaded.policy->workers, 4u);
  EXPECT_TRUE(managed_loaded.policy->no_cross_tier_failover);
  ASSERT_EQ(managed_loaded.policy->upstreams.size(), 1u);
  EXPECT_EQ(managed_loaded.policy->upstreams[0].managed_plugin, "gemini-web");
  EXPECT_EQ(managed_loaded.policy->upstreams[0].tool_mode, UpstreamToolMode::kXmlShim);
  EXPECT_EQ(managed_loaded.policy->upstreams[0].trust_tier,
            UpstreamTrustTier::kWebSessionSidecar);
  EXPECT_EQ(managed_loaded.policy->upstreams[0].auth_mode, UpstreamAuthMode::kReplace);
  EXPECT_EQ(managed_loaded.policy->upstreams[0].weight, 1u);
  EXPECT_EQ(managed_loaded.policy->upstreams[0].cooldown_sec, 60u);
  const auto* zcode_route = managed_loaded.policy->resolve_route_for_agent(AgentId::kZCode);
  ASSERT_TRUE(zcode_route != nullptr);
  EXPECT_EQ(zcode_route->confidential_min_tier, UpstreamTrustTier::kEnterpriseZdr);
  EXPECT_EQ(zcode_route->allowed_tiers_mask,
            trust_tier_bit(UpstreamTrustTier::kWebSessionSidecar));

  const std::string ext_yaml =
      make_default_gemini_web_policy_yaml("127.0.0.1", 4982, 3425, false);
  const auto ext_loaded = parse_gateway_policy_yaml(ext_yaml, 1);
  ASSERT_TRUE(ext_loaded.ok);
  EXPECT_EQ(ext_loaded.policy->workers, 4u);
  ASSERT_EQ(ext_loaded.policy->upstreams.size(), 1u);
  EXPECT_TRUE(ext_loaded.policy->upstreams[0].managed_plugin.empty());
  EXPECT_EQ(ext_loaded.policy->upstreams[0].tool_mode, UpstreamToolMode::kXmlShim);
  EXPECT_EQ(ext_loaded.policy->upstreams[0].auth_mode, UpstreamAuthMode::kNone);
}

TEST(PluginManagerTest, NormalizesFirefoxMultilineAndCurlCookiesIntoAdminImportApi) {
  using namespace lexweir::cli;

  std::string err;

  // 1. Firefox HTTP/2 multi-line Cookie headers
  const std::string ff_multiline =
      "cookie: SID=s1\n"
      "cookie: __Secure-1PSID=psid_ff_123\n"
      "cookie: OSID=osid_ff_456\n";
  const std::string ff_norm = normalize_gemini_web_cookie_input(ff_multiline);
  EXPECT_EQ(ff_norm, "SID=s1; __Secure-1PSID=psid_ff_123; OSID=osid_ff_456");
  EXPECT_TRUE(validate_gemini_web_cookie_header(ff_norm, err));

  // 2. POSIX Copy as cURL with backslash line continuations, -H and $'...' ANSI-C quoting
  const std::string curl_posix =
      "curl 'https://gemini.google.com/_/BardChatUi/data/batchexecute' \\\n"
      "  -H 'accept: */*' \\\n"
      "  -H $'Cookie: SID=s2; __Secure-1PSID=psid_curl_789;\n  OSID=osid_curl_abc' \\\n"
      "  --compressed";
  const std::string curl_norm = normalize_gemini_web_cookie_input(curl_posix);
  EXPECT_EQ(curl_norm, "SID=s2; __Secure-1PSID=psid_curl_789; OSID=osid_curl_abc");
  EXPECT_TRUE(validate_gemini_web_cookie_header(curl_norm, err));

  // 3. curl.exe with double quotes and --cookie / -b flags
  const std::string curl_win =
      "curl.exe \"https://gemini.google.com/app\" ^\r\n"
      "  -b \"SID=s3; __Secure-1PSID=psid_win_111\" ^\r\n"
      "  --cookie=\"OSID=osid_win_222\"";
  const std::string win_norm = normalize_gemini_web_cookie_input(curl_win);
  EXPECT_EQ(win_norm, "SID=s3; __Secure-1PSID=psid_win_111; OSID=osid_win_222");
  EXPECT_TRUE(validate_gemini_web_cookie_header(win_norm, err));

  // 4. End-to-end login_gemini_web_plugin with raw Copy as cURL against v0.2.4 admin API
  const std::string dir = make_temp_plugin_dir("curl_cookie_import");
  ManagedPluginSecrets sec{};
  ASSERT_TRUE(ensure_plugin_runtime_files(dir, 4982, {}, sec, err));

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
  std::string last_cookie_body;

  std::thread stub_thread([&]() {
    while (!stop_stub.load(std::memory_order_relaxed)) {
      pollfd pfd{};
      pfd.fd = listen_fd;
      pfd.events = POLLIN;
      if (::poll(&pfd, 1, 50) <= 0) {
        continue;
      }
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) {
        continue;
      }
      std::string raw_req;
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
      const std::string req_hdrs =
          (header_end == std::string::npos) ? raw_req : raw_req.substr(0, header_end);
      const std::string req_body =
          (header_end == std::string::npos) ? std::string()
                                            : raw_req.substr(header_end + 4, content_length);

      std::string status_line = "HTTP/1.1 200 OK";
      std::string extra_hdrs;
      std::string resp_body = "{}";
      if (req_line.rfind("GET /readyz ", 0) == 0) {
        status_line = "HTTP/1.1 503 Service Unavailable";
        resp_body = "{\"status\":\"not_ready\"}";
      } else if (req_line.rfind("GET /v1/models ", 0) == 0) {
        resp_body = "{\"data\":[{\"id\":\"gemini-4-neon\"}]}";
      } else if (req_line.rfind("POST /api/auth/login ", 0) == 0) {
        if (req_body.find(sec.admin_token) != std::string::npos) {
          extra_hdrs = "Set-Cookie: gw_admin=stub_norm_tok; HttpOnly; Path=/\r\n";
          resp_body = "{\"ok\":true}";
        } else {
          status_line = "HTTP/1.1 401 Unauthorized";
        }
      } else if (req_line.rfind("POST /api/accounts/import/cookie ", 0) == 0) {
        if (req_hdrs.find("Cookie: gw_admin=stub_norm_tok") != std::string::npos) {
          last_cookie_body = req_body;
          resp_body = "{\"ok\":true}";
        } else {
          status_line = "HTTP/1.1 401 Unauthorized";
        }
      }
      const std::string resp =
          status_line + "\r\nContent-Type: application/json\r\nConnection: close\r\n" +
          extra_hdrs + "Content-Length: " + std::to_string(resp_body.size()) +
          "\r\n\r\n" + resp_body;
      (void)::send(cfd, resp.data(), resp.size(), 0);
      (void)::close(cfd);
    }
  });

  PluginLoginOptions opts{};
  opts.plugin_dir = dir;
  opts.raw_cookie = curl_posix;
  opts.sidecar_port = stub_port;
  opts.custom_binary_override = "/bin/true";
  std::vector<std::string> models;
  ASSERT_TRUE(login_gemini_web_plugin(opts, models, err)) << err;
  EXPECT_TRUE(last_cookie_body.find("__Secure-1PSID=psid_curl_789; OSID=osid_curl_abc") !=
              std::string::npos);
  EXPECT_TRUE(last_cookie_body.find("curl ") == std::string::npos);

  stop_stub.store(true, std::memory_order_relaxed);
  stub_thread.join();
  (void)::close(listen_fd);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(PluginManagerTest, RawMultilinePasteDrainCapturesAllLinesAndRejectsOverflow) {
  using namespace lexweir::cli;

  // 1. Multi-line burst written to an open pipe (simulating TTY paste) must be fully drained
  //    without exiting on the first newline.
  {
    int fds[2]{-1, -1};
    ASSERT_EQ(::pipe(fds), 0);
    const std::string payload =
        "curl 'https://gemini.google.com/app' \\\n"
        "  -H 'cookie: __Secure-1PSID=psid_tty; OSID=osid_tty'\n";
    ASSERT_EQ(::write(fds[1], payload.data(), payload.size()),
              static_cast<ssize_t>(payload.size()));

    std::string out;
    std::string err;
    ASSERT_TRUE(read_raw_multiline_paste_from_fd(fds[0], out, err, 25));
    (void)::close(fds[1]);
    (void)::close(fds[0]);

    EXPECT_TRUE(out.find("__Secure-1PSID=psid_tty") != std::string::npos);
    EXPECT_TRUE(out.find("OSID=osid_tty") != std::string::npos);
    const std::string norm = normalize_gemini_web_cookie_input(out);
    EXPECT_TRUE(validate_gemini_web_cookie_header(norm, err));
  }

  // 2. Oversized >65536B paste is rejected safely with cleared output buffer.
  {
    int fds[2]{-1, -1};
    ASSERT_EQ(::pipe(fds), 0);
    std::thread writer([&]() {
      const std::string big(70000, 'A');
      std::size_t off = 0;
      while (off < big.size()) {
        const ssize_t n = ::write(fds[1], big.data() + off, big.size() - off);
        if (n <= 0) {
          break;
        }
        off += static_cast<std::size_t>(n);
      }
      (void)::close(fds[1]);
    });

    std::string out;
    std::string err;
    EXPECT_FALSE(read_raw_multiline_paste_from_fd(fds[0], out, err, 25));
    (void)::close(fds[0]);
    writer.join();

    EXPECT_TRUE(out.empty());
    EXPECT_TRUE(err.find("65536") != std::string::npos);
  }
}

TEST(PluginManagerTest, OfflineInstallClearProxySpawnsTemporarySidecarWhenStateExists) {
  using namespace lexweir::cli;

  const std::uint16_t free_port = pick_free_loopback_port();
  ASSERT_TRUE(free_port != 0);

  const std::string dir = make_temp_plugin_dir("offline_clear_proxy");
  const std::string marker_path = dir + "/proxy_cleared.marker";
  const std::string fake_bin_src = dir + "/stub_sidecar_v024.py";
  {
    std::ofstream ofs(fake_bin_src, std::ios::binary);
    ofs << "#!/usr/bin/env python3\n"
        << "import http.server, json, os, signal, sys\n"
        << "listen_idx = sys.argv.index('--listen') + 1\n"
        << "host, port_s = sys.argv[listen_idx].rsplit(':', 1)\n"
        << "admin_pw = os.environ.get('ADMIN_PASSWORD', '')\n"
        << "class H(http.server.BaseHTTPRequestHandler):\n"
        << "    def log_message(self, *args): pass\n"
        << "    def do_GET(self):\n"
        << "        if self.path == '/readyz':\n"
        << "            body = b'{\"status\":\"ok\",\"version\":\"v0.2.4\"}'\n"
        << "            self.send_response(200)\n"
        << "        else:\n"
        << "            body = b'{\"data\":[]}'\n"
        << "            self.send_response(200)\n"
        << "        self.send_header('Content-Type', 'application/json')\n"
        << "        self.send_header('Content-Length', str(len(body)))\n"
        << "        self.end_headers()\n"
        << "        self.wfile.write(body)\n"
        << "    def do_POST(self):\n"
        << "        ln = int(self.headers.get('Content-Length', '0'))\n"
        << "        raw = self.rfile.read(ln).decode('utf-8', 'replace')\n"
        << "        if self.path == '/api/auth/login' and admin_pw in raw:\n"
        << "            body = b'{\"ok\":true}'\n"
        << "            self.send_response(200)\n"
        << "            self.send_header('Set-Cookie', 'gw_admin=offline_tok; HttpOnly; Path=/')\n"
        << "        else:\n"
        << "            body = b'{\"error\":\"unauthorized\"}'\n"
        << "            self.send_response(401)\n"
        << "        self.send_header('Content-Type', 'application/json')\n"
        << "        self.send_header('Content-Length', str(len(body)))\n"
        << "        self.end_headers()\n"
        << "        self.wfile.write(body)\n"
        << "    def do_PUT(self):\n"
        << "        ln = int(self.headers.get('Content-Length', '0'))\n"
        << "        raw = self.rfile.read(ln).decode('utf-8', 'replace')\n"
        << "        ck = self.headers.get('Cookie', '')\n"
        << "        if self.path == '/api/config' and 'gw_admin=offline_tok' in ck and '\"proxy\":\"\"' in raw:\n"
        << "            with open('" << marker_path << "', 'w') as f: f.write('cleared')\n"
        << "            body = b'{\"ok\":true}'\n"
        << "            self.send_response(200)\n"
        << "        else:\n"
        << "            body = b'{\"error\":\"bad\"}'\n"
        << "            self.send_response(401)\n"
        << "        self.send_header('Content-Type', 'application/json')\n"
        << "        self.send_header('Content-Length', str(len(body)))\n"
        << "        self.end_headers()\n"
        << "        self.wfile.write(body)\n"
        << "srv = http.server.HTTPServer((host, int(port_s)), H)\n"
        << "signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))\n"
        << "srv.serve_forever()\n";
  }
  ASSERT_EQ(::chmod(fake_bin_src.c_str(), 0755), 0);
  const std::string real_sha = compute_file_sha256_hex(fake_bin_src);
  ASSERT_EQ(real_sha.size(), 64u);

  // Pre-seed persisted sidecar state + stale proxy in config.json (sidecar is NOT running!).
  std::filesystem::create_directories(dir + "/auth");
  {
    std::ofstream st_out(dir + "/auth/config.json", std::ios::binary);
    st_out << "{\"proxy\":\"http://127.0.0.1:7890\"}";
  }
  ManagedPluginSecrets sec{};
  std::string err;
  ASSERT_TRUE(ensure_plugin_runtime_files(
      dir, free_port, "http://127.0.0.1:7890", sec, err, false));

  PluginInstallOptions opts{};
  opts.plugin_dir = dir;
  opts.local_archive_path = fake_bin_src;
  opts.expected_sha256_override = real_sha;
  opts.sidecar_port = free_port;
  opts.clear_proxy = true;

  ASSERT_TRUE(install_gemini_web_plugin(opts, err)) << err;
  EXPECT_TRUE(std::filesystem::exists(marker_path));

  // Confirm config.json proxy is cleared and temporary sidecar has already stopped.
  {
    std::ifstream cfg_in(dir + "/config.json");
    const std::string cfg_text((std::istreambuf_iterator<char>(cfg_in)),
                               std::istreambuf_iterator<char>());
    EXPECT_TRUE(cfg_text.find("\"proxy\": \"\"") != std::string::npos);
  }
  {
    const int probe_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(probe_fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(free_port);
    EXPECT_TRUE(::connect(probe_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0);
    (void)::close(probe_fd);
  }

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
