#include "audit/audit_chain.hpp"
#include "cli/agent_hosting.hpp"
#include "cli/audit_writer.hpp"
#include "cli/control_plane_ipc.hpp"
#include "cli/control_plane_store.hpp"
#include "guard_test_harness.hpp"
#include "net/gateway_server.hpp"
#include "policy/policy_loader.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <simdjson.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern char** environ;

namespace fs = std::filesystem;

namespace {

fs::path g_test_exe_path;

struct TempDirGuard {
  fs::path path;

  explicit TempDirGuard(std::string_view tag) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() /
           ("lexw_cp_" + std::string(tag) + "_" + std::to_string(::getpid()) + "_" +
            std::to_string(ts));
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }

  ~TempDirGuard() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string read_file_bytes(const fs::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

void write_file_bytes(const fs::path& p, std::string_view data) {
  fs::create_directories(p.parent_path());
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string json_escape_str(std::string_view s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        out.push_back(static_cast<char>(c));
        break;
    }
  }
  out.push_back('"');
  return out;
}

lexweir::cli::ControlPlaneStoreOptions make_test_store_options(const fs::path& dir) {
  lexweir::cli::ControlPlaneStoreOptions opts;
  opts.db_dir = (dir / "control-plane.db").string();
  opts.master_key_mode = lexweir::cli::MasterKeyMode::kInMemoryForTest;
  for (std::size_t i = 0; i < opts.test_master_key.size(); ++i) {
    opts.test_master_key[i] = static_cast<std::uint8_t>(0xA0u + i);
  }
  opts.traffic_redacted_fifo_max_bytes = 32ULL * 1024ULL * 1024ULL;
  opts.cache_default_ttl_sec = 60;
  return opts;
}

std::string sample_policy_yaml(std::uint16_t sidecar_port, std::uint16_t paid_port) {
  std::ostringstream oss;
  oss << "listen:\n"
      << "  host: 127.0.0.1\n"
      << "  port: 3425\n"
      << "  workers: 1\n"
      << "no_cross_tier_failover: true\n"
      << "upstreams:\n"
      << "  - id: local_sidecar\n"
      << "    host: 127.0.0.1\n"
      << "    port: " << sidecar_port << "\n"
      << "    tls: false\n"
      << "    base_path_prefix: /v1\n"
      << "    protocol: openai_chat\n"
      << "    tool_mode: xml_shim\n"
      << "    trust_tier: web_session_sidecar\n"
      << "    auth_mode: replace\n"
      << "  - id: paid_api\n"
      << "    host: 127.0.0.1\n"
      << "    port: " << paid_port << "\n"
      << "    tls: false\n"
      << "    base_path_prefix: /v1\n"
      << "    protocol: openai_chat\n"
      << "    tool_mode: native\n"
      << "    trust_tier: personal_paid\n"
      << "    auth_mode: passthrough\n"
      << "routes:\n"
      << "  - agent: zcode\n"
      << "    default_upstream: local_sidecar\n"
      << "  - agent: claude\n"
      << "    default_upstream: paid_api\n";
  return oss.str();
}

// Minimal loopback HTTP stub for zero-token probe verification.
class LoopbackProbeStub {
 public:
  explicit LoopbackProbeStub(std::uint16_t readyz_status = 200,
                             std::uint16_t models_status = 200)
      : readyz_status_(readyz_status), models_status_(models_status) {}

  ~LoopbackProbeStub() { stop(); }

  bool start() {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
      return false;
    }
    int opt = 1;
    (void)::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 8) != 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
    port_ = ntohs(addr.sin_port);
    {
      std::lock_guard<std::mutex> lk(mu_);
      stop_.store(false);
    }
    th_ = std::thread([this]() { run(); });
    return true;
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      stop_.store(true);
      hold_responses_ = false;
    }
    cv_.notify_all();
    if (listen_fd_ >= 0) {
      (void)::shutdown(listen_fd_, SHUT_RDWR);
    }
    if (th_.joinable()) {
      th_.join();
    }
    if (listen_fd_ >= 0) {
      (void)::close(listen_fd_);
      listen_fd_ = -1;
    }
  }

  std::uint16_t port() const noexcept { return port_; }
  void set_readyz_status(std::uint16_t st) noexcept { readyz_status_.store(st); }
  void set_response_delay_ms(int delay_ms) noexcept { response_delay_ms_.store(delay_ms); }
  void hold_responses(bool hold) {
    {
      std::lock_guard<std::mutex> lk(mu_);
      hold_responses_ = hold;
    }
    if (!hold) {
      cv_.notify_all();
    }
  }
  void release_responses() { hold_responses(false); }
  int requests_received() const noexcept { return requests_received_.load(); }
  bool wait_for_requests(int min_count, std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lk(mu_);
    return cv_.wait_for(lk, timeout, [this, min_count]() {
             return requests_received_.load() >= min_count || stop_.load();
           }) &&
           requests_received_.load() >= min_count;
  }

  std::vector<std::string> observed_targets() const {
    std::lock_guard<std::mutex> lk(mu_);
    return targets_;
  }

 private:
  void run() {
    while (!stop_.load()) {
      struct pollfd pfd {};
      pfd.fd = listen_fd_;
      pfd.events = POLLIN;
      const int pr = ::poll(&pfd, 1, 50);
      if (pr <= 0) {
        continue;
      }
      const int cfd = ::accept(listen_fd_, nullptr, nullptr);
      if (cfd < 0) {
        if (stop_.load()) {
          break;
        }
        continue;
      }
      char buf[2048]{};
      const ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
      if (n > 0) {
        std::string req(buf, static_cast<std::size_t>(n));
        const std::size_t sp1 = req.find(' ');
        const std::size_t sp2 = (sp1 != std::string::npos) ? req.find(' ', sp1 + 1) : std::string::npos;
        std::string target;
        if (sp1 != std::string::npos && sp2 != std::string::npos) {
          target = req.substr(sp1 + 1, sp2 - sp1 - 1);
        }
        {
          std::lock_guard<std::mutex> lk(mu_);
          if (!target.empty()) {
            targets_.push_back(target);
          }
          requests_received_.fetch_add(1);
        }
        cv_.notify_all();

        {
          std::unique_lock<std::mutex> lk(mu_);
          cv_.wait(lk, [this]() { return !hold_responses_ || stop_.load(); });
        }
        if (stop_.load()) {
          (void)::close(cfd);
          break;
        }

        const int delay_ms = response_delay_ms_.load();
        if (delay_ms > 0) {
          const auto delay_deadline =
              std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
          std::unique_lock<std::mutex> lk(mu_);
          while (!stop_.load() && std::chrono::steady_clock::now() < delay_deadline) {
            cv_.wait_until(lk, delay_deadline);
          }
        }
        if (stop_.load()) {
          (void)::close(cfd);
          break;
        }

        std::uint16_t code = 404;
        if (target == "/readyz") {
          code = readyz_status_.load();
        } else if (target == "/v1/models") {
          code = models_status_.load();
        }
        std::ostringstream resp;
        resp << "HTTP/1.1 " << code << " OK\r\nContent-Type: application/json\r\n"
             << "Content-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}";
        const std::string r = resp.str();
        (void)::send(cfd, r.data(), r.size(), 0);
      }
      (void)::close(cfd);
    }
  }

  int listen_fd_{-1};
  std::uint16_t port_{0};
  std::atomic<bool> stop_{false};
  std::atomic<std::uint16_t> readyz_status_{200};
  std::atomic<std::uint16_t> models_status_{200};
  std::atomic<int> response_delay_ms_{0};
  std::atomic<int> requests_received_{0};
  std::thread th_;
  mutable std::mutex mu_;
  mutable std::condition_variable cv_;
  bool hold_responses_{false};
  std::vector<std::string> targets_;
};

int run_subprocess_exit_code(const std::string& exe_path,
                             const std::vector<std::string>& args) {
  std::vector<std::string> owned;
  owned.reserve(args.size() + 1);
  owned.push_back(exe_path);
  for (const auto& a : args) {
    owned.push_back(a);
  }
  std::vector<char*> argv_exec;
  argv_exec.reserve(owned.size() + 1);
  for (auto& s : owned) {
    argv_exec.push_back(s.data());
  }
  argv_exec.push_back(nullptr);

  posix_spawn_file_actions_t actions{};
  if (posix_spawn_file_actions_init(&actions) != 0) {
    return -1;
  }
  (void)posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  (void)posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

  pid_t pid = -1;
  const int rc =
      posix_spawn(&pid, exe_path.c_str(), &actions, nullptr, argv_exec.data(), environ);
  (void)posix_spawn_file_actions_destroy(&actions);
  if (rc != 0 || pid <= 0) {
    return -1;
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (!WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

struct ChmodRestoreGuard {
  fs::path path;
  mode_t restore_mode;
  ~ChmodRestoreGuard() { (void)::chmod(path.c_str(), restore_mode); }
};

}  // namespace

TEST(ControlPlaneRocksDbAndIpc, RocksDbFourColumnFamiliesPersistAcrossRestart) {
  TempDirGuard tmp("4cf");
  const auto opts = make_test_store_options(tmp.path);

  {
    lexweir::cli::ControlPlaneStore store;
    std::string err;
    ASSERT_TRUE(store.open(opts, err)) << err;
    ASSERT_TRUE(store.is_open());

    const auto cfs = store.column_family_names();
    ASSERT_EQ(cfs.size(), 4u);
    EXPECT_EQ(cfs[0], "cf_config");
    EXPECT_EQ(cfs[1], "cf_audit_meta");
    EXPECT_EQ(cfs[2], "cf_traffic_redacted");
    EXPECT_EQ(cfs[3], "cf_cache");
    EXPECT_EQ(store.traffic_redacted_fifo_max_bytes(), 32ULL * 1024ULL * 1024ULL);
    EXPECT_EQ(store.cache_default_ttl_sec(), 60u);

    ASSERT_TRUE(store.save_active_policy("listen:\n  port: 3425\n", 7, err)) << err;
    ASSERT_TRUE(store.put_audit_meta_entry("audit:1", "{\"decision\":\"allow\"}", err)) << err;
    ASSERT_TRUE(store.put_redacted_traffic_summary("tr:1", "{\"summary\":\"__LEXW_SEC_0001_\"}", err)) << err;

    // Defense-in-depth: cf_traffic_redacted must reject raw private key plaintext.
    std::string reject_err;
    EXPECT_FALSE(store.put_redacted_traffic_summary(
        "tr:bad",
        "-----BEGIN RSA PRIVATE KEY-----\nMIIE...\n-----END RSA PRIVATE KEY-----",
        reject_err));

    ASSERT_TRUE(store.put_cache_entry("models:paid", "[\"gpt-5\"]", 30, err)) << err;

    std::string cached;
    ASSERT_TRUE(store.get_cache_entry("models:paid", cached, err));
    EXPECT_EQ(cached, "[\"gpt-5\"]");

    // Simulate far-future timestamp to prove TTL expiry rejects stale cache entries.
    const std::int64_t far_future_ms = 4102444800000LL;  // year 2100
    std::string expired;
    EXPECT_FALSE(store.get_cache_entry("models:paid", expired, err, far_future_ms));

    store.close();
  }

  // Reopen same RocksDB directory and assert 4-CF persistence across restart.
  {
    lexweir::cli::ControlPlaneStore reopened;
    std::string err;
    ASSERT_TRUE(reopened.open(opts, err)) << err;

    const auto cfs = reopened.column_family_names();
    ASSERT_EQ(cfs.size(), 4u);

    std::string yaml;
    std::uint64_t rev = 0;
    ASSERT_TRUE(reopened.load_active_policy(yaml, rev, err)) << err;
    EXPECT_EQ(rev, 7u);
    EXPECT_EQ(yaml, "listen:\n  port: 3425\n");

    std::string audit_val;
    ASSERT_TRUE(reopened.get_audit_meta_entry("audit:1", audit_val, err));
    EXPECT_EQ(audit_val, "{\"decision\":\"allow\"}");

    std::string redacted_val;
    ASSERT_TRUE(reopened.get_redacted_traffic_summary("tr:1", redacted_val, err));
    EXPECT_EQ(redacted_val, "{\"summary\":\"__LEXW_SEC_0001_\"}");

    std::string cached_val;
    ASSERT_TRUE(reopened.get_cache_entry("models:paid", cached_val, err));
    EXPECT_EQ(cached_val, "[\"gpt-5\"]");
  }

  // Also verify kLocalFileOnly creates a 0600 master.key file and decrypts across restart.
  {
    TempDirGuard key_tmp("localkey");
    lexweir::cli::ControlPlaneStoreOptions file_opts;
    file_opts.db_dir = (key_tmp.path / "db").string();
    file_opts.master_key_file = (key_tmp.path / "master.key").string();
    file_opts.master_key_mode = lexweir::cli::MasterKeyMode::kLocalFileOnly;

    std::string err;
    {
      lexweir::cli::ControlPlaneStore s1;
      ASSERT_TRUE(s1.open(file_opts, err)) << err;
      lexweir::cli::CredentialMetadata meta;
      ASSERT_TRUE(s1.put_credential("local_key_cred", "api_key", "sk-local-file-master-9999", meta, err)) << err;
      EXPECT_EQ(meta.masked_preview, "****9999");
      struct stat kst {};
      ASSERT_EQ(::lstat(file_opts.master_key_file.c_str(), &kst), 0);
      EXPECT_EQ(kst.st_mode & 0777, 0600u);
    }
    {
      lexweir::cli::ControlPlaneStore s2;
      ASSERT_TRUE(s2.open(file_opts, err)) << err;
      lexweir::cli::ScrubbedSecret dec;
      ASSERT_TRUE(s2.decrypt_credential_internal("local_key_cred", dec, err)) << err;
      EXPECT_EQ(dec.value, "sk-local-file-master-9999");
    }
  }
}

TEST(ControlPlaneRocksDbAndIpc, WriteOnlyCredentialsEncryptedAtRestAndMaskedOverIpc) {
  TempDirGuard tmp("creds");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string init_yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(init_yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ep.token_file_path = (tmp.path / "ctl.token").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  const std::string api_secret = "sk-live-CANARY-9988776655443322-SECRET7890";
  const std::string cookie_secret = "__Secure-1PSID=g.a000CANARYCOOKIE998877; OSID=tok4321";

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());

  std::string put_api_resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"put_credential\",\"id\":\"openai_main\",\"kind\":\"api_key\",\"secret\":" +
          json_escape_str(api_secret) + "}",
      put_api_resp,
      err)) << err;
  EXPECT_TRUE(put_api_resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(put_api_resp.find("****7890") != std::string::npos);
  EXPECT_TRUE(put_api_resp.find(api_secret) == std::string::npos);
  EXPECT_TRUE(put_api_resp.find("CANARY-99887766") == std::string::npos);

  std::string put_cookie_resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"put_credential\",\"id\":\"gemini_cookie\",\"kind\":\"cookie\",\"secret\":" +
          json_escape_str(cookie_secret) + "}",
      put_cookie_resp,
      err)) << err;
  EXPECT_TRUE(put_cookie_resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(put_cookie_resp.find("****4321") != std::string::npos);
  EXPECT_TRUE(put_cookie_resp.find(cookie_secret) == std::string::npos);

  std::string list_resp;
  ASSERT_TRUE(client.send_json("{\"op\":\"list_credentials\"}", list_resp, err)) << err;
  EXPECT_TRUE(list_resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(list_resp.find("****7890") != std::string::npos);
  EXPECT_TRUE(list_resp.find("****4321") != std::string::npos);
  EXPECT_TRUE(list_resp.find(api_secret) == std::string::npos);
  EXPECT_TRUE(list_resp.find(cookie_secret) == std::string::npos);
  EXPECT_TRUE(list_resp.find("CANARYCOOKIE") == std::string::npos);

  // Internal daemon decryption works cleanly with RAII scrub.
  {
    lexweir::cli::ScrubbedSecret decrypted;
    ASSERT_TRUE(store.decrypt_credential_internal("openai_main", decrypted, err)) << err;
    EXPECT_EQ(decrypted.value, api_secret);
  }

  ipc.stop();
  store.close();

  // Verify ZERO plaintext credential strings appear anywhere in RocksDB files on disk.
  std::size_t scanned_db_files = 0;
  for (const auto& entry : fs::recursive_directory_iterator(opts.db_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    ++scanned_db_files;
    const std::string raw = read_file_bytes(entry.path());
    EXPECT_TRUE(raw.find(api_secret) == std::string::npos)
        << "Plaintext API key leaked into RocksDB file: " << entry.path().string();
    EXPECT_TRUE(raw.find("CANARY-99887766") == std::string::npos)
        << "Plaintext API key fragment leaked into RocksDB file: " << entry.path().string();
    EXPECT_TRUE(raw.find("CANARYCOOKIE") == std::string::npos)
        << "Plaintext cookie leaked into RocksDB file: " << entry.path().string();
  }
  EXPECT_TRUE(scanned_db_files >= 3u);
}

TEST(ControlPlaneRocksDbAndIpc, UdsDraftValidatePublishSighupAndAuthRejection) {
  TempDirGuard tmp("ipc");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string init_yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(init_yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);
  lexweir::net::GatewayServer gateway(policy_mgr);
  ASSERT_TRUE(gateway.start_tcp_listener("127.0.0.1", 0, 1));

  const fs::path snapshot_file = tmp.path / "active_policy.yaml";
  write_file_bytes(snapshot_file, init_yaml);

  int sighup_count = 0;
  pid_t sighup_target = 0;

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr, &gateway);
  ipc.set_sighup_notifier_for_test([&](pid_t pid, std::string& /*err_out*/) {
    ++sighup_count;
    sighup_target = pid;
    return true;
  });

  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ep.token_file_path = (tmp.path / "ctl.token").string();
  ep.policy_snapshot_path = snapshot_file.string();
  ep.target_gateway_pid = ::getpid();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  // Verify 0600 permissions on UDS socket & token file.
  struct stat sock_st {};
  ASSERT_EQ(::lstat(ep.endpoint_path.c_str(), &sock_st), 0);
  EXPECT_EQ(sock_st.st_mode & 0777, 0600u);

  // 1. Missing token MUST fail closed with unauthorized.
  lexweir::cli::ControlPlaneIpcClient unauth_client(ipc.endpoint_path(), "");
  std::string resp;
  ASSERT_TRUE(unauth_client.send_json("{\"op\":\"status_query\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"unauthorized\"") != std::string::npos);

  // 2. Wrong token MUST fail closed with unauthorized.
  lexweir::cli::ControlPlaneIpcClient wrong_tok_client(
      ipc.endpoint_path(), "0000000000000000000000000000000000000000000000000000000000000000");
  ASSERT_TRUE(wrong_tok_client.send_json("{\"op\":\"status_query\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"unauthorized\"") != std::string::npos);

  // 3. Valid token + same UID succeeds on status_query.
  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"status_query\",\"include_upstreams\":true,\"include_field_permissions\":true}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"active_rev\":1") != std::string::npos);
  EXPECT_TRUE(resp.find("\"gateway_running\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"local_sidecar\"") != std::string::npos);

  // 4. Dangling default_upstream MUST fail validation & MUST NOT overwrite live snapshot!
  const std::string bad_yaml =
      "listen:\n"
      "  host: 127.0.0.1\n"
      "  port: 3425\n"
      "upstreams:\n"
      "  - id: only_real\n"
      "    host: 127.0.0.1\n"
      "    port: 4982\n"
      "    tls: false\n"
      "routes:\n"
      "  - agent: zcode\n"
      "    default_upstream: dangling_nonexistent_upstream\n";

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"publish_policy\",\"yaml_text\":" + json_escape_str(bad_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"policy_reference_error\"") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 1u);
  EXPECT_EQ(sighup_count, 0);
  EXPECT_EQ(read_file_bytes(snapshot_file), init_yaml);

  // 5. Valid draft dry-run succeeds without mutating rev.
  const std::string next_yaml = sample_policy_yaml(4990, 4991);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"validate_draft\",\"yaml_text\":" + json_escape_str(next_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 1u);

  // 6. Publish valid draft with CAS expected_rev=1 -> increments rev 1 -> 2, persists & sends SIGHUP.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"publish_policy\",\"expected_rev\":1,\"yaml_text\":" +
          json_escape_str(next_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"previous_rev\":1") != std::string::npos);
  EXPECT_TRUE(resp.find("\"published_rev\":2") != std::string::npos);
  EXPECT_TRUE(resp.find("\"sighup_sent\":true") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 2u);
  EXPECT_EQ(sighup_count, 1);
  EXPECT_EQ(sighup_target, ::getpid());
  EXPECT_EQ(read_file_bytes(snapshot_file), next_yaml);

  // 7. Optimistic CAS conflict on stale expected_rev=1 fails closed.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"publish_policy\",\"expected_rev\":1,\"yaml_text\":" +
          json_escape_str(init_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"revision_conflict\"") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 2u);

  // 8. Kill switch toggle over UDS toggles GatewayServer atomically.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"set_kill_switch\",\"active\":true,\"reason\":\"incident\"}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(gateway.is_kill_switch_active());

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"set_kill_switch\",\"active\":false,\"reason\":\"resolved\"}",
      resp,
      err)) << err;
  EXPECT_FALSE(gateway.is_kill_switch_active());

  // 9. Foreign peer UID MUST be rejected even with the valid session token!
  const uid_t foreign_uid = ::geteuid() + 1;
  ipc.set_peer_uid_resolver_for_test([foreign_uid](int /*fd*/, uid_t& uid_out) {
    uid_out = foreign_uid;
    return true;
  });
  ASSERT_TRUE(client.send_json("{\"op\":\"status_query\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"unauthorized\"") != std::string::npos);

  // 10. Reserved Windows Named Pipe transport adapter returns explicit non-crash diagnostic on POSIX.
  {
    lexweir::cli::ControlPlaneIpcServer win_ipc(store, policy_mgr);
    lexweir::cli::ControlPlaneEndpointConfig win_ep;
    win_ep.transport = lexweir::cli::ControlPlaneTransportKind::kWindowsNamedPipe;
    win_ep.endpoint_path = R"(\\.\pipe\lexweir-ctl)";
    std::string win_err;
    EXPECT_FALSE(win_ipc.start(win_ep, win_err));
    EXPECT_TRUE(win_err.find("Windows Named Pipe") != std::string::npos);
  }

  ipc.stop();
  gateway.stop();
}

