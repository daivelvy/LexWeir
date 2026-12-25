#include "net/upstream_tier.hpp"

#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
  if (argc >= 2 && (std::string_view(argv[1]) == "--version" ||
                    std::string_view(argv[1]) == "version")) {
    std::puts("lexweir 0.1.0 (C++20 Shared-Nothing Data-Plane)");
    return 0;
  }

  std::puts(
      "Usage:\n"
      "  lexweir wrap -- <agent-command> [args...]   Run single-developer local proxy mode\n"
      "  lexweir serve -c <policy.yaml>              Run stateless enterprise daemon mode\n"
      "  lexweir --version                           Print version");
  return 0;
}
