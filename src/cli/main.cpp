#include "cli/audit_writer.hpp"
#include "cli/plugin_manager.hpp"
#include "cli/wrap_command.hpp"
#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
#include "cli/control_plane_ipc.hpp"
#include "cli/control_plane_store.hpp"
#endif
#include "net/gateway_server.hpp"
#include "net/upstream_tier.hpp"
#include "policy/policy_loader.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

volatile sig_atomic_t g_stop_daemon = 0;
volatile sig_atomic_t g_reload_policy = 0;

void handle_daemon_stop_signal(int /*sig*/) noexcept { g_stop_daemon = 1; }
void handle_daemon_sighup(int /*sig*/) noexcept { g_reload_policy = 1; }

[[nodiscard]] bool read_file_to_string(const std::string& path, std::string& out) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }
  std::ostringstream oss;
  oss << ifs.rdbuf();
  out = oss.str();
  return true;
}

[[nodiscard]] bool parse_port_checked(std::string_view sv,
                                      bool allow_zero,
                                      std::uint16_t& port_out) noexcept {
  std::uint32_t val = 0;
  auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || val > 65535u) {
    return false;
  }
  if (!allow_zero && val == 0u) {
    return false;
  }
  port_out = static_cast<std::uint16_t>(val);
  return true;
}