TEST(ControlPlaneRocksDbAndIpc, LightweightZeroTokenUpstreamProbe) {
  TempDirGuard tmp("probe");
  LoopbackProbeStub stub(200, 200);
  ASSERT_TRUE(stub.start());

  const auto opts = make_test_store_options(tmp.path);
  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string yaml = sample_policy_yaml(stub.port(), stub.port());
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());

  // 1. Web Session sidecar probe hits GET /readyz (200).
  std::string resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"probe_upstream\",\"upstream_id\":\"local_sidecar\",\"timeout_ms\":2000}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"reachable\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"http_status\":200") != std::string::npos);

  // 2. Web Session sidecar 401 unauthorized reports reachable=false, http_status=401.
  stub.set_readyz_status(401);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"probe_upstream\",\"upstream_id\":\"local_sidecar\",\"timeout_ms\":2000}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"reachable\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"http_status\":401") != std::string::npos);

  // 3. Commercial API upstream probe hits GET /v1/models (zero inference tokens).
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"probe_upstream\",\"upstream_id\":\"paid_api\",\"timeout_ms\":2000}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"reachable\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"http_status\":200") != std::string::npos);

  // Verify zero inference endpoints (/chat/completions, /messages) were ever touched.
  const auto targets = stub.observed_targets();
  ASSERT_EQ(targets.size(), 3u);
  EXPECT_EQ(targets[0], "/readyz");
  EXPECT_EQ(targets[1], "/readyz");
  EXPECT_EQ(targets[2], "/v1/models");

  // 4. Unknown upstream fails closed with upstream_not_found.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"probe_upstream\",\"upstream_id\":\"does_not_exist\"}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"upstream_not_found\"") != std::string::npos);

  ipc.stop();
  stub.stop();
}

TEST(ControlPlaneRocksDbAndIpc, ReversibleAgentHostingDiffBackupDriftAndLosslessRestore) {
  TempDirGuard tmp("hosting");
  const fs::path fake_home = tmp.path / "home";
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ep.agent_home_dir_override = fake_home.string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());

  // Seed realistic ~/.zcode/v2/config.json and ~/.claude/settings.json inside isolated fake_home.
  const fs::path zcode_cfg = fake_home / ".zcode" / "v2" / "config.json";
  const std::string orig_zcode =
      "{\n"
      "  \"theme\": \"dark\",\n"
      "  \"model\": \"claude-sonnet-4\",\n"
      "  \"openaiBaseUrl\": \"https://api.openai.com/v1\"\n"
      "}\n";
  write_file_bytes(zcode_cfg, orig_zcode);
  const std::string orig_zcode_sha = lexweir::cli::compute_bytes_sha256_hex(orig_zcode);

  // 1. Preview diff MUST NOT modify disk.
  std::string resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_preview\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("127.0.0.1:3425/agent/zcode/v1") != std::string::npos);
  EXPECT_TRUE(resp.find("--- ") != std::string::npos);
  EXPECT_EQ(read_file_bytes(zcode_cfg), orig_zcode);

  // 2. Apply hosting -> backs up original + SHA-256 to cf_config & writes managed config.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"state\":\"managed\"") != std::string::npos);
  const std::string managed_zcode = read_file_bytes(zcode_cfg);
  EXPECT_TRUE(managed_zcode.find("http://127.0.0.1:3425/agent/zcode/v1") != std::string::npos);
  EXPECT_TRUE(managed_zcode.find("\"theme\": \"dark\"") != std::string::npos ||
              managed_zcode.find("\"theme\":\"dark\"") != std::string::npos);

  // 3. Status reports managed.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_status\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"state\":\"managed\"") != std::string::npos);

  // 4. Manual external tamper MUST trigger `drift` via SHA-256 comparison!
  write_file_bytes(zcode_cfg, managed_zcode + "\n// manual user edit\n");
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_status\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find("\"state\":\"drift\"") != std::string::npos);

  // Re-applying while drifted without force_overwrite_drift MUST fail closed.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"revision_conflict\"") != std::string::npos);

  // 5. One-click restore recovers exact original bytes & SHA-256!
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_restore\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(resp.find(orig_zcode_sha) != std::string::npos);

  const std::string restored_zcode = read_file_bytes(zcode_cfg);
  EXPECT_EQ(restored_zcode, orig_zcode);
  EXPECT_EQ(lexweir::cli::compute_bytes_sha256_hex(restored_zcode), orig_zcode_sha);

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_status\",\"agent\":\"zcode\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"state\":\"unmanaged\"") != std::string::npos);

  // 6. Also verify Claude Code (JSON env), Codex (TOML), and Gemini CLI (created from scratch -> unlinked on restore).
  const fs::path claude_cfg = fake_home / ".claude" / "settings.json";
  const std::string orig_claude = "{\"env\":{\"FOO\":\"bar\"},\"permissions\":{\"allow\":[]}}\n";
  write_file_bytes(claude_cfg, orig_claude);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"claude\"}", resp, err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":true") != std::string::npos);
  const std::string managed_claude = read_file_bytes(claude_cfg);
  EXPECT_TRUE(managed_claude.find("http://127.0.0.1:3425/agent/claude\"") != std::string::npos);
  EXPECT_TRUE(managed_claude.find("\"FOO\"") != std::string::npos);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_restore\",\"agent\":\"claude\"}", resp, err)) << err;
  EXPECT_EQ(read_file_bytes(claude_cfg), orig_claude);

  const fs::path codex_cfg = fake_home / ".codex" / "config.toml";
  const std::string orig_codex = "model = \"o3\"\nopenai_base_url = \"https://api.openai.com/v1\"\n";
  write_file_bytes(codex_cfg, orig_codex);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"codex\"}", resp, err)) << err;
  EXPECT_TRUE(read_file_bytes(codex_cfg).find("http://127.0.0.1:3425/agent/codex/v1") !=
              std::string::npos);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_restore\",\"agent\":\"codex\"}", resp, err)) << err;
  EXPECT_EQ(read_file_bytes(codex_cfg), orig_codex);

  // Gemini CLI originally did not exist -> restore cleanly unlinks it.
  const fs::path gemini_cfg = fake_home / ".gemini" / "settings.json";
  EXPECT_FALSE(fs::exists(gemini_cfg));
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"gemini\"}", resp, err)) << err;
  EXPECT_TRUE(fs::exists(gemini_cfg));
  EXPECT_TRUE(read_file_bytes(gemini_cfg).find("http://127.0.0.1:3425/agent/gemini") !=
              std::string::npos);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_restore\",\"agent\":\"gemini\"}", resp, err)) << err;
  EXPECT_FALSE(fs::exists(gemini_cfg));

  // 7. Symlink target MUST fail closed.
  const fs::path real_target = tmp.path / "real.json";
  const fs::path sym_target = tmp.path / "sym.json";
  write_file_bytes(real_target, "{}");
  fs::create_symlink(real_target, sym_target);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"agent_hosting_apply\",\"agent\":\"zcode\",\"target_path\":" +
          json_escape_str(sym_target.string()) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc, MacOsKeychainFailClosedOnNon44AndNoForceOverwrite) {
  // 1. Non-44 Keychain failures (locked=36, user-denied=128, acl/other=51) MUST fail
  //    closed and NEVER invoke add-generic-password or fall back to local master.key.
  for (int err_code : {36, 128, 51}) {
    TempDirGuard tmp("kc_non44");
    std::vector<std::string> commands;
    lexweir::cli::ControlPlaneStoreOptions opts;
    opts.db_dir = (tmp.path / "db").string();
    opts.master_key_file = (tmp.path / "master.key").string();
    opts.master_key_mode = lexweir::cli::MasterKeyMode::kSystemKeychainOrLocalFile;
    opts.keychain_executor_for_test = [&](std::string_view script) {
      commands.emplace_back(script);
      lexweir::cli::KeychainCommandResult r;
      r.launched = true;
      r.exit_code = err_code;
      return r;
    };

    lexweir::cli::ControlPlaneStore store;
    std::string err;
    EXPECT_FALSE(store.open(opts, err));
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_TRUE(commands[0].rfind("find-generic-password", 0) == 0);
    EXPECT_FALSE(fs::exists(opts.master_key_file));
  }

  // 2. Corrupt Keychain value on exit 0 MUST fail closed without overwriting.
  {
    TempDirGuard tmp("kc_corrupt");
    std::vector<std::string> commands;
    lexweir::cli::ControlPlaneStoreOptions opts;
    opts.db_dir = (tmp.path / "db").string();
    opts.master_key_mode = lexweir::cli::MasterKeyMode::kSystemKeychainOrLocalFile;
    opts.keychain_executor_for_test = [&](std::string_view script) {
      commands.emplace_back(script);
      lexweir::cli::KeychainCommandResult r;
      r.launched = true;
      r.exit_code = 0;
      r.stdout_text.value = "not-valid-hex";
      return r;
    };

    lexweir::cli::ControlPlaneStore store;
    std::string err;
    EXPECT_FALSE(store.open(opts, err));
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_TRUE(commands[0].rfind("find-generic-password", 0) == 0);
  }

  // 3. Explicit exit 44 (errSecItemNotFound) creates key WITHOUT `-U`, and subsequent
  //    reopen with exit 0 decrypts credentials stored with that key.
  {
    TempDirGuard tmp("kc_44");
    std::string stored_hex_key;
    std::vector<std::string> commands;
    lexweir::cli::ControlPlaneStoreOptions opts;
    opts.db_dir = (tmp.path / "db").string();
    opts.master_key_mode = lexweir::cli::MasterKeyMode::kSystemKeychainOrLocalFile;
    opts.keychain_executor_for_test = [&](std::string_view script) {
      commands.emplace_back(script);
      lexweir::cli::KeychainCommandResult r;
      r.launched = true;
      if (script.rfind("find-generic-password", 0) == 0) {
        if (stored_hex_key.empty()) {
          r.exit_code = 44;
        } else {
          r.exit_code = 0;
          r.stdout_text.value = stored_hex_key;
        }
        return r;
      }
      // Verify `-U` is NEVER passed to add-generic-password!
      EXPECT_TRUE(script.find(" -U ") == std::string_view::npos);
      const std::size_t wpos = script.find(" -w ");
      if (wpos != std::string_view::npos) {
        std::string_view key_sv = script.substr(wpos + 4);
        while (!key_sv.empty() && (key_sv.back() == '\n' || key_sv.back() == '\r')) {
          key_sv.remove_suffix(1);
        }
        stored_hex_key.assign(key_sv);
        r.exit_code = 0;
      } else {
        r.exit_code = 1;
      }
      return r;
    };

    {
      lexweir::cli::ControlPlaneStore s1;
      std::string err;
      ASSERT_TRUE(s1.open(opts, err)) << err;
      EXPECT_TRUE(s1.using_system_keychain());
      ASSERT_EQ(commands.size(), 2u);
      EXPECT_TRUE(commands[0].rfind("find-generic-password", 0) == 0);
      EXPECT_TRUE(commands[1].rfind("add-generic-password ", 0) == 0);
      EXPECT_TRUE(commands[1].find(" -U ") == std::string::npos);
      EXPECT_EQ(stored_hex_key.size(), 64u);

      lexweir::cli::CredentialMetadata meta;
      ASSERT_TRUE(s1.put_credential("kc_cred", "api_key", "sk-keychain-safe-7788", meta, err))
          << err;
      s1.close();
    }

    // Reopen using existing Keychain entry (exit 0): only 1 call, decrypts cleanly.
    commands.clear();
    {
      lexweir::cli::ControlPlaneStore s2;
      std::string err;
      ASSERT_TRUE(s2.open(opts, err)) << err;
      ASSERT_EQ(commands.size(), 1u);
      lexweir::cli::ScrubbedSecret dec;
      ASSERT_TRUE(s2.decrypt_credential_internal("kc_cred", dec, err)) << err;
      EXPECT_EQ(dec.value, "sk-keychain-safe-7788");
    }
  }

  // 4. Duplicate item error (exit 45) on add-generic-password MUST fail closed.
  {
    TempDirGuard tmp("kc_dup");
    lexweir::cli::ControlPlaneStoreOptions opts;
    opts.db_dir = (tmp.path / "db").string();
    opts.master_key_file = (tmp.path / "master.key").string();
    opts.master_key_mode = lexweir::cli::MasterKeyMode::kSystemKeychainOrLocalFile;
    opts.keychain_executor_for_test = [&](std::string_view script) {
      lexweir::cli::KeychainCommandResult r;
      r.launched = true;
      if (script.rfind("find-generic-password", 0) == 0) {
        r.exit_code = 44;
      } else {
        r.exit_code = 45;  // errSecDuplicateItem
      }
      return r;
    };

    lexweir::cli::ControlPlaneStore store;
    std::string err;
    EXPECT_FALSE(store.open(opts, err));
    EXPECT_FALSE(fs::exists(opts.master_key_file));
  }
}

