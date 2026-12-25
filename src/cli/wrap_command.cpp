#include "cli/wrap_command.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" char** environ;

namespace lexweir::cli {
namespace {

volatile sig_atomic_t g_wrapped_child_pid = 0;

void forward_signal_to_wrapped_child(int sig) noexcept {
  const pid_t pid = static_cast<pid_t>(g_wrapped_child_pid);
  if (pid > 0) {
    (void)::kill(pid, sig);
  }
}

[[nodiscard]] char ascii_lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool icontains(std::string_view hay, std::string_view needle) noexcept {
  if (needle.empty()) {
    return true;
  }
  if (hay.size() < needle.size()) {
    return false;
  }
  for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    bool ok = true;
    for (std::size_t j = 0; j < needle.size(); ++j) {
      if (ascii_lower(hay[i + j]) != ascii_lower(needle[j])) {
        ok = false;
        break;
      }
    }
    if (ok) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::string build_loopback_origin(std::string_view host,
                                                std::uint16_t port) {
  std::string base("http");
  base.append("://");
  base.append(host.empty() ? "127.0.0.1" : host);
  base.push_back(':');
  base.append(std::to_string(port));
  return base;
}

}  // namespace

policy::AgentId detect_agent_from_command(
    std::string_view executable_path_or_name) noexcept {
  const std::size_t slash = executable_path_or_name.rfind('/');
  const std::string_view base =
      (slash == std::string_view::npos)
          ? executable_path_or_name
          : executable_path_or_name.substr(slash + 1);

  if (icontains(base, "zcode")) {
    return policy::AgentId::kZCode;
  }
  if (icontains(base, "claude")) {
    return policy::AgentId::kClaudeCode;
  }
  if (icontains(base, "codex")) {
    return policy::AgentId::kCodexCli;
  }
  if (icontains(base, "gemini")) {
    return policy::AgentId::kGeminiCli;
  }
  return policy::AgentId::kOpenAiGeneric;
}

std::vector<EnvKeyValue> build_agent_wrap_env_overrides(
    policy::AgentId agent,
    std::string_view bind_host,
    std::uint16_t bound_port) {
  const std::string origin = build_loopback_origin(bind_host, bound_port);
  std::vector<EnvKeyValue> out;
  out.reserve(3);

  switch (agent) {
    case policy::AgentId::kClaudeCode:
      // Red-line rule: ANTHROPIC_BASE_URL MUST NOT end with /v1 because Claude Code
      // appends "/v1/messages" itself!
      out.push_back(EnvKeyValue{"ANTHROPIC_BASE_URL", origin + "/agent/claude"});
      break;

    case policy::AgentId::kCodexCli:
      // Red-line rule: OPENAI_BASE_URL MUST end with /v1 for Codex CLI!
      out.push_back(EnvKeyValue{"OPENAI_BASE_URL", origin + "/agent/codex/v1"});
      break;

    case policy::AgentId::kZCode:
      // ZCode supports both OpenAI-compatible and Anthropic-compatible modes
      out.push_back(EnvKeyValue{"OPENAI_BASE_URL", origin + "/agent/zcode/v1"});
      out.push_back(EnvKeyValue{"ANTHROPIC_BASE_URL", origin + "/agent/zcode"});
      break;

    case policy::AgentId::kGeminiCli:
      out.push_back(EnvKeyValue{"GEMINI_API_BASE_URL", origin + "/agent/gemini"});
      break;

    case policy::AgentId::kOpenAiGeneric:
    case policy::AgentId::kUnknown:
      out.push_back(EnvKeyValue{"OPENAI_BASE_URL", origin + "/v1"});
      break;
  }

  out.push_back(EnvKeyValue{"LEXWEIR_WRAPPED_AGENT",
                            std::string(policy::agent_id_label(agent))});
  return out;
}

std::vector<std::string> merge_process_environment(
    const char* const* base_environ,
    std::span<const EnvKeyValue> overrides) {
  const char* const* src = (base_environ != nullptr) ? base_environ : environ;
  std::vector<std::string> merged;

  if (src != nullptr) {
    for (std::size_t i = 0; src[i] != nullptr; ++i) {
      const std::string_view entry(src[i]);
      const std::size_t eq = entry.find('=');
      const std::string_view key =
          (eq == std::string_view::npos) ? entry : entry.substr(0, eq);

      bool overridden = false;
      for (const auto& ov : overrides) {
        if (ov.key == key) {
          overridden = true;
          break;
        }
      }
      if (!overridden) {
        merged.emplace_back(entry);
      }
    }
  }

  for (const auto& ov : overrides) {
    merged.push_back(ov.key + "=" + ov.value);
  }
  return merged;
}

int spawn_wrapped_agent_process(
    std::span<const std::string> child_argv,
    std::span<const EnvKeyValue> env_overrides,
    const char* const* base_environ) {
  if (child_argv.empty() || child_argv.front().empty()) {
    return 127;
  }

  std::vector<std::string> argv_copy(child_argv.begin(), child_argv.end());
  std::vector<char*> raw_argv;
  raw_argv.reserve(argv_copy.size() + 1);
  for (auto& arg : argv_copy) {
    raw_argv.push_back(arg.data());
  }
  raw_argv.push_back(nullptr);

  std::vector<std::string> env_storage =
      merge_process_environment(base_environ, env_overrides);
  std::vector<char*> raw_envp;
  raw_envp.reserve(env_storage.size() + 1);
  for (auto& e : env_storage) {
    raw_envp.push_back(e.data());
  }
  raw_envp.push_back(nullptr);

  pid_t child_pid = -1;
  const int spawn_rc = ::posix_spawnp(
      &child_pid, raw_argv[0], nullptr, nullptr, raw_argv.data(), raw_envp.data());
  if (spawn_rc != 0) {
    return 127;
  }

  g_wrapped_child_pid = static_cast<sig_atomic_t>(child_pid);

  struct sigaction sa_new {};
  struct sigaction sa_old_int {};
  struct sigaction sa_old_term {};
  sa_new.sa_handler = &forward_signal_to_wrapped_child;
  sigemptyset(&sa_new.sa_mask);
  sa_new.sa_flags = SA_RESTART;
  (void)::sigaction(SIGINT, &sa_new, &sa_old_int);
  (void)::sigaction(SIGTERM, &sa_new, &sa_old_term);

  int wait_status = 0;
  for (;;) {
    const pid_t w = ::waitpid(child_pid, &wait_status, 0);
    if (w == child_pid) {
      break;
    }
    if (w < 0 && errno == EINTR) {
      continue;
    }
    break;
  }

  g_wrapped_child_pid = 0;
  (void)::sigaction(SIGINT, &sa_old_int, nullptr);
  (void)::sigaction(SIGTERM, &sa_old_term, nullptr);

  if (WIFEXITED(wait_status)) {
    return WEXITSTATUS(wait_status);
  }
  if (WIFSIGNALED(wait_status)) {
    return 128 + WTERMSIG(wait_status);
  }
  return 1;
}

std::string format_wrap_exit_billing_line(
    policy::AgentId agent,
    const WrapSessionSummary& summary) {
  const double avg_ttft_ms =
      (summary.total_requests > 0)
          ? (static_cast<double>(summary.total_ttft_us) /
             static_cast<double>(summary.total_requests) / 1000.0)
          : 0.0;

  char buf[256]{};
  std::snprintf(
      buf,
      sizeof(buf),
      "[lexweir wrap] agent=%.*s requests=%llu bridged=%llu shimmed_tools=%llu avg_ttft_ms=%.2f streamed_bytes=%llu exit=%d",
      static_cast<int>(policy::agent_id_label(agent).size()),
      policy::agent_id_label(agent).data(),
      static_cast<unsigned long long>(summary.total_requests),
      static_cast<unsigned long long>(summary.protocol_bridged_requests),
      static_cast<unsigned long long>(summary.xml_shimmed_tool_calls),
      avg_ttft_ms,
      static_cast<unsigned long long>(summary.total_bytes_streamed),
      summary.child_exit_code);
  return std::string(buf);
}

}  // namespace lexweir::cli