[[nodiscard]] bool parse_host_port(std::string_view spec,
                                   std::string& host_out,
                                   std::uint16_t& port_out) {
  if (spec.empty()) {
    return false;
  }
  if (spec.front() == '[') {
    const std::size_t close_b = spec.find(']');
    if (close_b == std::string_view::npos) {
      return false;
    }
    host_out.assign(spec.substr(1, close_b - 1));
    if (close_b + 1 < spec.size() && spec[close_b + 1] == ':') {
      return parse_port_checked(spec.substr(close_b + 2), false, port_out);
    }
    return true;
  }
  const std::size_t colon = spec.rfind(':');
  if (colon != std::string_view::npos) {
    host_out.assign(spec.substr(0, colon));
    return !host_out.empty() &&
           parse_port_checked(spec.substr(colon + 1), false, port_out);
  }
  host_out.assign(spec);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  (void)std::signal(SIGPIPE, SIG_IGN);

  if (argc >= 2 && (std::string_view(argv[1]) == "--version" ||
                    std::string_view(argv[1]) == "version")) {
    std::puts("lexweir 0.1.0 (C++20 Shared-Nothing Multi-Agent Data-Plane)");
    return 0;
  }

  // ---------------------------------------------------------------------------
  // Mode 0: `lexweir plugin <install|login|status> ...`
  // ---------------------------------------------------------------------------
  if (argc >= 2 && std::string_view(argv[1]) == "plugin") {
    return lexweir::cli::run_plugin_cli_command(argc, argv);
  }

  // ---------------------------------------------------------------------------
  // Mode 0.5: `lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]`
  // ---------------------------------------------------------------------------
  if (argc >= 2 && std::string_view(argv[1]) == "audit-verify") {
    return lexweir::cli::run_audit_verify_cli_command(argc, argv);
  }

  // ---------------------------------------------------------------------------
  // Mode 1: `lexweir serve [-c <policy.yaml>] [--port <p>] [--sidecar <h:p>] [--audit-only]`
  // ---------------------------------------------------------------------------
  if (argc >= 2 && std::string_view(argv[1]) == "serve") {
    std::string config_path;
    std::uint16_t port_override = 0;
    std::string sidecar_host = "127.0.0.1";
    std::uint16_t sidecar_port = 4982;
    bool explicit_external_sidecar = false;
    bool cli_audit_only = false;
    bool enable_control_plane = false;
    std::string control_sock_path;
    std::string control_db_dir;
    std::string control_token_file;

    for (int i = 2; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if ((arg == "-c" || arg == "--config") && i + 1 < argc) {
        config_path = argv[++i];
      } else if (arg == "--port" && i + 1 < argc) {
        if (!parse_port_checked(argv[++i], false, port_override)) {
          std::fputs("[lexweir serve] Error: invalid --port (must be 1..65535)\n", stderr);
          return 2;
        }
      } else if (arg == "--sidecar" && i + 1 < argc) {
        if (!parse_host_port(argv[++i], sidecar_host, sidecar_port)) {
          std::fputs("[lexweir serve] Error: invalid --sidecar <host:port>\n", stderr);
          return 2;
        }
        explicit_external_sidecar = true;
      } else if (arg == "--audit-only") {
        cli_audit_only = true;
      } else if (arg == "--control-plane") {
        enable_control_plane = true;
      } else if (arg == "--control-sock" && i + 1 < argc) {
        control_sock_path = argv[++i];
      } else if (arg == "--control-db" && i + 1 < argc) {
        control_db_dir = argv[++i];
      } else if (arg == "--token-file" && i + 1 < argc) {
        control_token_file = argv[++i];
      }
    }

#if !defined(LEXWEIR_ENABLE_CONTROL_PLANE)
    if (enable_control_plane) {
      std::fputs(
          "[lexweir serve] Error: --control-plane requires building with "
          "-DLEXWEIR_ENABLE_CONTROL_PLANE=ON (RocksDB).\n",
          stderr);
      return 2;
    }
#endif

#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
    std::unique_ptr<lexweir::cli::ControlPlaneStore> cp_store;
    if (enable_control_plane) {
      const std::string data_dir = lexweir::cli::resolve_lexweir_data_dir();
      if (control_db_dir.empty()) {
        control_db_dir = (std::filesystem::path(data_dir) / "control-plane.db").string();
      }
      if (control_sock_path.empty()) {
        control_sock_path = lexweir::cli::resolve_default_control_socket_path();
      }
      if (control_token_file.empty()) {
        control_token_file =
            lexweir::cli::resolve_default_control_token_file_path(control_sock_path);
      }
      cp_store = std::make_unique<lexweir::cli::ControlPlaneStore>();
      lexweir::cli::ControlPlaneStoreOptions cp_opts;
      cp_opts.db_dir = control_db_dir;
      cp_opts.master_key_mode = lexweir::cli::MasterKeyMode::kSystemKeychainOrLocalFile;
      std::string cp_err;
      if (!cp_store->open(cp_opts, cp_err)) {
        std::fprintf(stderr, "[lexweir serve] Control-plane RocksDB error: %s\n",
                     cp_err.c_str());
        return 1;
      }
    }
#endif

    std::string yaml_content;
    std::uint64_t initial_rev = 1;
    if (!config_path.empty()) {
      if (!read_file_to_string(config_path, yaml_content)) {
        std::fprintf(stderr, "[lexweir serve] Error: cannot open policy file '%s'\n",
                     config_path.c_str());
        return 1;
      }
    } else {
      bool loaded_from_store = false;
#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
      if (enable_control_plane && cp_store) {
        std::string stored_yaml;
        std::uint64_t stored_rev = 0;
        std::string load_err;
        const auto load_status =
            cp_store->load_active_policy_status(stored_yaml, stored_rev, load_err);
        if (load_status == lexweir::cli::ActivePolicyLoadStatus::kError) {
          std::fprintf(stderr,
                       "[lexweir serve] Error reading persisted policy from RocksDB: %s\n",
                       load_err.c_str());
          return 1;
        }
        if (load_status == lexweir::cli::ActivePolicyLoadStatus::kLoaded &&
            !stored_yaml.empty()) {
          yaml_content = std::move(stored_yaml);
          initial_rev = stored_rev > 0 ? stored_rev : 1;
          loaded_from_store = true;
        }
      }
#endif
      if (!loaded_from_store) {
        yaml_content = lexweir::cli::make_default_gemini_web_policy_yaml(
            sidecar_host,
            sidecar_port,
            port_override == 0 ? 3425 : port_override,
            !explicit_external_sidecar);
      }
    }

    const auto loaded = lexweir::policy::parse_gateway_policy_yaml(yaml_content, initial_rev);
    if (!loaded.ok) {
      std::fprintf(stderr,
                   "[lexweir serve] Policy parse error at line %zu: %s\n",
                   loaded.error_line,
                   loaded.error_message.c_str());
      return 1;
    }

    const std::string plugin_dir = lexweir::cli::resolve_gemini_web_plugin_dir();
    auto mutable_initial =
        std::make_shared<lexweir::policy::RuntimeGatewayPolicy>(*loaded.policy);
    if (cli_audit_only) {
      mutable_initial->audit_only = true;
    }
    std::string plugin_err;
    if (!lexweir::cli::bind_managed_plugin_tokens_to_policy(
            plugin_dir, sidecar_port, *mutable_initial, plugin_err)) {
      std::fprintf(stderr, "[lexweir serve] Plugin policy error: %s\n",
                   plugin_err.c_str());
      return 1;
    }

    lexweir::cli::ManagedSidecarSupervisor sidecar_sup;
    if (!sidecar_sup.start_for_policy(*mutable_initial, plugin_dir, true, plugin_err)) {
      std::fprintf(stderr, "[lexweir serve] Managed plugin startup failed: %s\n",
                   plugin_err.c_str());
      return 1;
    }

    lexweir::policy::RcuGatewayPolicyManager policy_mgr(mutable_initial);
    lexweir::net::GatewayServer server(policy_mgr);

    const std::uint16_t listen_port =
        (port_override != 0) ? port_override : mutable_initial->listen_port;

    if (!server.start_tcp_listener(
            mutable_initial->listen_host, listen_port, mutable_initial->workers)) {
      std::fprintf(stderr,
                   "[lexweir serve] Error: failed to bind %s:%u\n",
                   mutable_initial->listen_host.c_str(),
                   static_cast<unsigned>(listen_port));
      return 1;
    }

    struct sigaction sa_stop {};
    sa_stop.sa_handler = &handle_daemon_stop_signal;
    sigemptyset(&sa_stop.sa_mask);
    (void)::sigaction(SIGINT, &sa_stop, nullptr);
    (void)::sigaction(SIGTERM, &sa_stop, nullptr);

    struct sigaction sa_hup {};
    sa_hup.sa_handler = &handle_daemon_sighup;
    sigemptyset(&sa_hup.sa_mask);
    (void)::sigaction(SIGHUP, &sa_hup, nullptr);

    std::fprintf(
        stderr,
        "[lexweir serve] listening on %s:%u (workers=%u, generation=%llu)\n"
        "  ZCode base URL:       %s:%u/agent/zcode/v1\n"
        "  Claude Code base URL: %s:%u/agent/claude\n",
        mutable_initial->listen_host.c_str(),
        static_cast<unsigned>(server.bound_port()),
        mutable_initial->workers,
        static_cast<unsigned long long>(mutable_initial->generation),
        mutable_initial->listen_host.c_str(),
        static_cast<unsigned>(server.bound_port()),
        mutable_initial->listen_host.c_str(),
        static_cast<unsigned>(server.bound_port()));

    const auto binder = [&](lexweir::policy::RuntimeGatewayPolicy& next_pol,
                            std::string& err_out) {
      if (cli_audit_only) {
        next_pol.audit_only = true;
      }
      return lexweir::cli::bind_managed_plugin_tokens_to_policy(
          plugin_dir, sidecar_port, next_pol, err_out);
    };

#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
    std::unique_ptr<lexweir::cli::ControlPlaneIpcServer> cp_ipc;
    if (enable_control_plane && cp_store) {
      std::string cp_err;
      cp_ipc = std::make_unique<lexweir::cli::ControlPlaneIpcServer>(
          *cp_store, policy_mgr, &server, binder);
      lexweir::cli::ControlPlaneEndpointConfig cp_ep;
      cp_ep.endpoint_path = control_sock_path;
      cp_ep.token_file_path = control_token_file;
      cp_ep.policy_snapshot_path = config_path;
      if (!cp_ipc->start(cp_ep, cp_err)) {
        std::fprintf(stderr, "[lexweir serve] Control-plane UDS error: %s\n",
                     cp_err.c_str());
        cp_store->close();
        server.stop();
        sidecar_sup.stop();
        return 1;
      }
      std::fprintf(stderr,
                   "[lexweir serve] control-plane UDS active: %s (token=%s)\n",
                   cp_ipc->endpoint_path().c_str(),
                   control_token_file.c_str());
    }
#endif

    while (!g_stop_daemon) {
      sidecar_sup.check_and_heal();
      if (g_reload_policy) {
        g_reload_policy = 0;
        if (!config_path.empty()) {
          std::string next_yaml;
          if (read_file_to_string(config_path, next_yaml)) {
            const auto rel = policy_mgr.reload_from_yaml(next_yaml, binder);
            if (rel.ok) {
#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
              if (cp_store) {
                std::string save_err;
                if (!cp_store->save_active_policy(
                        next_yaml, rel.policy->rev(), save_err)) {
                  std::fprintf(
                      stderr,
                      "[lexweir serve] SIGHUP control-plane persist warning: %s\n",
                      save_err.c_str());
                }
              }
#endif
              std::string sup_err;
              if (!sidecar_sup.reconcile_after_policy_reload(
                      *rel.policy, plugin_dir, sup_err)) {
                std::fprintf(
                    stderr,
                    "[lexweir serve] SIGHUP plugin reconcile warning: %s\n",
                    sup_err.c_str());
              }
              std::fprintf(stderr,
                           "[lexweir serve] SIGHUP hot-reloaded policy generation=%llu\n",
                           static_cast<unsigned long long>(rel.policy->generation));
            } else {
              std::fprintf(
                  stderr,
                  "[lexweir serve] SIGHUP reload REJECTED at line %zu (%s); keeping generation=%llu\n",
                  rel.error_line,
                  rel.error_message.c_str(),
                  static_cast<unsigned long long>(policy_mgr.active()->generation));
            }
          }
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

#if defined(LEXWEIR_ENABLE_CONTROL_PLANE)
    if (cp_ipc) {
      cp_ipc->stop();
    }
    if (cp_store) {
      cp_store->close();
    }
#endif
    server.stop();
    sidecar_sup.stop();
    const auto m = server.metrics_snapshot();
    std::fprintf(
        stderr,
        "[lexweir serve] stopped cleanly (requests=%llu bridged=%llu shimmed_tools=%llu blocked=%llu audited=%llu)\n",
        static_cast<unsigned long long>(m.total_requests),
        static_cast<unsigned long long>(m.protocol_bridged_requests),
        static_cast<unsigned long long>(m.xml_shimmed_tool_calls),
        static_cast<unsigned long long>(m.policy_blocked_requests),
        static_cast<unsigned long long>(m.policy_audited_requests));
    return 0;
  }

  // ---------------------------------------------------------------------------
  // Mode 2: `lexweir wrap [-c <policy.yaml>] [--sidecar <h:p>] [--audit-only] -- <cmd> [args]`
  // ---------------------------------------------------------------------------
  if (argc >= 2 && std::string_view(argv[1]) == "wrap") {
    std::string config_path;
    std::uint16_t requested_port = 0;
    std::string sidecar_host = "127.0.0.1";
    std::uint16_t sidecar_port = 4982;
    bool explicit_external_sidecar = false;
    bool cli_audit_only = false;
    std::string explicit_agent;
    int cmd_start = -1;

    for (int i = 2; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--") {
        cmd_start = i + 1;
        break;
      }
      if ((arg == "-c" || arg == "--config") && i + 1 < argc) {
        config_path = argv[++i];
      } else if (arg == "--port" && i + 1 < argc) {
        if (!parse_port_checked(argv[++i], true, requested_port)) {
          std::fputs("[lexweir wrap] Error: invalid --port (must be 0..65535)\n", stderr);
          return 2;
        }
      } else if (arg == "--sidecar" && i + 1 < argc) {
        if (!parse_host_port(argv[++i], sidecar_host, sidecar_port)) {
          std::fputs("[lexweir wrap] Error: invalid --sidecar <host:port>\n", stderr);
          return 2;
        }
        explicit_external_sidecar = true;
      } else if (arg == "--agent" && i + 1 < argc) {
        explicit_agent = argv[++i];
      } else if (arg == "--audit-only") {
        cli_audit_only = true;
      } else if (!arg.empty() && arg.front() != '-') {
        cmd_start = i;
        break;
      }
    }

    if (cmd_start < 0 || cmd_start >= argc) {
      std::fputs("Error: lexweir wrap requires a target command (e.g. lexweir wrap -- zcode)\n",
                 stderr);
      return 2;
    }

    std::string yaml_content;
    if (!config_path.empty()) {
      if (!read_file_to_string(config_path, yaml_content)) {
        std::fprintf(stderr, "[lexweir wrap] Error: cannot open policy file '%s'\n",
                     config_path.c_str());
        return 1;
      }
    } else {
      yaml_content = lexweir::cli::make_default_gemini_web_policy_yaml(
          sidecar_host, sidecar_port, 3425, !explicit_external_sidecar);
    }

    const auto loaded = lexweir::policy::parse_gateway_policy_yaml(yaml_content, 1);
    if (!loaded.ok) {
      std::fprintf(stderr,
                   "[lexweir wrap] Policy parse error at line %zu: %s\n",
                   loaded.error_line,
                   loaded.error_message.c_str());
      return 1;
    }

    const std::string plugin_dir = lexweir::cli::resolve_gemini_web_plugin_dir();
    auto mutable_initial =
        std::make_shared<lexweir::policy::RuntimeGatewayPolicy>(*loaded.policy);
    if (cli_audit_only) {
      mutable_initial->audit_only = true;
    }
    std::string plugin_err;
    if (!lexweir::cli::bind_managed_plugin_tokens_to_policy(
            plugin_dir, sidecar_port, *mutable_initial, plugin_err)) {
      std::fprintf(stderr, "[lexweir wrap] Plugin policy error: %s\n",
                   plugin_err.c_str());
      return 1;
    }

    lexweir::cli::ManagedSidecarSupervisor sidecar_sup;
    if (!sidecar_sup.start_for_policy(*mutable_initial, plugin_dir, true, plugin_err)) {
      std::fprintf(stderr, "[lexweir wrap] Managed plugin startup failed: %s\n",
                   plugin_err.c_str());
      return 1;
    }

    lexweir::policy::RcuGatewayPolicyManager policy_mgr(mutable_initial);
    lexweir::net::GatewayServer server(policy_mgr);
    if (!server.start_tcp_listener("127.0.0.1", requested_port, 1)) {
      std::fputs("[lexweir wrap] Error: failed to bind local loopback listener\n",
                 stderr);
      return 1;
    }

    std::vector<std::string> child_args;
    for (int i = cmd_start; i < argc; ++i) {
      child_args.emplace_back(argv[i]);
    }

    const lexweir::policy::AgentId agent =
        explicit_agent.empty()
            ? lexweir::cli::detect_agent_from_command(child_args.front())
            : lexweir::cli::detect_agent_from_command(explicit_agent);

    const auto overrides = lexweir::cli::build_agent_wrap_env_overrides(
        agent, "127.0.0.1", server.bound_port());
    const int exit_code =
        lexweir::cli::spawn_wrapped_agent_process(child_args, overrides);

    server.stop();
    sidecar_sup.stop();

    const auto m = server.metrics_snapshot();
    lexweir::cli::WrapSessionSummary summary{};
    summary.total_requests = m.total_requests;
    summary.protocol_bridged_requests = m.protocol_bridged_requests;
    summary.xml_shimmed_tool_calls = m.xml_shimmed_tool_calls;
    summary.total_ttft_us = m.total_ttft_us;
    summary.total_bytes_streamed = m.total_streamed_bytes;
    summary.child_exit_code = exit_code;

    const std::string bill =
        lexweir::cli::format_wrap_exit_billing_line(agent, summary);
    std::fprintf(stderr, "%s\n", bill.c_str());
    return exit_code;
  }

  std::puts(
      "Usage:\n"
      "  lexweir plugin install gemini-web [--proxy <proxy_url> | --clear-proxy] [--from-file <tar.gz|bin>]\n"
      "  lexweir plugin login   gemini-web [--clipboard | --cookie-file <file>] [--authuser 0..9] [--proxy <proxy_url> | --clear-proxy]\n"
      "  lexweir plugin status  [gemini-web]\n"
      "  lexweir audit-verify <audit.jsonl> [--key-file <path>] [--keychain] [--json]\n"
      "  lexweir serve [-c <policy.yaml>] [--port 3425] [--sidecar 127.0.0.1:4982] [--audit-only] [--control-plane]\n"
      "  lexweir wrap  [-c <policy.yaml>] [--sidecar 127.0.0.1:4982] [--audit-only] -- <agent-cmd> [args...]\n"
      "  lexweir --version");
  return 0;
}