TEST(ControlPlaneRocksDbAndIpc, PublishPolicyPersistenceFailurePreservesLiveRcuAndRollsBackStore) {
  TempDirGuard tmp("pub_fail");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string init_yaml = sample_policy_yaml(4982, 4983);
  ASSERT_TRUE(store.save_active_policy(init_yaml, 1, err)) << err;

  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(init_yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  // Scenario 1: snapshot file is a symlink -> write_atomic_0600_file fails.
  // Live RCU snapshot & rev MUST stay at rev=1, and RocksDB MUST roll back to rev=1!
  const fs::path real_target = tmp.path / "real_policy.yaml";
  const fs::path symlink_snapshot = tmp.path / "symlink_policy.yaml";
  write_file_bytes(real_target, init_yaml);
  fs::create_symlink(real_target, symlink_snapshot);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ep.policy_snapshot_path = symlink_snapshot.string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  const std::string next_yaml = sample_policy_yaml(4999, 5000);

  std::string resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"publish_policy\",\"expected_rev\":1,\"yaml_text\":" +
          json_escape_str(next_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"internal_error\"") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 1u);
  ASSERT_TRUE(policy_mgr.active() != nullptr);
  const auto* active_sidecar = policy_mgr.active()->find_upstream_by_id("local_sidecar");
  ASSERT_TRUE(active_sidecar != nullptr);
  EXPECT_EQ(active_sidecar->port, 4982u);

  // Verify RocksDB cf_config was rolled back to rev=1 / init_yaml (zero split-brain).
  std::string persisted_yaml;
  std::uint64_t persisted_rev = 0;
  std::string load_err;
  ASSERT_EQ(store.load_active_policy_status(persisted_yaml, persisted_rev, load_err),
            lexweir::cli::ActivePolicyLoadStatus::kLoaded);
  EXPECT_EQ(persisted_rev, 1u);
  EXPECT_EQ(persisted_yaml, init_yaml);

  // Scenario 2: RocksDB persistence fails (closed store) -> RCU MUST remain unchanged!
  store.close();
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"publish_policy\",\"expected_rev\":1,\"yaml_text\":" +
          json_escape_str(next_yaml) + "}",
      resp,
      err)) << err;
  EXPECT_TRUE(resp.find("\"ok\":false") != std::string::npos);
  EXPECT_TRUE(resp.find("\"error_code\":\"internal_error\"") != std::string::npos);
  EXPECT_EQ(policy_mgr.rev(), 1u);
  EXPECT_EQ(policy_mgr.active()->find_upstream_by_id("local_sidecar")->port, 4982u);

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc, LoadActivePolicyStatusAndCliValidation) {
  TempDirGuard tmp("status_cli");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  // 1. Fresh DB distinguishes NotFound (empty error) from real DB error.
  std::string yaml;
  std::uint64_t rev = 99;
  EXPECT_EQ(store.load_active_policy_status(yaml, rev, err),
            lexweir::cli::ActivePolicyLoadStatus::kNotFound);
  EXPECT_TRUE(err.empty());
  EXPECT_EQ(rev, 0u);

  // 2. Saved policy returns kLoaded.
  ASSERT_TRUE(store.save_active_policy("listen:\n  port: 3425\n", 5, err)) << err;
  EXPECT_EQ(store.load_active_policy_status(yaml, rev, err),
            lexweir::cli::ActivePolicyLoadStatus::kLoaded);
  EXPECT_EQ(rev, 5u);
  EXPECT_EQ(yaml, "listen:\n  port: 3425\n");

  // 3. Closed DB returns kError with diagnostic error_out (never misclassified as NotFound).
  store.close();
  EXPECT_EQ(store.load_active_policy_status(yaml, rev, err),
            lexweir::cli::ActivePolicyLoadStatus::kError);
  EXPECT_FALSE(err.empty());

  // 4. Default token file path resolves alongside control socket path.
  EXPECT_EQ(lexweir::cli::resolve_default_control_token_file_path("/tmp/lexw/ctl.sock"),
            "/tmp/lexw/ctl.token");

  // 5. `lexweird --gateway-pid` strictly rejects non-numeric / non-positive PIDs with exit 2.
  const fs::path lexweird_bin =
      g_test_exe_path.parent_path().parent_path().parent_path() / "lexweird";
  if (fs::exists(lexweird_bin)) {
    EXPECT_EQ(run_subprocess_exit_code(lexweird_bin.string(), {"--gateway-pid", "abc"}), 2);
    EXPECT_EQ(run_subprocess_exit_code(lexweird_bin.string(), {"--gateway-pid", "0"}), 2);
    EXPECT_EQ(run_subprocess_exit_code(lexweird_bin.string(), {"--gateway-pid", "-42"}), 2);
    EXPECT_EQ(run_subprocess_exit_code(lexweird_bin.string(), {"--gateway-pid", "123xyz"}), 2);
    EXPECT_EQ(run_subprocess_exit_code(lexweird_bin.string(), {"--gateway-pid"}), 2);
  }
}

TEST(ControlPlaneRocksDbAndIpc, AgentHostingNonObjectEnvAndRehostWriteFailureRollback) {
  TempDirGuard tmp("host_edge");
  const fs::path fake_home = tmp.path / "home";
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  lexweir::cli::AgentHostingOptions host_opts;
  host_opts.home_dir_override = fake_home.string();

  // 1. Existing `"env": null` in ~/.claude/settings.json MUST NOT emit duplicate `"env"` keys.
  const fs::path claude_cfg = fake_home / ".claude" / "settings.json";
  const std::string orig_claude_null_env =
      "{\n  \"env\": null,\n  \"permissions\": {\"allow\": [\"Read\"]}\n}\n";
  write_file_bytes(claude_cfg, orig_claude_null_env);

  const auto applied_claude = lexweir::cli::apply_agent_hosting(
      store, lexweir::policy::AgentId::kClaudeCode, "127.0.0.1", 3425, host_opts);
  ASSERT_TRUE(applied_claude.ok) << applied_claude.error_message;

  const std::string managed_claude = read_file_bytes(claude_cfg);
  std::size_t env_key_occurrences = 0;
  std::size_t search_pos = 0;
  while ((search_pos = managed_claude.find("\"env\"", search_pos)) != std::string::npos) {
    ++env_key_occurrences;
    search_pos += 5;
  }
  EXPECT_EQ(env_key_occurrences, 1u);

  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  ASSERT_EQ(parser.parse(managed_claude).get(doc), simdjson::SUCCESS);
  ASSERT_TRUE(doc.is_object());
  std::string_view anth_url;
  ASSERT_EQ(doc["env"]["ANTHROPIC_BASE_URL"].get_string().get(anth_url), simdjson::SUCCESS);
  EXPECT_EQ(anth_url, "http://127.0.0.1:3425/agent/claude");
  EXPECT_TRUE(managed_claude.find("\"permissions\"") != std::string::npos);

  // Restore still recovers exact `"env": null` original bytes.
  const auto restored_claude = lexweir::cli::restore_agent_hosting(
      store, lexweir::policy::AgentId::kClaudeCode, host_opts);
  ASSERT_TRUE(restored_claude.ok) << restored_claude.error_message;
  EXPECT_EQ(read_file_bytes(claude_cfg), orig_claude_null_env);

  // 2. Re-hosting write failure when existing_backup already exists MUST roll back cf_config
  //    to `*existing_backup` so status stays `managed` (NOT false `drift`).
  const fs::path zcode_cfg = fake_home / ".zcode" / "v2" / "config.json";
  write_file_bytes(zcode_cfg, "{\"theme\":\"dark\"}\n");

  const auto first_apply = lexweir::cli::apply_agent_hosting(
      store, lexweir::policy::AgentId::kZCode, "127.0.0.1", 3425, host_opts);
  ASSERT_TRUE(first_apply.ok) << first_apply.error_message;
  const std::string first_managed_sha = first_apply.managed_sha256;

  if (::geteuid() != 0) {
    const fs::path zcode_dir = zcode_cfg.parent_path();
    ASSERT_EQ(::chmod(zcode_dir.c_str(), 0500), 0);
    ChmodRestoreGuard restore_perm{zcode_dir, 0700};

    const auto failed_rehost = lexweir::cli::apply_agent_hosting(
        store, lexweir::policy::AgentId::kZCode, "127.0.0.1", 4444, host_opts);
    EXPECT_FALSE(failed_rehost.ok);

    const auto status_after = lexweir::cli::inspect_agent_hosting_status(
        store, lexweir::policy::AgentId::kZCode, host_opts);
    ASSERT_TRUE(status_after.ok) << status_after.error_message;
    EXPECT_EQ(status_after.state, lexweir::cli::AgentHostingState::kManaged);
    EXPECT_EQ(status_after.managed_sha256, first_managed_sha);
  }
}

