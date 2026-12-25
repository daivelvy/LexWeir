#pragma once

#include "policy/agent_router.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::cli {

struct EnvKeyValue {
  std::string key;
  std::string value;
};

struct WrapSessionSummary {
  std::uint64_t total_requests{0};
  std::uint64_t protocol_bridged_requests{0};
  std::uint64_t xml_shimmed_tool_calls{0};
  std::uint64_t total_ttft_us{0};
  std::uint64_t total_bytes_streamed{0};
  int child_exit_code{0};
};

// Extracts basename from command path (e.g. "/opt/bin/zcode" -> kZCode) and
// classifies known local Coding Agents.
[[nodiscard]] policy::AgentId detect_agent_from_command(
    std::string_view executable_path_or_name) noexcept;

// Builds exact per-agent base URL environment overrides in memory (zero disk mutation!):
// - Claude Code: ANTHROPIC_BASE_URL has NO trailing /v1 (.../agent/claude)
// - Codex CLI:   OPENAI_BASE_URL HAS trailing /v1 (.../agent/codex/v1)
// - ZCode:       both OPENAI_BASE_URL (.../agent/zcode/v1) & ANTHROPIC_BASE_URL (.../agent/zcode)
// - Gemini CLI:  GEMINI_API_BASE_URL (.../agent/gemini)
[[nodiscard]] std::vector<EnvKeyValue> build_agent_wrap_env_overrides(
    policy::AgentId agent,
    std::string_view bind_host,
    std::uint16_t bound_port);

// Merges overrides onto base_environ in memory without mutating parent process
// or any ~/.zcode, ~/.claude, or ~/.codex disk configuration file.
[[nodiscard]] std::vector<std::string> merge_process_environment(
    const char* const* base_environ,
    std::span<const EnvKeyValue> overrides);

// Launches child_argv via posix_spawnp inheriting full terminal TTY (colors,
// raw mode, SIGWINCH), forwards SIGINT/SIGTERM, and returns child exit status.
[[nodiscard]] int spawn_wrapped_agent_process(
    std::span<const std::string> child_argv,
    std::span<const EnvKeyValue> env_overrides,
    const char* const* base_environ = nullptr);

// Formats the compact exit billing summary written to stderr after child exit.
[[nodiscard]] std::string format_wrap_exit_billing_line(
    policy::AgentId agent,
    const WrapSessionSummary& summary);

}  // namespace lexweir::cli
