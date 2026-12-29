#pragma once

#include "cli/control_plane_store.hpp"
#include "policy/agent_router.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace lexweir::cli {

enum class AgentHostingState : std::uint8_t {
  kUnmanaged = 0,
  kManaged = 1,
  kDrift = 2,
};

[[nodiscard]] constexpr std::string_view agent_hosting_state_label(
    AgentHostingState state) noexcept {
  switch (state) {
    case AgentHostingState::kUnmanaged:
      return "unmanaged";
    case AgentHostingState::kManaged:
      return "managed";
    case AgentHostingState::kDrift:
      return "drift";
  }
  return "unknown";
}

struct AgentHostingOptions {
  // Optional HOME override (used in unit tests so real ~/.zcode / ~/.claude are never touched).
  std::string home_dir_override;
  // Optional explicit config file path override.
  std::string target_path_override;
  bool force_overwrite_drift{false};
};

struct AgentHostingDiffPreview {
  bool ok{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  std::string target_path;
  bool file_existed{false};
  std::string original_sha256;
  std::string proposed_sha256;
  std::string unified_diff;
  std::string proposed_content;
  std::string error_message;
};

struct AgentHostingStatusReport {
  bool ok{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  AgentHostingState state{AgentHostingState::kUnmanaged};
  std::string target_path;
  bool file_exists{false};
  std::string original_sha256;
  std::string managed_sha256;
  std::string current_sha256;
  std::string error_message;
};

struct AgentHostingApplyResult {
  bool ok{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  AgentHostingState state{AgentHostingState::kUnmanaged};
  std::string target_path;
  std::string original_sha256;
  std::string managed_sha256;
  std::string unified_diff;
  std::string error_message;
};

struct AgentHostingRestoreResult {
  bool ok{false};
  policy::AgentId agent{policy::AgentId::kUnknown};
  std::string target_path;
  bool restored_file_existed{false};
  std::string expected_original_sha256;
  std::string restored_sha256;
  std::string error_message;
};

// Resolves the default external config file path for a supported Coding Agent:
//   - ZCode:       <home>/.zcode/v2/config.json
//   - Claude Code: <home>/.claude/settings.json
//   - Codex:       <home>/.codex/config.toml
//   - Gemini CLI:  <home>/.gemini/settings.json
[[nodiscard]] std::string resolve_agent_config_path(
    policy::AgentId agent,
    const AgentHostingOptions& opts = {});

// Generates a deterministic unified diff between two text snapshots.
[[nodiscard]] std::string build_unified_diff(std::string_view label_before,
                                             std::string_view label_after,
                                             std::string_view before_text,
                                             std::string_view after_text);

// Previews exact hosted config changes and unified diff without mutating disk or RocksDB.
[[nodiscard]] AgentHostingDiffPreview preview_agent_hosting(
    policy::AgentId agent,
    std::string_view listen_host,
    std::uint16_t listen_port,
    const AgentHostingOptions& opts = {});

// Opt-In reversible hosting: backs up original bytes + SHA-256 to cf_config BEFORE
// atomically writing hosted configuration. Rejects symlinks fail-closed.
[[nodiscard]] AgentHostingApplyResult apply_agent_hosting(
    ControlPlaneStore& store,
    policy::AgentId agent,
    std::string_view listen_host,
    std::uint16_t listen_port,
    const AgentHostingOptions& opts = {});

// Inspects live external config SHA-256 against backed-up managed_sha256 to report
// unmanaged / managed / drift state.
[[nodiscard]] AgentHostingStatusReport inspect_agent_hosting_status(
    const ControlPlaneStore& store,
    policy::AgentId agent,
    const AgentHostingOptions& opts = {});

// One-click lossless restore: writes back exact original bytes (or unlinks if file
// originally did not exist), verifies restored SHA-256 == original_sha256, and
// clears the backup entry from cf_config.
[[nodiscard]] AgentHostingRestoreResult restore_agent_hosting(
    ControlPlaneStore& store,
    policy::AgentId agent,
    const AgentHostingOptions& opts = {});

}  // namespace lexweir::cli