TEST(ControlPlaneRocksDbAndIpc, SlowProbeDoesNotBlockUrgentKillSwitchOrStatusQuery) {
  TempDirGuard tmp("conc_probe");
  LoopbackProbeStub stub(200, 200);
  stub.hold_responses(true);
  ASSERT_TRUE(stub.start());

  const auto opts = make_test_store_options(tmp.path);
  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string yaml = sample_policy_yaml(stub.port(), stub.port());
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);
  lexweir::net::GatewayServer gateway(policy_mgr);
  ASSERT_TRUE(gateway.start_tcp_listener("127.0.0.1", 0, 1));

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr, &gateway);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  const std::string sock = ipc.endpoint_path();
  const std::string tok = ipc.session_token();

  // Launch an upstream probe held deterministically at the stub latch.
  std::string probe_resp;
  std::string probe_err;
  bool probe_ok = false;
  std::atomic<bool> probe_done{false};
  std::thread probe_thread([&]() {
    lexweir::cli::ControlPlaneIpcClient c(sock, tok, 6000);
    probe_ok = c.send_json(
        "{\"op\":\"probe_upstream\",\"upstream_id\":\"local_sidecar\",\"timeout_ms\":5000}",
        probe_resp,
        probe_err);
    probe_done.store(true, std::memory_order_release);
  });
  struct ProbeThreadCleanup {
    LoopbackProbeStub& stub;
    std::thread& th;
    ~ProbeThreadCleanup() {
      stub.release_responses();
      if (th.joinable()) {
        th.join();
      }
    }
  } probe_cleanup{stub, probe_thread};

  // Wait deterministically until the probe request is held inside the upstream stub.
  ASSERT_TRUE(stub.wait_for_requests(1, std::chrono::milliseconds(3000)));
  ASSERT_TRUE(stub.requests_received() >= 1);

  // Urgent Kill Switch & status_query MUST complete while the probe is still blocked!
  lexweir::cli::ControlPlaneIpcClient urgent_client(sock, tok, 2000);
  std::string ks_resp;
  ASSERT_TRUE(urgent_client.send_json(
      "{\"op\":\"set_kill_switch\",\"active\":true,\"reason\":\"emergency\"}",
      ks_resp,
      err)) << err;
  EXPECT_TRUE(ks_resp.find("\"ok\":true") != std::string::npos) << ks_resp;
  EXPECT_TRUE(gateway.is_kill_switch_active());

  std::string st_resp;
  ASSERT_TRUE(urgent_client.send_json("{\"op\":\"status_query\"}", st_resp, err)) << err;
  EXPECT_TRUE(st_resp.find("\"kill_switch_active\":true") != std::string::npos) << st_resp;

  // Probe must still be blocked on the stub latch prior to release.
  EXPECT_FALSE(probe_done.load(std::memory_order_acquire));

  // Release the stub latch so the probe completes immediately with HTTP 200.
  stub.release_responses();
  probe_thread.join();
  EXPECT_TRUE(probe_done.load(std::memory_order_acquire));
  EXPECT_TRUE(probe_ok) << probe_err;
  EXPECT_TRUE(probe_resp.find("\"http_status\":200") != std::string::npos) << probe_resp;

  ipc.stop();
  gateway.stop();
  stub.stop();
}

