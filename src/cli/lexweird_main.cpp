#include "cli/lexweird_main.hpp"

#include "cli/control_plane_ipc.hpp"
#include "cli/control_plane_store.hpp"
#include "cli/plugin_manager.hpp"
#include "net/gateway_server.hpp"
#include "policy/policy_loader.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

namespace lexweir::cli {
namespace {

volatile sig_atomic_t g_lexweird_stop = 0;
volatile sig_atomic_t g_lexweird_hup = 0;

void handle_lexweird_stop(int /*sig*/) noexcept { g_lexweird_stop = 1; }
void handle_lexweird_hup(int /*sig*/) noexcept { g_lexweird_hup = 1; }

[[nodiscard]] bool read_file_text(const std::string& path, std::string& out) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }
  std::ostringstream oss;
  oss << ifs.rdbuf();
  out = oss.str();
  return true;
}

[[nodiscard]] bool parse_port_u16(std::string_view sv, std::uint16_t& out) noexcept {
  std::uint32_t v = 0;
  auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || v == 0 || v > 65535u) {
    return false;
  }
  out = static_cast<std::uint16_t>(v);
  return true;
}

[[nodiscard]] bool parse_positive_pid(std::string_view sv, pid_t& out) noexcept {
  if (sv.empty()) {
    return false;
  }
  std::int64_t v = 0;
  auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || v <= 0 ||
      v > static_cast<std::int64_t>(std::numeric_limits<pid_t>::max())) {
    return false;
  }
  out = static_cast<pid_t>(v);
  return true;
}

}  // namespace

