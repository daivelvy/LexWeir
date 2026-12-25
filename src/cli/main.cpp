#include "cli/wrap_command.hpp"
#include "net/upstream_tier.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
  if (argc >= 2 && (std::string_view(argv[1]) == "--version" ||
                    std::string_view(argv[1]) == "version")) {
    std::puts("lexweir 0.1.0 (C++20 Shared-Nothing Data-Plane)");
    return 0;
  }

  if (argc >= 2 && std::string_view(argv[1]) == "wrap") {
    std::uint16_t port = 3425;
    std::string explicit_agent;
    int cmd_start = -1;

    for (int i = 2; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--") {
        cmd_start = i + 1;
        break;
      }
      if (arg == "--port" && i + 1 < argc) {
        port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
      } else if (arg == "--agent" && i + 1 < argc) {
        explicit_agent = argv[++i];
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

    std::vector<std::string> child_args;
    for (int i = cmd_start; i < argc; ++i) {
      child_args.emplace_back(argv[i]);
    }

    const lexweir::policy::AgentId agent =
        explicit_agent.empty()
            ? lexweir::cli::detect_agent_from_command(child_args.front())
            : lexweir::cli::detect_agent_from_command(explicit_agent);

    const auto overrides =
        lexweir::cli::build_agent_wrap_env_overrides(agent, "127.0.0.1", port);
    const int exit_code =
        lexweir::cli::spawn_wrapped_agent_process(child_args, overrides);

    lexweir::cli::WrapSessionSummary summary{};
    summary.child_exit_code = exit_code;
    const std::string bill =
        lexweir::cli::format_wrap_exit_billing_line(agent, summary);
    std::fprintf(stderr, "%s\n", bill.c_str());
    return exit_code;
  }

  std::puts(
      "Usage:\n"
      "  lexweir wrap [--port <p>] [--agent <id>] -- <agent-command> [args...]\n"
      "  lexweir serve -c <policy.yaml>\n"
      "  lexweir --version");
  return 0;
}