TEST(ControlPlaneRocksDbAndIpc,
     StatusQueryReturnsFullPolicyConfigWithoutSecretsForLosslessRoundTrip) {
  TempDirGuard tmp("status_full");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string rich_yaml =
      "no_cross_tier_failover: true\n"
      "audit_only: false\n"
      "listen:\n"
      "  host: \"127.0.0.1\"\n"
      "  port: 3425\n"
      "  workers: 3\n"
      "upstreams:\n"
      "  - id: \"corp_private\"\n"
      "    host: \"10.88.0.7\"\n"
      "    port: 8001\n"
      "    tls: false\n"
      "    base_path_prefix: \"/internal/v1\"\n"
      "    protocol: openai_chat\n"
      "    tool_mode: native\n"
      "    trust_tier: local_private\n"
      "    auth_mode: none\n"
      "    weight: 120\n"
      "    cooldown_sec: 15\n"
      "  - id: \"custom_web2api\"\n"
      "    plugin: \"gemini-web\"\n"
      "    host: \"127.0.0.1\"\n"
      "    port: 8888\n"
      "    tls: false\n"
      "    base_path_prefix: \"/v1\"\n"
      "    protocol: openai_chat\n"
      "    tool_mode: xml_shim\n"
      "    trust_tier: web_session_sidecar\n"
      "    auth_mode: replace\n"
      "    weight: 50\n"
      "    cooldown_sec: 30\n"
      "routes:\n"
      "  - agent: zcode\n"
      "    default_upstream: \"custom_web2api\"\n"
      "    allowed_tiers: [local_private, web_session_sidecar]\n"
      "    confidential_min_tier: local_private\n"
      "    override_model: \"gemini-2.5-pro\"\n"
      "    reasoning_override_model: \"gemini-2.5-pro-thinking\"\n"
      "    reasoning_model_suffix: \"@think=high\"\n"
      "    reasoning_effort_max: high\n"
      "  - agent: default\n"
      "    default_upstream: \"corp_private\"\n"
      "    allowed_tiers: [local_private]\n"
      "    confidential_min_tier: enterprise_zdr\n";

  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(rich_yaml, 5);
  ASSERT_TRUE(parsed.ok) << parsed.error_message;
  // Inject a secret bearer token in memory to verify status_query NEVER exposes it.
  auto policy_with_secret =
      std::make_shared<lexweir::policy::RuntimeGatewayPolicy>(*parsed.policy);
  policy_with_secret->upstreams[0].upstream_bearer_token = "sk-TOP-SECRET-NEVER-LEAK";

  lexweir::policy::RcuGatewayPolicyManager policy_mgr(policy_with_secret);
  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  std::string resp;
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"status_query\",\"include_upstreams\":true,\"include_routes\":true}",
      resp,
      err)) << err;

  // Secret token must NEVER appear in status_query output.
  EXPECT_TRUE(resp.find("sk-TOP-SECRET-NEVER-LEAK") == std::string::npos);

  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_TRUE(doc["ok"].get_bool().value());
  EXPECT_EQ(doc["listen_workers"].get_uint64().value(), 3u);

  simdjson::dom::array ups = doc["upstreams"].get_array().value();
  ASSERT_EQ(ups.size(), 2u);
  EXPECT_EQ(ups.at(0)["id"].get_string().value(), "corp_private");
  EXPECT_EQ(ups.at(0)["host"].get_string().value(), "10.88.0.7");
  EXPECT_EQ(ups.at(0)["port"].get_uint64().value(), 8001u);
  EXPECT_FALSE(ups.at(0)["tls"].get_bool().value());
  EXPECT_EQ(ups.at(0)["base_path_prefix"].get_string().value(), "/internal/v1");
  EXPECT_EQ(ups.at(0)["plugin"].get_string().value(), "");
  EXPECT_EQ(ups.at(0)["protocol"].get_string().value(), "openai_chat");
  EXPECT_EQ(ups.at(0)["tool_mode"].get_string().value(), "native");
  EXPECT_EQ(ups.at(0)["trust_tier"].get_string().value(), "local_private");
  EXPECT_EQ(ups.at(0)["auth_mode"].get_string().value(), "none");
  EXPECT_EQ(ups.at(0)["weight"].get_uint64().value(), 120u);
  EXPECT_EQ(ups.at(0)["cooldown_sec"].get_uint64().value(), 15u);

  EXPECT_EQ(ups.at(1)["id"].get_string().value(), "custom_web2api");
  EXPECT_EQ(ups.at(1)["host"].get_string().value(), "127.0.0.1");
  EXPECT_EQ(ups.at(1)["port"].get_uint64().value(), 8888u);
  EXPECT_FALSE(ups.at(1)["tls"].get_bool().value());
  EXPECT_EQ(ups.at(1)["plugin"].get_string().value(), "gemini-web");
  EXPECT_EQ(ups.at(1)["tool_mode"].get_string().value(), "xml_shim");
  EXPECT_EQ(ups.at(1)["auth_mode"].get_string().value(), "replace");

  simdjson::dom::array routes = doc["routes"].get_array().value();
  ASSERT_EQ(routes.size(), 2u);
  EXPECT_EQ(routes.at(0)["agent"].get_string().value(), "zcode");
  EXPECT_EQ(routes.at(0)["default_upstream"].get_string().value(), "custom_web2api");
  EXPECT_EQ(routes.at(0)["confidential_min_tier"].get_string().value(), "local_private");
  EXPECT_EQ(routes.at(0)["override_model"].get_string().value(), "gemini-2.5-pro");
  EXPECT_EQ(routes.at(0)["reasoning_override_model"].get_string().value(),
            "gemini-2.5-pro-thinking");
  EXPECT_EQ(routes.at(0)["reasoning_model_suffix"].get_string().value(), "@think=high");
  EXPECT_EQ(routes.at(0)["reasoning_effort_max"].get_string().value(), "high");
  simdjson::dom::array zcode_tiers = routes.at(0)["allowed_tiers"].get_array().value();
  ASSERT_EQ(zcode_tiers.size(), 2u);
  EXPECT_EQ(zcode_tiers.at(0).get_string().value(), "local_private");
  EXPECT_EQ(zcode_tiers.at(1).get_string().value(), "web_session_sidecar");

  EXPECT_EQ(routes.at(1)["agent"].get_string().value(), "default");
  EXPECT_EQ(routes.at(1)["default_upstream"].get_string().value(), "corp_private");

  // Explicitly setting include_routes=false returns empty routes[].
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"status_query\",\"include_upstreams\":true,\"include_routes\":false}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["routes"].get_array().value().size(), 0u);

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc,
     RedactedTrafficGuardRejectsPlaintextSecretsAndRawSourceFailClosed) {
  TempDirGuard tmp("redact_guard");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  // 1. Raw cf_traffic_redacted writes MUST reject PEM, sk-ant-, sk-, ghp_, AKIA,
  //    cookies, forbidden prompt JSON fields, and raw source code.
  const std::vector<std::string> hostile_payloads = {
      "{\"note\":\"-----BEGIN PRIVATE KEY-----\\nMIIE...\\n-----END PRIVATE KEY-----\"}",
      "{\"note\":\"-----BEGIN RSA PRIVATE KEY-----\\nMIIE...\\n-----END RSA PRIVATE KEY-----\"}",
      "{\"note\":\"sk-ant-api03-CANARYSECRET9988776655\"}",
      "{\"note\":\"sk-live-CANARYOPENAI1234567890\"}",
      "{\"note\":\"ghp_CANARYGITHUB1234567890\"}",
      "{\"note\":\"AKIAIOSFODNN7EXAMPLE\"}",
      "{\"note\":\"__Secure-1PSID=g.a000CANARYCOOKIE\"}",
      "{\"messages\":[{\"role\":\"user\",\"content\":\"my secret prompt\"}]}",
      "{\"note\":\"#include <iostream>\\nint main() { return 0; }\"}",
  };

  for (std::size_t i = 0; i < hostile_payloads.size(); ++i) {
    std::string reject_err;
    EXPECT_FALSE(store.put_redacted_traffic_summary(
        "bad:" + std::to_string(i), hostile_payloads[i], reject_err))
        << "Expected redaction guard rejection for payload #" << i;
    EXPECT_TRUE(reject_err.find("redaction_violation") != std::string::npos)
        << reject_err;
  }

  // 2. Structured write_traffic_trace MUST also fail closed if any field carries sk-ant- or PEM.
  {
    lexweir::policy::TrafficTraceSummary poisoned{};
    poisoned.seq = 1;
    poisoned.timestamp_unix_ms = 1767000001000LL;
    poisoned.agent = lexweir::policy::AgentId::kClaudeCode;
    poisoned.model_in = "sk-ant-api03-POISONEDMODEL9999";
    std::string reject_err;
    EXPECT_FALSE(store.write_traffic_trace(poisoned, reject_err));
    EXPECT_TRUE(reject_err.find("redaction_violation") != std::string::npos)
        << reject_err;
  }
  {
    lexweir::policy::TrafficTraceSummary poisoned_pem{};
    poisoned_pem.seq = 2;
    poisoned_pem.timestamp_unix_ms = 1767000002000LL;
    poisoned_pem.agent = lexweir::policy::AgentId::kZCode;
    poisoned_pem.reject_code = "-----BEGIN PRIVATE KEY-----";
    std::string reject_err;
    EXPECT_FALSE(store.write_traffic_trace(poisoned_pem, reject_err));
    EXPECT_TRUE(reject_err.find("redaction_violation") != std::string::npos)
        << reject_err;
  }

  // 3. Legitimate model name containing "sk-" inside a word (e.g. "deepseek-chat") MUST pass!
  {
    lexweir::policy::TrafficTraceSummary clean{};
    clean.seq = 3;
    clean.timestamp_unix_ms = 1767000003000LL;
    clean.agent = lexweir::policy::AgentId::kZCode;
    clean.upstream_id = "corp_zdr_a";
    clean.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    clean.model_in = "deepseek-chat";
    clean.model_out = "deepseek-chat";
    clean.stripped_headers = {"Authorization"};
    clean.http_status = 200;
    clean.gateway_overhead_us = 142;
    ASSERT_TRUE(store.write_traffic_trace(clean, err)) << err;
  }

  // Verify only the single clean trace exists and ZERO hostile canaries touched disk.
  lexweir::policy::TrafficListQueryRequest qreq{};
  lexweir::policy::TrafficListQueryResponse qresp{};
  ASSERT_TRUE(store.query_traffic_list(qreq, qresp, err)) << err;
  ASSERT_EQ(qresp.items.size(), 1u);
  EXPECT_EQ(qresp.items[0].seq, 3u);
  EXPECT_EQ(qresp.items[0].model_in, "deepseek-chat");

  store.close();
  for (const auto& entry : fs::recursive_directory_iterator(opts.db_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string raw = read_file_bytes(entry.path());
    EXPECT_TRUE(raw.find("CANARYSECRET9988776655") == std::string::npos);
    EXPECT_TRUE(raw.find("POISONEDMODEL9999") == std::string::npos);
    EXPECT_TRUE(raw.find("AKIAIOSFODNN7EXAMPLE") == std::string::npos);
    EXPECT_TRUE(raw.find("BEGIN PRIVATE KEY") == std::string::npos);
  }
}

TEST(ControlPlaneRocksDbAndIpc,
     QueryTrafficListAndCostMetricsFiltersPaginationAndConservedRatios) {
  TempDirGuard tmp("obs_queries");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 4);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string resp;

  // 1. status_query exposes MVP 1.2 bridge capability bitmask (superset of MVP 1.1)
  //    plus negotiated_capabilities_mask when client advertises its mask.
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"status_query\",\"client_capabilities_mask\":" +
          std::to_string(lexweir::policy::kAllMvp11CapabilitiesMask) + "}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  const std::uint64_t srv_caps = doc["supported_capabilities_mask"].get_uint64().value();
  EXPECT_EQ(srv_caps, lexweir::policy::kMvp12BridgeCapabilitiesMask);
  EXPECT_EQ(srv_caps & lexweir::policy::kAllMvp11CapabilitiesMask,
            lexweir::policy::kAllMvp11CapabilitiesMask);
  EXPECT_EQ(doc["negotiated_capabilities_mask"].get_uint64().value(),
            lexweir::policy::kAllMvp11CapabilitiesMask);
  EXPECT_EQ(doc["gateway_overhead_p99_us"].get_uint64().value(), 0u);
  EXPECT_EQ(doc["dropped_trace_count"].get_uint64().value(), 0u);

  // 2. Empty cf_traffic_redacted returns empty list & zero counts cleanly.
  ASSERT_TRUE(client.send_json("{\"op\":\"query_traffic_list\"}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_TRUE(doc["ok"].get_bool().value());
  EXPECT_EQ(doc["total_matched"].get_uint64().value(), 0u);
  EXPECT_EQ(doc["items"].get_array().value().size(), 0u);
  EXPECT_FALSE(doc["has_more"].get_bool().value());

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_cost_and_quota_metrics\",\"window\":\"24h\",\"group_by\":\"tier\"}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_TRUE(doc["ok"].get_bool().value());
  EXPECT_EQ(doc["total_requests"].get_uint64().value(), 0u);
  EXPECT_EQ(doc["total_tokens"].get_uint64().value(), 0u);
  EXPECT_EQ(doc["tier_distribution"].get_array().value().size(), 4u);

  // 3. Populate traces across 4 tiers, 3 agents, blocked/429/failover/slow/synthetic,
  //    and 24h / 7d / 30d time windows.
  const std::int64_t kNowMs = 1767200000000LL;
  const std::int64_t kHourMs = 3600LL * 1000LL;
  const std::int64_t kDayMs = 24LL * kHourMs;

  auto write_trace = [&](lexweir::policy::TrafficTraceSummary s) {
    ASSERT_TRUE(store.write_traffic_trace(s, err)) << err;
    // Verify companion cf_audit_meta entry was written in the same batch.
    std::string audit_val;
    ASSERT_TRUE(store.get_audit_meta_entry(
        lexweir::cli::format_reverse_trace_key(s.timestamp_unix_ms, s.seq),
        audit_val,
        err));
    EXPECT_TRUE(audit_val.find("\"seq\":" + std::to_string(s.seq)) !=
                std::string::npos);
  };

  // Trace 1 (20 days ago -> 30d only): local_private / codex
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 1;
    s.timestamp_unix_ms = kNowMs - 20 * kDayMs;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kCodexCli;
    s.ingress_proto = lexweir::policy::WireProto::kOpenAiResponses;
    s.egress_proto = lexweir::policy::WireProto::kOpenAiResponses;
    s.upstream_id = "local_vllm";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kLocalPrivate;
    s.http_status = 200;
    s.gateway_overhead_us = 95;
    s.ttft_ms = 120;
    s.total_ms = 600;
    s.prompt_tokens = 300;
    s.completion_tokens = 100;
    s.total_tokens = 400;
    s.system_bytes = 100;
    s.tools_bytes = 100;
    s.history_bytes = 100;
    s.current_turn_bytes = 0;
    write_trace(s);
  }

  // Trace 2 (3 days ago -> 7d & 30d, excluded from 24h): personal_paid / claude
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 2;
    s.timestamp_unix_ms = kNowMs - 3 * kDayMs;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kClaudeCode;
    s.ingress_proto = lexweir::policy::WireProto::kAnthropicMessages;
    s.egress_proto = lexweir::policy::WireProto::kAnthropicMessages;
    s.upstream_id = "paid_api";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kPersonalPaid;
    s.http_status = 200;
    s.gateway_overhead_us = 180;
    s.ttft_ms = 250;
    s.total_ms = 4200;  // Slow request
    s.prompt_tokens = 600;
    s.completion_tokens = 200;
    s.total_tokens = 800;
    s.system_bytes = 400;
    s.tools_bytes = 300;
    s.history_bytes = 200;
    s.current_turn_bytes = 100;
    write_trace(s);
  }

  // Trace 3 (2h ago): zcode -> enterprise_zdr primary returned 429
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 3;
    s.timestamp_unix_ms = kNowMs - 2 * kHourMs;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kZCode;
    s.upstream_id = "corp_zdr_a";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    s.http_status = 429;
    s.gateway_overhead_us = 110;
    s.ttft_ms = 40;
    s.total_ms = 50;
    write_trace(s);
  }

  // Trace 4 (90m ago): zcode same-tier 429 failover SUCCESS (corp_zdr_a -> corp_zdr_b)
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 4;
    s.timestamp_unix_ms = kNowMs - 90 * 60 * 1000LL;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kZCode;
    s.ingress_proto = lexweir::policy::WireProto::kOpenAiChat;
    s.egress_proto = lexweir::policy::WireProto::kOpenAiChat;
    s.tool_mode = lexweir::policy::UpstreamToolMode::kNative;
    s.effective_auth_mode = lexweir::policy::UpstreamAuthMode::kPassthrough;
    s.stripped_subpath = "/v1/chat/completions";
    s.forwarded_target = "/v1/chat/completions";
    s.upstream_id = "corp_zdr_b";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    s.failed_over = true;
    s.same_tier_failover = true;
    s.failover_from_upstream = "corp_zdr_a";
    s.http_status = 200;
    s.model_in = "gpt-4o";
    s.model_out = "corp-zdr-model";
    s.effort_in = "xhigh";
    s.effort_out = "high";
    s.gateway_overhead_us = 215;
    s.ttft_ms = 310;
    s.total_ms = 1100;
    s.prompt_tokens = 1000;
    s.completion_tokens = 500;
    s.reasoning_tokens = 120;
    s.cache_read_tokens = 250;
    s.total_tokens = 1500;
    // Equal 3-way split (1:1:1:0) stress-tests exact 100.00% conservation!
    s.system_bytes = 333;
    s.tools_bytes = 333;
    s.history_bytes = 333;
    s.current_turn_bytes = 0;
    write_trace(s);
  }

  // Trace 5 (60m ago): zcode same-tier 429 failover FAILED (502) -> 1/2 = 50.00% takeover rate
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 5;
    s.timestamp_unix_ms = kNowMs - 60 * 60 * 1000LL;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kZCode;
    s.upstream_id = "corp_zdr_b";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    s.failed_over = true;
    s.same_tier_failover = true;
    s.failover_from_upstream = "corp_zdr_a";
    s.http_status = 502;
    s.gateway_overhead_us = 130;
    write_trace(s);
  }

  // Trace 6 (30m ago): claude -> web_session_sidecar blocked confidential (PEM)
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 6;
    s.timestamp_unix_ms = kNowMs - 30 * 60 * 1000LL;
    s.policy_rev = 4;
    s.allowed = false;
    s.reject_http_status = 400;
    s.reject_code = "confidential_blocked_on_web_sidecar";
    s.agent = lexweir::policy::AgentId::kClaudeCode;
    s.ingress_proto = lexweir::policy::WireProto::kAnthropicMessages;
    s.egress_proto = lexweir::policy::WireProto::kOpenAiChat;
    s.tool_mode = lexweir::policy::UpstreamToolMode::kXmlShim;
    s.effective_auth_mode = lexweir::policy::UpstreamAuthMode::kReplace;
    s.strip_client_credentials = true;
    s.stripped_headers = {"Authorization", "x-api-key"};
    s.upstream_id = "local_sidecar";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kWebSessionSidecar;
    s.confidential_rule_kind = lexweir::policy::ConfidentialRuleKind::kPemPrivateKey;
    s.http_status = 400;
    s.gateway_overhead_us = 64;
    write_trace(s);
  }

  // Trace 7 (10m ago): claude -> web_session_sidecar allowed normal traffic (24h)
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 7;
    s.timestamp_unix_ms = kNowMs - 10 * 60 * 1000LL;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kClaudeCode;
    s.upstream_id = "local_sidecar";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kWebSessionSidecar;
    s.http_status = 200;
    s.gateway_overhead_us = 290;
    s.prompt_tokens = 300;
    s.completion_tokens = 200;
    s.total_tokens = 500;
    s.system_bytes = 500;
    s.tools_bytes = 250;
    s.history_bytes = 150;
    s.current_turn_bytes = 100;
    write_trace(s);
  }

  // Trace 8 (5m ago): synthetic self-test traffic (filtered out by hide_synthetic=true)
  {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = 8;
    s.timestamp_unix_ms = kNowMs - 5 * 60 * 1000LL;
    s.policy_rev = 4;
    s.agent = lexweir::policy::AgentId::kZCode;
    s.upstream_id = "local_sidecar";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kWebSessionSidecar;
    s.synthetic_self_test = true;
    s.http_status = 200;
    s.gateway_overhead_us = 50;
    s.prompt_tokens = 9999;
    s.completion_tokens = 1;
    s.total_tokens = 10000;
    write_trace(s);
  }

  // 4. Verify query_traffic_list filters + cursor pagination over UDS!
  // 4a. Cursor pagination across hide_synthetic=true (7 non-synthetic traces: seq 7..1)
  std::vector<std::uint64_t> paged_seqs;
  std::uint64_t cursor = 0;
  for (int page = 0; page < 10; ++page) {
    ASSERT_TRUE(client.send_json(
        "{\"op\":\"query_traffic_list\",\"hide_synthetic\":true,\"limit\":2,\"after_seq\":" +
            std::to_string(cursor) + "}",
        resp,
        err)) << err;
    ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
    EXPECT_TRUE(doc["ok"].get_bool().value());
    EXPECT_EQ(doc["total_matched"].get_uint64().value(), 7u);
    simdjson::dom::array arr = doc["items"].get_array().value();
    for (simdjson::dom::element it : arr) {
      paged_seqs.push_back(it["seq"].get_uint64().value());
    }
    const bool has_more = doc["has_more"].get_bool().value();
    cursor = doc["next_after_seq"].get_uint64().value();
    if (!has_more) {
      break;
    }
  }
  const std::vector<std::uint64_t> expected_seqs = {7, 6, 5, 4, 3, 2, 1};
  ASSERT_EQ(paged_seqs.size(), expected_seqs.size());
  for (std::size_t i = 0; i < expected_seqs.size(); ++i) {
    EXPECT_EQ(paged_seqs[i], expected_seqs[i]);
  }

  // 4b. Agent filter + status_filter=failover_429 + full RouteDecision field fidelity
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_list\",\"agent\":\"zcode\",\"status_filter\":\"failover_429\",\"hide_synthetic\":true}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["total_matched"].get_uint64().value(), 3u);  // seq 5, 4, 3
  simdjson::dom::array fo_items = doc["items"].get_array().value();
  ASSERT_EQ(fo_items.size(), 3u);
  EXPECT_EQ(fo_items.at(1)["seq"].get_uint64().value(), 4u);
  EXPECT_EQ(fo_items.at(1)["failover_from_upstream"].get_string().value(), "corp_zdr_a");
  EXPECT_EQ(fo_items.at(1)["upstream_id"].get_string().value(), "corp_zdr_b");
  EXPECT_EQ(fo_items.at(1)["model_in"].get_string().value(), "gpt-4o");
  EXPECT_EQ(fo_items.at(1)["model_out"].get_string().value(), "corp-zdr-model");
  EXPECT_EQ(fo_items.at(1)["effort_in"].get_string().value(), "xhigh");
  EXPECT_EQ(fo_items.at(1)["effort_out"].get_string().value(), "high");
  EXPECT_EQ(fo_items.at(1)["gateway_overhead_us"].get_uint64().value(), 215u);

  // 4c. Blocked & Confidential & Slow filters
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_list\",\"status_filter\":\"blocked\"}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  ASSERT_EQ(doc["items"].get_array().value().size(), 1u);
  EXPECT_EQ(doc["items"].get_array().value().at(0)["seq"].get_uint64().value(), 6u);
  EXPECT_EQ(doc["items"].get_array().value().at(0)["reject_code"].get_string().value(),
            "confidential_blocked_on_web_sidecar");

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_list\",\"status_filter\":\"confidential\"}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  ASSERT_EQ(doc["items"].get_array().value().size(), 1u);
  EXPECT_EQ(doc["items"].get_array().value().at(0)["confidential_rule_kind"].get_string().value(),
            "pem_private_key");

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_list\",\"status_filter\":\"slow\",\"slow_threshold_ms\":3000}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  ASSERT_EQ(doc["items"].get_array().value().size(), 1u);
  EXPECT_EQ(doc["items"].get_array().value().at(0)["seq"].get_uint64().value(), 2u);

  // 5. Verify query_cost_and_quota_metrics across 24h / 7d / 30d & tier / agent / upstream!
  // 5a. 24h window (hide_synthetic=true default -> traces 3,4,5,6,7 => 2000 total tokens)
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_cost_and_quota_metrics\",\"window\":\"24h\",\"group_by\":\"tier\","
      "\"hide_synthetic\":true,\"now_unix_ms_override\":" +
          std::to_string(kNowMs) + "}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_TRUE(doc["ok"].get_bool().value());
  EXPECT_EQ(doc["total_requests"].get_uint64().value(), 5u);
  EXPECT_EQ(doc["blocked_requests"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["confidential_requests"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["upstream_429_count"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["same_tier_failover_attempts"].get_uint64().value(), 2u);
  EXPECT_EQ(doc["same_tier_failover_successes"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["same_tier_failover_success_rate_bps"].get_uint64().value(), 5000u);
  EXPECT_EQ(doc["total_tokens"].get_uint64().value(), 2000u);

  // Tier distribution MUST sum to exact 10000 bps (75% enterprise_zdr + 25% web_session_sidecar).
  simdjson::dom::array tiers = doc["tier_distribution"].get_array().value();
  ASSERT_EQ(tiers.size(), 4u);
  std::uint64_t tier_bps_sum = 0;
  for (simdjson::dom::element t : tiers) {
    tier_bps_sum += t["token_share_bps"].get_uint64().value();
  }
  EXPECT_EQ(tier_bps_sum, 10000u);
  EXPECT_EQ(tiers.at(1)["token_share_bps"].get_uint64().value(), 7500u);
  EXPECT_EQ(tiers.at(3)["token_share_bps"].get_uint64().value(), 2500u);

  // Overall & per-Agent prompt composition MUST conserve exact 10000 bps (100.00%)!
  auto check_comp_conserved = [](simdjson::dom::element comp) {
    const std::uint64_t s = comp["system_pct_bps"].get_uint64().value() +
                            comp["tools_pct_bps"].get_uint64().value() +
                            comp["history_pct_bps"].get_uint64().value() +
                            comp["current_turn_pct_bps"].get_uint64().value();
    EXPECT_EQ(s, 10000u);
  };
  check_comp_conserved(doc["overall_composition"]);
  simdjson::dom::array agents_bd = doc["agent_breakdowns"].get_array().value();
  ASSERT_EQ(agents_bd.size(), 2u);  // zcode & claude
  for (simdjson::dom::element ab : agents_bd) {
    check_comp_conserved(ab["composition"]);
  }

  // 5b. 7d window includes Trace 2 (+800 tokens = 2800), 30d includes Trace 1 (+400 = 3200)!
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_cost_and_quota_metrics\",\"window\":\"7d\",\"group_by\":\"agent\","
      "\"hide_synthetic\":true,\"now_unix_ms_override\":" +
          std::to_string(kNowMs) + "}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["total_tokens"].get_uint64().value(), 2800u);
  EXPECT_EQ(doc["groups"].get_array().value().size(), 2u);

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_cost_and_quota_metrics\",\"window\":\"30d\",\"group_by\":\"upstream\","
      "\"hide_synthetic\":true,\"now_unix_ms_override\":" +
          std::to_string(kNowMs) + "}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["total_tokens"].get_uint64().value(), 3200u);
  std::uint64_t up_bps_sum = 0;
  for (simdjson::dom::element g : doc["groups"].get_array().value()) {
    up_bps_sum += g["token_share_bps"].get_uint64().value();
  }
  EXPECT_EQ(up_bps_sum, 10000u);

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc,
     QueryTrafficListCursorPaginationLosslessUnderTimestampInversion) {
  TempDirGuard tmp("ts_inv");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  // Persist out-of-order (timestamp_unix_ms, seq) pairs simulating multi-thread
  // preemption or clock skew:
  //   (seq=10, ts=5005) -> sorts 1st in <reverse_ts>:<reverse_seq>
  //   (seq=11, ts=5001) -> sorts 3rd in <reverse_ts>:<reverse_seq>
  //   (seq=12, ts=5003) -> sorts 2nd in <reverse_ts>:<reverse_seq>
  const std::array<std::pair<std::uint64_t, std::int64_t>, 3> kTraces = {{
      {10u, 5005LL},
      {11u, 5001LL},
      {12u, 5003LL},
  }};
  for (const auto& [seq, ts_ms] : kTraces) {
    lexweir::policy::TrafficTraceSummary s{};
    s.seq = seq;
    s.timestamp_unix_ms = ts_ms;
    s.policy_rev = 1;
    s.agent = lexweir::policy::AgentId::kZCode;
    s.upstream_id = "corp_zdr_a";
    s.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    s.http_status = 200;
    s.gateway_overhead_us = 120;
    ASSERT_TRUE(store.write_traffic_trace(s, err)) << err;
  }

  // 1. Direct ControlPlaneStore::query_traffic_list with limit=1 following next_after_seq
  //    MUST return exact RocksDB scan order [10, 12, 11] with zero drops and zero duplicates.
  {
    std::vector<std::uint64_t> paged_seqs;
    std::uint64_t cursor = 0;
    for (int page = 0; page < 8; ++page) {
      lexweir::policy::TrafficListQueryRequest qreq{};
      qreq.limit = 1;
      qreq.after_seq = cursor;
      lexweir::policy::TrafficListQueryResponse qresp{};
      ASSERT_TRUE(store.query_traffic_list(qreq, qresp, err)) << err;
      EXPECT_TRUE(qresp.ok);
      EXPECT_EQ(qresp.total_matched, 3u);
      ASSERT_EQ(qresp.items.size(), 1u);
      paged_seqs.push_back(qresp.items.front().seq);
      EXPECT_EQ(qresp.next_after_seq, qresp.items.back().seq);
      cursor = qresp.next_after_seq;
      if (!qresp.has_more) {
        break;
      }
    }
    const std::vector<std::uint64_t> expected = {10u, 12u, 11u};
    ASSERT_EQ(paged_seqs.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(paged_seqs[i], expected[i]) << "mismatch at index " << i;
    }

    // Querying past the terminal cursor (after_seq = 11) yields 0 items, has_more = false.
    lexweir::policy::TrafficListQueryRequest tail_req{};
    tail_req.limit = 1;
    tail_req.after_seq = 11u;
    lexweir::policy::TrafficListQueryResponse tail_resp{};
    ASSERT_TRUE(store.query_traffic_list(tail_req, tail_resp, err)) << err;
    EXPECT_TRUE(tail_resp.ok);
    EXPECT_EQ(tail_resp.total_matched, 3u);
    EXPECT_TRUE(tail_resp.items.empty());
    EXPECT_FALSE(tail_resp.has_more);

    // Fallback when after_seq is not present in cf_traffic_redacted (e.g. evicted by FIFO
    // compaction or synthetic upper-bound cursor): cleanly falls back to item.seq < after_seq.
    lexweir::policy::TrafficListQueryRequest synthetic_req{};
    synthetic_req.limit = 10;
    synthetic_req.after_seq = 13u;
    lexweir::policy::TrafficListQueryResponse synthetic_resp{};
    ASSERT_TRUE(store.query_traffic_list(synthetic_req, synthetic_resp, err)) << err;
    ASSERT_EQ(synthetic_resp.items.size(), 3u);
    EXPECT_EQ(synthetic_resp.items[0].seq, 10u);
    EXPECT_EQ(synthetic_resp.items[1].seq, 12u);
    EXPECT_EQ(synthetic_resp.items[2].seq, 11u);

    lexweir::policy::TrafficListQueryRequest evicted_tail_req{};
    evicted_tail_req.limit = 10;
    evicted_tail_req.after_seq = 9u;
    lexweir::policy::TrafficListQueryResponse evicted_tail_resp{};
    ASSERT_TRUE(store.query_traffic_list(evicted_tail_req, evicted_tail_resp, err)) << err;
    EXPECT_TRUE(evicted_tail_resp.items.empty());
    EXPECT_FALSE(evicted_tail_resp.has_more);
  }

  // 2. End-to-end UDS IPC query_traffic_list pagination with limit=1 MUST also preserve
  //    [10, 12, 11] losslessly across JSON serialization boundaries.
  const std::string yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 1);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string resp;

  std::vector<std::uint64_t> ipc_seqs;
  std::uint64_t ipc_cursor = 0;
  for (int page = 0; page < 8; ++page) {
    ASSERT_TRUE(client.send_json(
        "{\"op\":\"query_traffic_list\",\"limit\":1,\"after_seq\":" +
            std::to_string(ipc_cursor) + "}",
        resp,
        err)) << err;
    ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
    EXPECT_TRUE(doc["ok"].get_bool().value());
    EXPECT_EQ(doc["total_matched"].get_uint64().value(), 3u);
    simdjson::dom::array arr = doc["items"].get_array().value();
    ASSERT_EQ(arr.size(), 1u);
    ipc_seqs.push_back(arr.at(0)["seq"].get_uint64().value());
    const bool has_more = doc["has_more"].get_bool().value();
    ipc_cursor = doc["next_after_seq"].get_uint64().value();
    if (!has_more) {
      break;
    }
  }
  const std::vector<std::uint64_t> expected_ipc = {10u, 12u, 11u};
  ASSERT_EQ(ipc_seqs.size(), expected_ipc.size());
  for (std::size_t i = 0; i < expected_ipc.size(); ++i) {
    EXPECT_EQ(ipc_seqs[i], expected_ipc[i]);
  }

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc,
     LiveGatewayToSingleWriterRocksDbAndUdsObservabilityE2E) {
  TempDirGuard tmp("live_e2e_obs");
  const auto opts = make_test_store_options(tmp.path);

  // Two loopback stubs: stub_a returns 429, stub_b returns 200 SSE with usage.
  class CustomStub {
   public:
    explicit CustomStub(std::string raw_http_resp)
        : raw_resp_(std::move(raw_http_resp)) {}
    ~CustomStub() { stop(); }
    bool start() {
      lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
      if (lfd_ < 0) return false;
      int one = 1;
      (void)::setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(0);
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      if (::bind(lfd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
          ::listen(lfd_, 8) != 0) {
        ::close(lfd_);
        lfd_ = -1;
        return false;
      }
      socklen_t len = sizeof(addr);
      if (::getsockname(lfd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(lfd_);
        lfd_ = -1;
        return false;
      }
      port_ = ntohs(addr.sin_port);
      th_ = std::thread([this]() {
        while (!stop_.load()) {
          struct pollfd pfd {};
          pfd.fd = lfd_;
          pfd.events = POLLIN;
          if (::poll(&pfd, 1, 30) <= 0) continue;
          const int cfd = ::accept(lfd_, nullptr, nullptr);
          if (cfd < 0) continue;
          char buf[4096]{};
          (void)::recv(cfd, buf, sizeof(buf), 0);
          (void)::send(cfd, raw_resp_.data(), raw_resp_.size(), 0);
          (void)::close(cfd);
        }
      });
      return true;
    }
    void stop() {
      stop_.store(true);
      if (lfd_ >= 0) (void)::shutdown(lfd_, SHUT_RDWR);
      if (th_.joinable()) th_.join();
      if (lfd_ >= 0) {
        ::close(lfd_);
        lfd_ = -1;
      }
    }
    std::uint16_t port() const noexcept { return port_; }

   private:
    std::string raw_resp_;
    int lfd_{-1};
    std::uint16_t port_{0};
    std::atomic<bool> stop_{false};
    std::thread th_;
  };

  CustomStub stub_a(
      "HTTP/1.1 429 Too Many Requests\r\nContent-Type: application/json\r\n"
      "Retry-After: 60\r\nContent-Length: 22\r\nConnection: close\r\n\r\n"
      "{\"error\":\"rate_limit\"}");
  const std::string sse_payload =
      "data: {\"id\":\"cmpl_b\",\"choices\":[{\"delta\":{\"content\":\"done\"}}],\"usage\":{\"prompt_tokens\":900,\"completion_tokens\":100,\"total_tokens\":1000,\"completion_tokens_details\":{\"reasoning_tokens\":30}}}\n\ndata: [DONE]\n\n";
  std::ostringstream sse_resp;
  sse_resp << "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
           << "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
           << std::hex << sse_payload.size() << "\r\n"
           << sse_payload << "\r\n0\r\n\r\n";
  CustomStub stub_b(sse_resp.str());
  ASSERT_TRUE(stub_a.start());
  ASSERT_TRUE(stub_b.start());

  std::ostringstream pol_ss;
  pol_ss << "listen:\n  host: 127.0.0.1\n  port: 3425\n  workers: 2\n"
         << "no_cross_tier_failover: true\n"
         << "upstreams:\n"
         << "  - id: zdr_a\n    host: 127.0.0.1\n    port: " << stub_a.port() << "\n"
         << "    tls: false\n    base_path_prefix: /v1\n    protocol: openai_chat\n"
         << "    tool_mode: native\n    trust_tier: enterprise_zdr\n    auth_mode: passthrough\n"
         << "  - id: zdr_b\n    host: 127.0.0.1\n    port: " << stub_b.port() << "\n"
         << "    tls: false\n    base_path_prefix: /v1\n    protocol: openai_chat\n"
         << "    tool_mode: native\n    trust_tier: enterprise_zdr\n    auth_mode: passthrough\n"
         << "  - id: sidecar_web\n    host: 127.0.0.1\n    port: " << stub_b.port() << "\n"
         << "    tls: false\n    base_path_prefix: /v1\n    protocol: openai_chat\n"
         << "    tool_mode: native\n    trust_tier: web_session_sidecar\n    auth_mode: replace\n"
         << "routes:\n"
         << "  - agent: zcode\n    default_upstream: zdr_a\n"
         << "  - agent: claude\n    default_upstream: sidecar_web\n";

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(pol_ss.str(), 1);
  ASSERT_TRUE(parsed.ok) << parsed.error_message;
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);
  lexweir::net::GatewayServer gateway(policy_mgr);
  ASSERT_TRUE(gateway.start_tcp_listener("127.0.0.1", 0, 2));

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr, &gateway);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  auto send_gw_http = [&](std::string_view raw_req) -> std::string {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(gateway.bound_port());
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      ::close(fd);
      return {};
    }
    (void)::send(fd, raw_req.data(), raw_req.size(), 0);
    std::string out;
    char buf[4096]{};
    for (;;) {
      const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
  };

  const std::string zcode_body =
      R"({"model":"corp-gpt","stream":true,"tools":[{"type":"function","function":{"name":"ls"}}],"messages":[{"role":"system","content":"sys prompt"},{"role":"user","content":"turn 1"},{"role":"user","content":"RAW_PROMPT_CANARY_NEVER_PERSIST"}]})";
  const std::string zcode_req =
      "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
      "Host: 127.0.0.1:" + std::to_string(gateway.bound_port()) + "\r\n"
      "Authorization: Bearer sk-ant-LIVE-CANARY-99887766\r\n"
      "Content-Type: application/json\r\nConnection: close\r\n"
      "Content-Length: " + std::to_string(zcode_body.size()) + "\r\n\r\n" + zcode_body;

  // Request 1 -> zdr_a returns 429 and enters cooldown.
  const std::string r1 = send_gw_http(zcode_req);
  EXPECT_TRUE(r1.find("429") != std::string::npos) << r1;

  // Request 2 -> automatic same-tier failover zdr_a -> zdr_b returns 200 SSE with usage!
  const std::string r2 = send_gw_http(zcode_req);
  EXPECT_TRUE(r2.find("200 OK") != std::string::npos) << r2;

  // Request 3 -> confidential blocked on web_session_sidecar (400).
  const std::string claude_body =
      R"({"model":"claude-3-7","messages":[{"role":"user","content":"// @confidential\nSECRET_FORMULA_CANARY"}]})";
  const std::string claude_req =
      "POST /agent/claude/v1/messages HTTP/1.1\r\n"
      "Host: 127.0.0.1:" + std::to_string(gateway.bound_port()) + "\r\n"
      "x-api-key: sk-ant-LIVE-CANARY-99887766\r\n"
      "Content-Type: application/json\r\nConnection: close\r\n"
      "Content-Length: " + std::to_string(claude_body.size()) + "\r\n\r\n" + claude_body;
  const std::string r3 = send_gw_http(claude_req);
  EXPECT_TRUE(r3.find("400 Bad Request") != std::string::npos) << r3;

  // Query live observability via UDS IPC (automatically flushes single writer!).
  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string resp;

  ASSERT_TRUE(client.send_json("{\"op\":\"query_traffic_list\"}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["total_matched"].get_uint64().value(), 3u);
  EXPECT_EQ(doc["dropped_trace_count"].get_uint64().value(), 0u);

  // Verify zero plaintext secret or prompt canary in IPC response!
  EXPECT_TRUE(resp.find("sk-ant-LIVE-CANARY-99887766") == std::string::npos);
  EXPECT_TRUE(resp.find("RAW_PROMPT_CANARY_NEVER_PERSIST") == std::string::npos);
  EXPECT_TRUE(resp.find("SECRET_FORMULA_CANARY") == std::string::npos);

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_cost_and_quota_metrics\",\"window\":\"24h\",\"group_by\":\"tier\"}",
      resp,
      err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_EQ(doc["total_requests"].get_uint64().value(), 3u);
  EXPECT_EQ(doc["blocked_requests"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["upstream_429_count"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["same_tier_failover_attempts"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["same_tier_failover_successes"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["same_tier_failover_success_rate_bps"].get_uint64().value(), 10000u);
  EXPECT_EQ(doc["total_prompt_tokens"].get_uint64().value(), 900u);
  EXPECT_EQ(doc["total_completion_tokens"].get_uint64().value(), 100u);
  EXPECT_EQ(doc["total_reasoning_tokens"].get_uint64().value(), 30u);
  EXPECT_EQ(doc["total_tokens"].get_uint64().value(), 1000u);

  const auto comp = doc["overall_composition"];
  EXPECT_EQ(comp["system_pct_bps"].get_uint64().value() +
                comp["tools_pct_bps"].get_uint64().value() +
                comp["history_pct_bps"].get_uint64().value() +
                comp["current_turn_pct_bps"].get_uint64().value(),
            10000u);

  ipc.stop();
  gateway.stop();
  stub_a.stop();
  stub_b.stop();
  store.close();

  // Scan ALL RocksDB files on disk -> ZERO plaintext API key or prompt canaries!
  for (const auto& entry : fs::recursive_directory_iterator(opts.db_dir)) {
    if (!entry.is_regular_file()) continue;
    const std::string raw = read_file_bytes(entry.path());
    EXPECT_TRUE(raw.find("sk-ant-LIVE-CANARY-99887766") == std::string::npos)
        << "Leaked API key in RocksDB file: " << entry.path().string();
    EXPECT_TRUE(raw.find("RAW_PROMPT_CANARY_NEVER_PERSIST") == std::string::npos)
        << "Leaked raw prompt in RocksDB file: " << entry.path().string();
    EXPECT_TRUE(raw.find("SECRET_FORMULA_CANARY") == std::string::npos)
        << "Leaked confidential source in RocksDB file: " << entry.path().string();
  }
}

TEST(ControlPlaneRocksDbAndIpc, AuditWriterIndexesCfAuditMetaConsistentlyAndVerifiesWithL2) {
  TempDirGuard tmp("audit_cf");
  const auto store_opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(store_opts, err)) << err;

  // Defense-in-depth: cf_audit_meta rejects raw PEM private keys and multiline payloads.
  EXPECT_FALSE(store.put_audit_meta_entry(
      "chain:00000000000000000001",
      "{\"leak\":\"-----BEGIN RSA PRIVATE KEY-----abc\"}",
      err));
  EXPECT_FALSE(store.put_audit_meta_entry(
      "chain:00000000000000000001",
      "{\"line1\":1}\n{\"line2\":2}",
      err));

  const fs::path audit_jsonl = tmp.path / "audit.jsonl";
  std::array<std::uint8_t, 32> audit_key{};
  for (std::size_t i = 0; i < audit_key.size(); ++i) {
    audit_key[i] = static_cast<std::uint8_t>(0x60u + i);
  }

  {
    lexweir::cli::AuditLogWriterOptions wopts;
    wopts.audit_jsonl_path = audit_jsonl.string();
    wopts.key_mode = lexweir::cli::AuditKeyMode::kInMemoryForTest;
    wopts.test_audit_key = audit_key;
    wopts.index_sink = [&](std::string_view key,
                           std::string_view canonical_json,
                           std::string& sink_err) {
      return store.put_audit_meta_entry(key, canonical_json, sink_err);
    };

    lexweir::cli::AuditLogWriter writer;
    ASSERT_TRUE(writer.start(wopts, err)) << err;

    for (std::uint64_t i = 1; i <= 15; ++i) {
      lexweir::audit::AuditDecisionRecord rec{};
      rec.timestamp_unix_ms = 1767300000000ULL + i * 25ULL;
      rec.gateway_overhead_us = 110 + i;
      rec.policy_rev = 9;
      rec.secrets_vaulted_count = static_cast<std::uint32_t>(i % 2);
      rec.tokens_saved_estimate = static_cast<std::uint32_t>(i * 15);
      rec.http_status = 200;
      rec.routed_tier = static_cast<std::uint8_t>(i % 4);
      lexweir::audit::copy_audit_fixed_string(rec.agent, "zcode");
      lexweir::audit::copy_audit_fixed_string(rec.decision, "allow");
      lexweir::audit::copy_audit_fixed_string(rec.upstream_id, "corp_zdr");
      lexweir::audit::copy_audit_fixed_string(
          rec.request_sha256_hex,
          lexweir::audit::sha256_hex("cp-audit-" + std::to_string(i)));
      ASSERT_TRUE(writer.enqueue(rec));
    }

    ASSERT_TRUE(writer.flush());
    EXPECT_EQ(writer.written_count(), 15u);
    EXPECT_EQ(writer.index_error_count(), 0u);
    EXPECT_EQ(writer.last_chain_seq(), 15u);
    writer.stop();
  }

  // Verify RocksDB cf_audit_meta matches audit.jsonl byte-for-byte and passes L2 verify_audit_chain.
  std::vector<std::string> db_entries;
  ASSERT_TRUE(store.list_audit_chain_entries(1, 100, db_entries, err)) << err;
  ASSERT_EQ(db_entries.size(), 15u);

  const std::string file_bytes = read_file_bytes(audit_jsonl);
  std::string rebuilt_from_db;
  for (const auto& line : db_entries) {
    rebuilt_from_db.append(line);
    rebuilt_from_db.push_back('\n');
  }
  EXPECT_EQ(rebuilt_from_db, file_bytes);

  const auto l2_db_res = lexweir::audit::verify_audit_chain_entries(db_entries, audit_key);
  ASSERT_TRUE(l2_db_res.chain_intact) << l2_db_res.failure_reason;
  EXPECT_EQ(l2_db_res.verified_records, 15u);
  EXPECT_EQ(l2_db_res.first_chain_seq, 1u);
  EXPECT_EQ(l2_db_res.last_chain_seq, 15u);

  // Verify direct lookup by 20-digit zero-padded key and tip recovery across restart.
  std::string entry7;
  ASSERT_TRUE(store.get_audit_meta_entry("chain:00000000000000000007", entry7, err)) << err;
  EXPECT_EQ(entry7, db_entries[6]);

  store.close();

  lexweir::cli::ControlPlaneStore reopened;
  ASSERT_TRUE(reopened.open(store_opts, err)) << err;
  std::uint64_t tip_seq = 0;
  std::string tip_hmac;
  bool tip_found = false;
  ASSERT_TRUE(reopened.load_latest_audit_chain_tip(tip_seq, tip_hmac, tip_found, err)) << err;
  EXPECT_TRUE(tip_found);
  EXPECT_EQ(tip_seq, 15u);
  EXPECT_EQ(tip_hmac, l2_db_res.last_entry_hmac_hex);

  std::string entry15_via_api;
  ASSERT_TRUE(reopened.get_audit_chain_entry(15, entry15_via_api, err)) << err;
  EXPECT_EQ(entry15_via_api, db_entries[14]);
  reopened.close();
}

TEST(ControlPlaneRocksDbAndIpc,
     Mvp12CapabilityNegotiationGracefullyDegradesUnsupportedOps9To19) {
  TempDirGuard tmp("mvp12_cap_neg");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const std::string yaml = sample_policy_yaml(4982, 4983);
  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(yaml, 2);
  ASSERT_TRUE(parsed.ok);
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string resp;

  // 1. Default MVP 1.2 bridge server returns kUnsupportedCapability cleanly for Op 10..19.
  const std::vector<lexweir::policy::ControlPlaneOp> deferred_ops = {
      lexweir::policy::ControlPlaneOp::kRunSandboxXRay,
      lexweir::policy::ControlPlaneOp::kQueryAuditChain,
      lexweir::policy::ControlPlaneOp::kVerifyAuditChain,
      lexweir::policy::ControlPlaneOp::kExportComplianceBundle,
      lexweir::policy::ControlPlaneOp::kSimulatePolicyBlastRadius,
      lexweir::policy::ControlPlaneOp::kQueryFleetDriftStatus,
      lexweir::policy::ControlPlaneOp::kSendReconcileInvite,
      lexweir::policy::ControlPlaneOp::kRespondReconcileInvite,
      lexweir::policy::ControlPlaneOp::kExportSanitizedReproBundle,
      lexweir::policy::ControlPlaneOp::kReplaySanitizedReproBundle,
  };
  for (const auto op : deferred_ops) {
    const std::string op_name(lexweir::policy::control_plane_op_label(op));
    ASSERT_TRUE(client.send_json("{\"op\":\"" + op_name + "\"}", resp, err)) << err;
    ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
    EXPECT_FALSE(doc["ok"].get_bool().value());
    EXPECT_EQ(doc["error_code"].get_string().value(), "unsupported_capability") << resp;
    EXPECT_EQ(doc["op"].get_string().value(), op_name);
    EXPECT_EQ(doc["supported_capabilities_mask"].get_uint64().value(),
              lexweir::policy::kMvp12BridgeCapabilitiesMask);
    EXPECT_EQ(doc["required_capability_bit"].get_uint64().value(),
              lexweir::policy::required_capability_for_op(op));
  }

  // 2. Simulate legacy MVP 1.1 server: Op 9 degrades cleanly to kUnsupportedCapability
  //    while MVP 1.1 Op 7 (query_traffic_list) continues functioning normally.
  ipc.set_supported_capabilities_mask_for_test(
      lexweir::policy::kAllMvp11CapabilitiesMask);
  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_xray_detail\",\"seq\":1}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_FALSE(doc["ok"].get_bool().value());
  EXPECT_EQ(doc["error_code"].get_string().value(), "unsupported_capability");

  ASSERT_TRUE(client.send_json("{\"op\":\"query_traffic_list\"}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  EXPECT_TRUE(doc["ok"].get_bool().value());

  ipc.stop();
}

TEST(ControlPlaneRocksDbAndIpc,
     Mvp12ZeroPlaintextGuardReturnsPlaintextLeakBlockedOnMaskedPreviewAndRawBodies) {
  TempDirGuard tmp("mvp12_zero_pt");
  const auto opts = make_test_store_options(tmp.path);

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  // 1. Poisoning VaultSlotSummary::masked_preview with Canary API Key or PEM ->
  //    MUST fail closed with ControlPlaneErrorCode::kPlaintextLeakBlocked (12).
  {
    lexweir::policy::TrafficTraceSummary poisoned{};
    poisoned.seq = 1;
    poisoned.timestamp_unix_ms = 1767310001000LL;
    poisoned.agent = lexweir::policy::AgentId::kZCode;
    poisoned.upstream_id = "corp_zdr";
    lexweir::policy::VaultSlotSummary bad_slot{};
    bad_slot.slot_id = "__LEXW_SEC_0001_";
    bad_slot.detector_kind = lexweir::policy::VaultDetectorKind::kProviderApiKey;
    bad_slot.masked_preview = "sk-live-CANARYLEAKMASK99887766";
    bad_slot.original_byte_len = 30;
    bad_slot.occurrences = 1;
    poisoned.vault_slots.push_back(bad_slot);

    std::string reason;
    EXPECT_EQ(lexweir::cli::validate_vault_slot_summary(bad_slot, reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked);
    EXPECT_EQ(store.write_traffic_trace_checked(poisoned, reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked)
        << reason;
    EXPECT_TRUE(reason.find("plaintext_leak_blocked") != std::string::npos) << reason;
  }

  {
    lexweir::policy::TrafficTraceSummary poisoned_pem{};
    poisoned_pem.seq = 2;
    poisoned_pem.timestamp_unix_ms = 1767310002000LL;
    poisoned_pem.agent = lexweir::policy::AgentId::kClaudeCode;
    lexweir::policy::VaultSlotSummary bad_pem_slot{};
    bad_pem_slot.slot_id = "__LEXW_SEC_0002_";
    bad_pem_slot.detector_kind = lexweir::policy::VaultDetectorKind::kPemPrivateKey;
    bad_pem_slot.masked_preview = "-----BEGIN RSA PRIVATE KEY-----";
    bad_pem_slot.original_byte_len = 64;
    bad_pem_slot.occurrences = 1;
    poisoned_pem.vault_slots.push_back(bad_pem_slot);

    std::string reason;
    EXPECT_EQ(store.write_traffic_trace_checked(poisoned_pem, reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked)
        << reason;
  }

  // Short secret (<=8B) exposing tail characters in masked_preview MUST be rejected.
  {
    lexweir::policy::TrafficTraceSummary short_leak{};
    short_leak.seq = 3;
    short_leak.timestamp_unix_ms = 1767310003000LL;
    short_leak.agent = lexweir::policy::AgentId::kZCode;
    lexweir::policy::VaultSlotSummary bad_short{};
    bad_short.slot_id = "__LEXW_SEC_0003_";
    bad_short.masked_preview = "****5678";
    bad_short.original_byte_len = 8;
    bad_short.occurrences = 1;
    short_leak.vault_slots.push_back(bad_short);

    std::string reason;
    EXPECT_EQ(store.write_traffic_trace_checked(short_leak, reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked)
        << reason;
  }

  // 2. Direct cf_traffic_redacted & cf_audit_meta writes with Canary keys, PEM,
  //    JWT, ConnURI password, invalid masked_preview, forbidden plaintext key, or
  //    oversized single raw body (>1024B) MUST return kPlaintextLeakBlocked.
  const std::string oversized_val(1200, 'A');
  const std::vector<std::string> hostile_records = {
      "{\"masked_preview\":\"sk-live-CANARYDIRECT1234567890\"}",
      "{\"masked_preview\":\"-----BEGIN OPENSSH PRIVATE KEY-----\"}",
      "{\"masked_preview\":\"****\\n12\"}",
      "{\"note\":\"ghp_CANARYGITHUBTOKEN1234567890\"}",
      "{\"note\":\"AKIAIOSFODNN7EXAMPLE\"}",
      "{\"note\":\"eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.CANARYSIG123456\"}",
      "{\"note\":\"postgres://admin:CANARYDBPASS99@10.0.0.5:5432/prod\"}",
      "{\"plaintext\":\"should_never_be_allowed\"}",
      "{\"note\":\"" + oversized_val + "\"}",
      "{\"note\":\"line1\\nline2\\nline3\\nline4\"}",
  };
  for (std::size_t i = 0; i < hostile_records.size(); ++i) {
    std::string reason;
    EXPECT_EQ(store.put_redacted_traffic_summary_checked(
                  "hostile:" + std::to_string(i), hostile_records[i], reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked)
        << "Expected kPlaintextLeakBlocked on cf_traffic_redacted payload #" << i;
    EXPECT_EQ(store.put_audit_meta_entry_checked(
                  "hostile_audit:" + std::to_string(i), hostile_records[i], reason),
              lexweir::policy::ControlPlaneErrorCode::kPlaintextLeakBlocked)
        << "Expected kPlaintextLeakBlocked on cf_audit_meta payload #" << i;
  }

  // 3. Valid redacted trace with strict VaultSlotSummary MUST succeed and survive disk scan.
  {
    lexweir::policy::TrafficTraceSummary clean{};
    clean.seq = 10;
    clean.timestamp_unix_ms = 1767310010000LL;
    clean.policy_rev = 2;
    clean.agent = lexweir::policy::AgentId::kZCode;
    clean.upstream_id = "corp_zdr";
    clean.trust_tier = lexweir::policy::UpstreamTrustTier::kEnterpriseZdr;
    clean.http_status = 200;
    clean.vault_slots.push_back(lexweir::policy::VaultSlotSummary{
        "__LEXW_SEC_0001_",
        lexweir::policy::VaultDetectorKind::kProviderApiKey,
        lexweir::policy::VaultCharsetClass::kMixed,
        4.31,
        "****7766",
        38,
        2,
    });
    clean.vault_slots.push_back(lexweir::policy::VaultSlotSummary{
        "__LEXW_SEC_0002_",
        lexweir::policy::VaultDetectorKind::kGenericAssignment,
        lexweir::policy::VaultCharsetClass::kHex,
        3.12,
        "****",
        8,
        1,
    });
    clean.wipe_receipt.wiped = true;
    clean.wipe_receipt.slots_wiped = 2;
    clean.wipe_receipt.plaintext_bytes_wiped = 46;
    clean.wipe_receipt.arena_inline_bytes_wiped = 16384;
    std::string ok_err;
    EXPECT_EQ(store.write_traffic_trace_checked(clean, ok_err),
              lexweir::policy::ControlPlaneErrorCode::kOk)
        << ok_err;
  }

  store.close();
  for (const auto& entry : fs::recursive_directory_iterator(opts.db_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string raw = read_file_bytes(entry.path());
    EXPECT_TRUE(raw.find("CANARYLEAKMASK99887766") == std::string::npos);
    EXPECT_TRUE(raw.find("CANARYDIRECT1234567890") == std::string::npos);
    EXPECT_TRUE(raw.find("CANARYGITHUBTOKEN") == std::string::npos);
    EXPECT_TRUE(raw.find("CANARYDBPASS99") == std::string::npos);
    EXPECT_TRUE(raw.find("BEGIN RSA PRIVATE KEY") == std::string::npos);
    EXPECT_TRUE(raw.find("BEGIN OPENSSH PRIVATE KEY") == std::string::npos);
  }
}

TEST(ControlPlaneRocksDbAndIpc,
     L3SpscToL4SingleWriterPersistsMvp12XRaySummariesLosslesslyWithZeroPlaintext) {
  TempDirGuard tmp("l3_spsc_l4");
  const auto opts = make_test_store_options(tmp.path);

  static constexpr std::string_view kApiCanary =
      "sk-live-E2ECANARY998877665544332211";
  static constexpr std::string_view kDbPassCanary =
      "DbCanaryPass887766554433";

  // Loopback upstream stub verifying it NEVER receives plaintext secrets and echoing
  // placeholders back over OpenAI SSE across both delta.content and tool_calls channels.
  class RedactionEchoStub {
   public:
    ~RedactionEchoStub() { stop(); }
    bool start() {
      lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
      if (lfd_ < 0) return false;
      int one = 1;
      (void)::setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(0);
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      if (::bind(lfd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
          ::listen(lfd_, 8) != 0) {
        ::close(lfd_);
        lfd_ = -1;
        return false;
      }
      socklen_t len = sizeof(addr);
      if (::getsockname(lfd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(lfd_);
        lfd_ = -1;
        return false;
      }
      port_ = ntohs(addr.sin_port);
      th_ = std::thread([this]() {
        while (!stop_.load()) {
          struct pollfd pfd {};
          pfd.fd = lfd_;
          pfd.events = POLLIN;
          if (::poll(&pfd, 1, 30) <= 0) continue;
          const int cfd = ::accept(lfd_, nullptr, nullptr);
          if (cfd < 0) continue;
          std::string raw_req;
          char buf[4096]{};
          for (;;) {
            struct pollfd rpfd {};
            rpfd.fd = cfd;
            rpfd.events = POLLIN;
            if (::poll(&rpfd, 1, 80) <= 0) break;
            const ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw_req.append(buf, static_cast<std::size_t>(n));
            const std::size_t hdr_end = raw_req.find("\r\n\r\n");
            if (hdr_end != std::string::npos) {
              const std::size_t cl_pos = raw_req.find("Content-Length:");
              if (cl_pos != std::string::npos && cl_pos < hdr_end) {
                const std::size_t cl = static_cast<std::size_t>(
                    std::strtoull(raw_req.c_str() + cl_pos + 15, nullptr, 10));
                if (raw_req.size() >= hdr_end + 4 + cl) {
                  break;
                }
              }
            }
          }
          {
            std::lock_guard<std::mutex> lk(mu_);
            last_request_ = raw_req;
          }
          const std::string sse =
              "data: {\"id\":\"cmpl_spsc\",\"object\":\"chat.completion.chunk\",\"model\":\"corp-gpt\","
              "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Restored __LEXW_SEC_0001_ and __LEXW_SEC_0002_\"},\"finish_reason\":null}]}\n\n"
              "data: {\"id\":\"cmpl_spsc\",\"object\":\"chat.completion.chunk\",\"model\":\"corp-gpt\","
              "\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"{\\\"k\\\":\\\"__LEXW_SEC_0001_\\\"}\"}}]},\"finish_reason\":null}]}\n\n"
              "data: [DONE]\n\n";
          std::ostringstream resp;
          resp << "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
               << "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
               << std::hex << sse.size() << "\r\n"
               << sse << "\r\n0\r\n\r\n";
          const std::string out = resp.str();
          (void)::send(cfd, out.data(), out.size(), 0);
          (void)::close(cfd);
        }
      });
      return true;
    }
    void stop() {
      stop_.store(true);
      if (lfd_ >= 0) (void)::shutdown(lfd_, SHUT_RDWR);
      if (th_.joinable()) th_.join();
      if (lfd_ >= 0) {
        ::close(lfd_);
        lfd_ = -1;
      }
    }
    std::uint16_t port() const noexcept { return port_; }
    std::string last_request() const {
      std::lock_guard<std::mutex> lk(mu_);
      return last_request_;
    }

   private:
    int lfd_{-1};
    std::uint16_t port_{0};
    std::atomic<bool> stop_{false};
    std::thread th_;
    mutable std::mutex mu_;
    std::string last_request_;
  };

  RedactionEchoStub upstream_stub;
  ASSERT_TRUE(upstream_stub.start());

  std::ostringstream pol_ss;
  pol_ss << "listen:\n  host: 127.0.0.1\n  port: 3425\n  workers: 2\n"
         << "no_cross_tier_failover: true\n"
         << "upstreams:\n"
         << "  - id: paid_openai\n    host: 127.0.0.1\n    port: " << upstream_stub.port() << "\n"
         << "    tls: false\n    base_path_prefix: /v1\n    protocol: openai_chat\n"
         << "    tool_mode: native\n    trust_tier: personal_paid\n    auth_mode: passthrough\n"
         << "routes:\n"
         << "  - agent: zcode\n    default_upstream: paid_openai\n";

  lexweir::cli::ControlPlaneStore store;
  std::string err;
  ASSERT_TRUE(store.open(opts, err)) << err;

  const auto parsed = lexweir::policy::parse_gateway_policy_yaml(pol_ss.str(), 5);
  ASSERT_TRUE(parsed.ok) << parsed.error_message;
  lexweir::policy::RcuGatewayPolicyManager policy_mgr(parsed.policy);

  lexweir::net::GatewayServer gateway(policy_mgr);
  gateway.set_redaction_bridge_config(
      lexweir::net::RedactionBridgeConfig{.enable_secret_vault = true,
                                          .enable_log_compactor = true,
                                          .enable_ast_folding = false});
  ASSERT_TRUE(gateway.start_tcp_listener("127.0.0.1", 0, 2));
  EXPECT_EQ(gateway.spsc_worker_ring_count(), 2u);

  lexweir::cli::ControlPlaneIpcServer ipc(store, policy_mgr, &gateway);
  lexweir::cli::ControlPlaneEndpointConfig ep;
  ep.endpoint_path = (tmp.path / "ctl.sock").string();
  ASSERT_TRUE(ipc.start(ep, err)) << err;

  // Send live HTTP request carrying >4KB log + API key + Postgres URI password.
  std::string big_log = "[INFO] Build start\n";
  for (int i = 0; i < 120; ++i) {
    big_log.append("[INFO] Compiling module_");
    big_log.append(std::to_string(i));
    big_log.append(" with standard c++20 flags -O2 -Wall -Wextra\n");
  }
  big_log.append("error: link failed\nKEY=");
  big_log.append(kApiCanary);
  big_log.append(" URI=postgres://svc:");
  big_log.append(kDbPassCanary);
  big_log.append("@10.0.0.8:5432/db\n");

  std::string escaped;
  escaped.reserve(big_log.size() + 256);
  for (char ch : big_log) {
    if (ch == '\n') {
      escaped.append("\\n");
    } else if (ch == '"') {
      escaped.append("\\\"");
    } else {
      escaped.push_back(ch);
    }
  }
  const std::string body =
      std::string(R"({"model":"corp-gpt","stream":true,"messages":[{"role":"user","content":")") +
      escaped + R"("}]})";
  const std::string raw_req =
      "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
      "Host: 127.0.0.1:" + std::to_string(gateway.bound_port()) + "\r\n"
      "Content-Type: application/json\r\nConnection: close\r\n"
      "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;

  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_TRUE(fd >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(gateway.bound_port());
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
  (void)::send(fd, raw_req.data(), raw_req.size(), 0);
  std::string client_resp;
  char rbuf[4096]{};
  for (;;) {
    const ssize_t n = ::recv(fd, rbuf, sizeof(rbuf), 0);
    if (n <= 0) break;
    client_resp.append(rbuf, static_cast<std::size_t>(n));
  }
  ::close(fd);

  EXPECT_TRUE(client_resp.find("200 OK") != std::string::npos);
  EXPECT_TRUE(client_resp.find(kApiCanary) != std::string::npos) << client_resp;
  EXPECT_TRUE(client_resp.find(kDbPassCanary) != std::string::npos) << client_resp;

  // Upstream MUST NOT have seen either plaintext canary!
  const std::string up_req = upstream_stub.last_request();
  EXPECT_TRUE(up_req.find(kApiCanary) == std::string::npos);
  EXPECT_TRUE(up_req.find(kDbPassCanary) == std::string::npos);
  EXPECT_TRUE(up_req.find("__LEXW_SEC_0001_") != std::string::npos);

  // Also inject a 4-channel summary directly via wait-free SPSC path to verify all 4
  // HoldBackRestorerStats counters round-trip losslessly into cf_traffic_redacted.
  {
    lexweir::net::RedactedTraceEvent spsc_ev{};
    spsc_ev.policy_rev = 5;
    spsc_ev.agent = lexweir::policy::AgentId::kClaudeCode;
    spsc_ev.http_status = 200;
    std::memcpy(spsc_ev.upstream_id.data(), "paid_openai", 11);
    lexweir::pipeline::SecretSlotSummary s0{};
    std::memcpy(s0.slot_id.data(), "__LEXW_SEC_0001_", 16);
    s0.detector_kind = lexweir::pipeline::SecretDetectorKind::kProviderApiKey;
    s0.charset_class = lexweir::pipeline::CharsetClass::kMixed;
    s0.shannon_entropy = 4.55;
    std::memcpy(s0.masked_preview.data(), "****2211", 8);
    s0.masked_preview_len = 8;
    s0.original_byte_len = 35;
    s0.occurrences = 4;
    const std::array<lexweir::pipeline::SecretSlotSummary, 1> slots = {s0};
    lexweir::pipeline::RestorerChannelTelemetry tel{};
    tel.total_restored = 10;
    tel.per_channel_restored = {1, 2, 3, 4};
    tel.unknown_placeholders_passthrough = 1;
    tel.holdback_flushes = 3;
    tel.max_hold_bytes_observed = 15;
    lexweir::pipeline::SecretWipeReceipt wr{};
    wr.wiped = true;
    wr.slots_wiped = 1;
    wr.plaintext_bytes_wiped = 35;
    wr.arena_inline_bytes_wiped = lexweir::core::SessionArena::kInlineBytes;
    wr.spillover_blocks_wiped = 0;
    lexweir::pipeline::ContextSlimmingReport sr{};
    sr.tokens_before_estimate = 2000;
    sr.tokens_after_estimate = 1100;
    sr.tokens_saved_log_compactor = 700;
    sr.tokens_saved_ast_folding = 200;
    sr.log_lines_compacted = 88;
    sr.ast_functions_folded = 3;
    sr.log_compactor_applied = true;
    sr.ast_folding_applied = true;
    lexweir::net::populate_trace_redaction_summary_zero_heap(
        spsc_ev, slots, tel, wr, sr, 1767320000000LL);
    ASSERT_TRUE(gateway.emit_spsc_trace_event(spsc_ev));
  }

  // Query via Op 9 (query_traffic_xray_detail) over UDS (auto-flushes SPSC -> L4 single writer).
  lexweir::cli::ControlPlaneIpcClient client(ipc.endpoint_path(), ipc.session_token());
  simdjson::dom::parser parser;
  simdjson::dom::element doc;
  std::string resp;

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_xray_detail\",\"seq\":1}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  ASSERT_TRUE(doc["ok"].get_bool().value()) << resp;
  EXPECT_EQ(doc["summary"]["seq"].get_uint64().value(), 1u);
  EXPECT_EQ(doc["summary"]["vault_slots"].get_array().value().size(), 2u);
  EXPECT_EQ(doc["summary"]["restorer_stats"]["total_restored"].get_uint64().value(), 3u);
  EXPECT_EQ(
      doc["summary"]["restorer_stats"]["openai_delta_content_restored"].get_uint64().value(),
      2u);
  EXPECT_EQ(
      doc["summary"]["restorer_stats"]["openai_function_arguments_restored"].get_uint64().value(),
      1u);
  EXPECT_TRUE(doc["summary"]["wipe_receipt"]["wiped"].get_bool().value());
  EXPECT_EQ(doc["summary"]["wipe_receipt"]["slots_wiped"].get_uint64().value(), 2u);
  EXPECT_EQ(doc["summary"]["wipe_receipt"]["arena_inline_bytes_wiped"].get_uint64().value(),
            lexweir::core::SessionArena::kInlineBytes);
  EXPECT_TRUE(doc["summary"]["slimming_summary"]["log_compactor_applied"].get_bool().value());
  EXPECT_TRUE(
      doc["summary"]["slimming_summary"]["tokens_saved_log_compactor"].get_uint64().value() > 0u);
  // Zero plaintext canary in Op 9 IPC response!
  EXPECT_TRUE(resp.find(kApiCanary) == std::string::npos);
  EXPECT_TRUE(resp.find(kDbPassCanary) == std::string::npos);

  ASSERT_TRUE(client.send_json(
      "{\"op\":\"query_traffic_xray_detail\",\"seq\":2}", resp, err)) << err;
  ASSERT_EQ(parser.parse(resp).get(doc), simdjson::SUCCESS) << resp;
  ASSERT_TRUE(doc["ok"].get_bool().value()) << resp;
  EXPECT_EQ(doc["summary"]["vault_slots"].get_array().value().at(0)["masked_preview"]
                .get_string()
                .value(),
            "****2211");
  EXPECT_EQ(
      doc["summary"]["restorer_stats"]["anthropic_text_delta_restored"].get_uint64().value(),
      1u);
  EXPECT_EQ(doc["summary"]["restorer_stats"]["anthropic_input_json_delta_restored"]
                .get_uint64()
                .value(),
            2u);
  EXPECT_EQ(
      doc["summary"]["restorer_stats"]["openai_delta_content_restored"].get_uint64().value(),
      3u);
  EXPECT_EQ(
      doc["summary"]["restorer_stats"]["openai_function_arguments_restored"].get_uint64().value(),
      4u);
  EXPECT_EQ(doc["summary"]["slimming_summary"]["tokens_saved_ast_folding"].get_uint64().value(),
            200u);
  EXPECT_EQ(doc["summary"]["slimming_summary"]["ast_functions_folded"].get_uint64().value(), 3u);
  EXPECT_EQ(ipc.blocked_plaintext_write_count(), 0u);

  ipc.stop();
  gateway.stop();
  upstream_stub.stop();
  store.close();

  // Scan ALL RocksDB files on disk -> ZERO plaintext secret canaries!
  for (const auto& entry : fs::recursive_directory_iterator(opts.db_dir)) {
    if (!entry.is_regular_file()) continue;
    const std::string raw = read_file_bytes(entry.path());
    EXPECT_TRUE(raw.find(kApiCanary) == std::string::npos)
        << "Leaked API key canary in RocksDB file: " << entry.path().string();
    EXPECT_TRUE(raw.find(kDbPassCanary) == std::string::npos)
        << "Leaked DB password canary in RocksDB file: " << entry.path().string();
  }
}

int main(int argc, char** argv) {
  if (argc > 0 && argv[0] != nullptr) {
    std::error_code ec;
    g_test_exe_path = fs::weakly_canonical(fs::path(argv[0]), ec);
    if (ec) {
      g_test_exe_path = fs::path(argv[0]);
    }
  }
  return lexweir::guards::harness::run_all_tests();
}
