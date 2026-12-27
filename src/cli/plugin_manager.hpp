#pragma once

#include "core/secure_zero.hpp"
#include "policy/policy_loader.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace lexweir::cli {

struct PinnedPluginReleaseAsset {
  std::string_view platform_key;
  std::string_view asset_filename;
  std::string_view expected_sha256_hex;
};

struct ManagedPluginSecrets {
  std::string api_key;
  std::string admin_token;

  ManagedPluginSecrets() = default;
  ManagedPluginSecrets(const ManagedPluginSecrets&) = default;
  ManagedPluginSecrets& operator=(const ManagedPluginSecrets&) = default;
  ManagedPluginSecrets(ManagedPluginSecrets&&) noexcept = default;
  ManagedPluginSecrets& operator=(ManagedPluginSecrets&&) noexcept = default;

  void wipe() noexcept {
    if (!api_key.empty()) {
      core::secure_zero(api_key.data(), api_key.size());
      api_key.clear();
    }
    if (!admin_token.empty()) {
      core::secure_zero(admin_token.data(), admin_token.size());
      admin_token.clear();
    }
  }

  ~ManagedPluginSecrets() { wipe(); }
};

struct PluginInstallOptions {
  std::string plugin_dir;          // Defaults to resolve_gemini_web_plugin_dir()
  std::string local_archive_path;  // Optional offline .tar.gz archive or binary (still SHA-256 verified!)
  std::string proxy_url;           // Optional proxy for download & sidecar config
  bool clear_proxy{false};         // Explicitly clear persisted proxy config & running sidecar proxy
  std::uint16_t sidecar_port{4982};
  std::string expected_sha256_override;  // Only set in unit tests with synthetic archives/binaries
};

struct PluginLoginOptions {
  std::string plugin_dir;
  std::string raw_cookie;
  std::string label{"default"};
  std::string proxy_url;
  bool clear_proxy{false};
  int auth_user{0};
  std::uint16_t sidecar_port{4982};
  std::string custom_binary_override;  // Optional unit-test sidecar binary override
};

[[nodiscard]] PinnedPluginReleaseAsset current_platform_gemini_web_asset() noexcept;

[[nodiscard]] std::string resolve_gemini_web_plugin_dir();

[[nodiscard]] std::string compute_file_sha256_hex(const std::string& file_path);

[[nodiscard]] std::string make_default_gemini_web_policy_yaml(
    std::string_view sidecar_host,
    std::uint16_t sidecar_port,
    std::uint16_t listen_port,
    bool use_managed_plugin);

[[nodiscard]] std::string normalize_gemini_web_cookie_input(
    std::string_view raw_input);

[[nodiscard]] bool read_raw_multiline_paste_from_fd(
    int fd,
    std::string& out,
    std::string& error_out,
    int idle_drain_timeout_ms = 25);

[[nodiscard]] bool validate_gemini_web_cookie_header(std::string_view raw_cookie,
                                                     std::string& error_out);

[[nodiscard]] bool ensure_plugin_runtime_files(const std::string& plugin_dir,
                                               std::uint16_t sidecar_port,
                                               std::string_view proxy_url,
                                               ManagedPluginSecrets& secrets_out,
                                               std::string& error_out,
                                               bool clear_proxy = false);

[[nodiscard]] bool install_gemini_web_plugin(const PluginInstallOptions& opts,
                                             std::string& error_out);

[[nodiscard]] bool verify_installed_gemini_web_binary(
    const std::string& plugin_dir,
    std::string_view expected_sha256_override,
    std::string& binary_path_out,
    std::string& error_out);

[[nodiscard]] bool bind_managed_plugin_tokens_to_policy(
    const std::string& plugin_dir,
    std::uint16_t default_port,
    policy::RuntimeGatewayPolicy& policy_mut,
    std::string& error_out);

[[nodiscard]] bool login_gemini_web_plugin(const PluginLoginOptions& opts,
                                           std::vector<std::string>& unlocked_models_out,
                                           std::string& error_out);

[[nodiscard]] int print_gemini_web_plugin_status(
    const std::string& plugin_dir,
    std::uint16_t sidecar_port,
    std::string_view expected_sha256_override = {});

// RAII Subprocess Supervisor for managed local sidecar plugins (`plugin: gemini-web`).
// Passes internal credentials via sanitized child environment (`PROXY_API_KEY` /
// `ADMIN_PASSWORD`) rather than `argv` so secrets never appear in `ps aux` / `/proc/<pid>/cmdline`.
class ManagedSidecarSupervisor {
 public:
  ManagedSidecarSupervisor() = default;
  ManagedSidecarSupervisor(const ManagedSidecarSupervisor&) = delete;
  ManagedSidecarSupervisor& operator=(const ManagedSidecarSupervisor&) = delete;
  ~ManagedSidecarSupervisor();

  [[nodiscard]] bool start_for_policy(
      const policy::RuntimeGatewayPolicy& policy_snap,
      const std::string& plugin_dir,
      bool auto_install_if_missing,
      std::string& error_out,
      std::string_view custom_binary_override = {},
      std::string_view expected_sha256_override = {});

  // Reconciles running sidecar against a newly SIGHUP-reloaded policy snapshot.
  [[nodiscard]] bool reconcile_after_policy_reload(
      const policy::RuntimeGatewayPolicy& next_policy,
      const std::string& plugin_dir,
      std::string& error_out);

  void check_and_heal() noexcept;

  void stop() noexcept;

  [[nodiscard]] bool owns_child() const noexcept { return child_pid_ > 0; }
  [[nodiscard]] pid_t child_pid() const noexcept { return child_pid_; }
  [[nodiscard]] std::uint16_t active_port() const noexcept { return port_; }

 private:
  [[nodiscard]] bool spawn_once(std::string& error_out);

  std::string plugin_dir_;
  std::string binary_path_;
  std::string config_path_;
  std::string auth_dir_;
  std::string log_path_;
  std::string proxy_url_;
  std::string expected_sha256_override_;
  ManagedPluginSecrets secrets_;
  std::uint16_t port_{4982};
  pid_t child_pid_{-1};
  bool active_{false};
  bool using_custom_test_binary_{false};
  std::uint32_t restart_attempts_{0};
  std::chrono::steady_clock::time_point next_restart_at_{};
};

[[nodiscard]] int run_plugin_cli_command(int argc, char** argv);

}  // namespace lexweir::cli