int run_lexweird_main(int argc, char** argv) {
  (void)std::signal(SIGPIPE, SIG_IGN);

  std::string config_path;
  std::string db_dir;
  std::string sock_path;
  std::string token_file;
  std::string snapshot_path;
  std::uint16_t port_override = 0;
  std::uint16_t sidecar_port = 4982;
  pid_t external_gateway_pid = 0;
  bool audit_only = false;
  bool no_gateway = false;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--version" || arg == "version") {
      std::puts("lexweird 0.1.0 (Personal Control Plane: RocksDB 4-CF + UDS IPC)");
      return 0;
    }
    if (arg == "-h" || arg == "--help") {
      std::puts(
          "Usage:\n"
          "  lexweird [-c <policy.yaml>] [--port <p>] [--control-sock <path>] "
          "[--control-db <dir>] [--token-file <path>] [--policy-snapshot <path>] "
          "[--gateway-pid <pid>] [--no-gateway] [--audit-only]\n"
          "  lexweird --version");
      return 0;
    }
    if (arg == "-c" || arg == "--config") {
      if (i + 1 >= argc) {
        std::fputs("[lexweird] Error: --config requires a file path\n", stderr);
        return 2;
      }
      config_path = argv[++i];
    } else if (arg == "--port") {
      if (i + 1 >= argc || !parse_port_u16(argv[++i], port_override)) {
        std::fputs("[lexweird] Error: invalid --port (must be 1..65535)\n", stderr);
        return 2;
      }
    } else if (arg == "--control-sock") {
      if (i + 1 >= argc) {
        std::fputs("[lexweird] Error: --control-sock requires a path\n", stderr);
        return 2;
      }
      sock_path = argv[++i];
    } else if (arg == "--control-db") {
      if (i + 1 >= argc) {
        std::fputs("[lexweird] Error: --control-db requires a directory path\n", stderr);
        return 2;
      }
      db_dir = argv[++i];
    } else if (arg == "--token-file") {
      if (i + 1 >= argc) {
        std::fputs("[lexweird] Error: --token-file requires a path\n", stderr);
        return 2;
      }
      token_file = argv[++i];
    } else if (arg == "--policy-snapshot") {
      if (i + 1 >= argc) {
        std::fputs("[lexweird] Error: --policy-snapshot requires a path\n", stderr);
        return 2;
      }
      snapshot_path = argv[++i];
    } else if (arg == "--gateway-pid") {
      if (i + 1 >= argc || !parse_positive_pid(argv[++i], external_gateway_pid)) {
        std::fputs("[lexweird] Error: invalid --gateway-pid (must be a positive integer)\n",
                   stderr);
        return 2;
      }
    } else if (arg == "--audit-only") {
      audit_only = true;
    } else if (arg == "--no-gateway") {
      no_gateway = true;
    }
  }

  const std::string data_dir = resolve_lexweir_data_dir();
  if (db_dir.empty()) {
    db_dir = (std::filesystem::path(data_dir) / "control-plane.db").string();
  }
  if (sock_path.empty()) {
    sock_path = (std::filesystem::path(data_dir) / "ctl.sock").string();
  }
  if (token_file.empty()) {
    token_file = resolve_default_control_token_file_path(sock_path);
  }
  if (snapshot_path.empty() && !config_path.empty()) {
    snapshot_path = config_path;
  }

  ControlPlaneStoreOptions store_opts;
  store_opts.db_dir = db_dir;
  store_opts.master_key_mode = MasterKeyMode::kSystemKeychainOrLocalFile;

  ControlPlaneStore store;
  std::string err;
  if (!store.open(store_opts, err)) {
    std::fprintf(stderr, "[lexweird] Error opening RocksDB 4-CF store: %s\n", err.c_str());
    return 1;
  }

  std::string yaml_content;
  std::uint64_t initial_rev = 1;
  if (!config_path.empty()) {
    if (!read_file_text(config_path, yaml_content)) {
      std::fprintf(stderr, "[lexweird] Error: cannot open policy file '%s'\n",
                   config_path.c_str());
      return 1;
    }
  } else {
    std::string stored_yaml;
    std::uint64_t stored_rev = 0;
    std::string load_err;
    const ActivePolicyLoadStatus load_status =
        store.load_active_policy_status(stored_yaml, stored_rev, load_err);
    if (load_status == ActivePolicyLoadStatus::kError) {
      std::fprintf(stderr,
                   "[lexweird] Error reading persisted policy from RocksDB: %s\n",
                   load_err.c_str());
      return 1;
    }
    if (load_status == ActivePolicyLoadStatus::kLoaded && !stored_yaml.empty()) {
      yaml_content = std::move(stored_yaml);
      initial_rev = stored_rev > 0 ? stored_rev : 1;
    } else {
      yaml_content = make_default_gemini_web_policy_yaml(
          "127.0.0.1", sidecar_port, port_override == 0 ? 3425 : port_override, true);
    }
  }

  const auto loaded = policy::parse_gateway_policy_yaml(yaml_content, initial_rev);
  if (!loaded.ok) {
    std::fprintf(stderr,
                 "[lexweird] Policy parse error at line %zu: %s\n",
                 loaded.error_line,
                 loaded.error_message.c_str());
    return 1;
  }

  const std::string plugin_dir = resolve_gemini_web_plugin_dir();
  auto mutable_initial =
      std::make_shared<policy::RuntimeGatewayPolicy>(*loaded.policy);
  if (audit_only) {
    mutable_initial->audit_only = true;
  }

  std::string plugin_err;
  if (!bind_managed_plugin_tokens_to_policy(
          plugin_dir, sidecar_port, *mutable_initial, plugin_err)) {
    std::fprintf(stderr, "[lexweird] Plugin policy error: %s\n", plugin_err.c_str());
    return 1;
  }

  policy::RcuGatewayPolicyManager policy_mgr(mutable_initial);
  std::unique_ptr<net::GatewayServer> gateway;
  ManagedSidecarSupervisor sidecar_sup;

  if (!no_gateway) {
    if (!sidecar_sup.start_for_policy(*mutable_initial, plugin_dir, true, plugin_err)) {
      std::fprintf(stderr, "[lexweird] Managed plugin startup warning: %s\n",
                   plugin_err.c_str());
    }
    gateway = std::make_unique<net::GatewayServer>(policy_mgr);
    const std::uint16_t listen_port =
        (port_override != 0) ? port_override : mutable_initial->listen_port;
    if (!gateway->start_tcp_listener(
            mutable_initial->listen_host, listen_port, mutable_initial->workers)) {
      std::fprintf(stderr,
                   "[lexweird] Error: failed binding gateway on %s:%u\n",
                   mutable_initial->listen_host.c_str(),
                   static_cast<unsigned>(listen_port));
      return 1;
    }
  }

  const auto binder = [&](policy::RuntimeGatewayPolicy& next_pol, std::string& err_out) {
    if (audit_only) {
      next_pol.audit_only = true;
    }
    return bind_managed_plugin_tokens_to_policy(
        plugin_dir, sidecar_port, next_pol, err_out);
  };

  ControlPlaneIpcServer ipc(store, policy_mgr, gateway.get(), binder);
  ControlPlaneEndpointConfig ep;
  ep.transport = ControlPlaneTransportKind::kUnixDomainSocket;
  ep.endpoint_path = sock_path;
  ep.token_file_path = token_file;
  ep.policy_snapshot_path = snapshot_path;
  ep.target_gateway_pid = external_gateway_pid;

  if (!ipc.start(ep, err)) {
    std::fprintf(stderr, "[lexweird] Error starting UDS IPC server: %s\n", err.c_str());
    if (gateway) {
      gateway->stop();
    }
    sidecar_sup.stop();
    return 1;
  }

  struct sigaction sa_stop {};
  sa_stop.sa_handler = &handle_lexweird_stop;
  sigemptyset(&sa_stop.sa_mask);
  (void)::sigaction(SIGINT, &sa_stop, nullptr);
  (void)::sigaction(SIGTERM, &sa_stop, nullptr);

  struct sigaction sa_hup {};
  sa_hup.sa_handler = &handle_lexweird_hup;
  sigemptyset(&sa_hup.sa_mask);
  (void)::sigaction(SIGHUP, &sa_hup, nullptr);

  std::fprintf(stderr,
               "[lexweird] control-plane online (uds=%s, db=%s, rev=%llu)\n",
               ipc.endpoint_path().c_str(),
               store.db_path().c_str(),
               static_cast<unsigned long long>(policy_mgr.rev()));

  while (!g_lexweird_stop) {
    if (!no_gateway) {
      sidecar_sup.check_and_heal();
    }
    if (g_lexweird_hup) {
      g_lexweird_hup = 0;
      if (!snapshot_path.empty()) {
        std::string next_yaml;
        if (read_file_text(snapshot_path, next_yaml)) {
          const auto rel = policy_mgr.reload_from_yaml(next_yaml, binder);
          if (rel.ok) {
            std::string save_err;
            (void)store.save_active_policy(next_yaml, rel.policy->rev(), save_err);
          }
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  ipc.stop();
  if (gateway) {
    gateway->stop();
  }
  sidecar_sup.stop();
  store.close();
  return 0;
}

}  // namespace lexweir::cli

#if defined(LEXWEIR_BUILD_LEXWEIRD_MAIN)
int main(int argc, char** argv) {
  return lexweir::cli::run_lexweird_main(argc, argv);
}
#endif
