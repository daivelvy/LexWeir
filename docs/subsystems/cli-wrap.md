# Subsystem Contract: `lexweir wrap` Zero-Invasion Subprocess Proxy (`L4`)

- **Owning Source Paths**: [`src/cli/wrap_command.hpp`](../../src/cli/wrap_command.hpp), [`src/cli/wrap_command.cpp`](../../src/cli/wrap_command.cpp), [`src/cli/main.cpp`](../../src/cli/main.cpp)
- **Verification Target**: [`tests/cli/wrap_command_test.cpp`](../../tests/cli/wrap_command_test.cpp) (`lexweir.cli.wrap_zero_invasion`)
- **Physical Layer**: `L4 src/cli/`

## 1. Zero-Disk-Mutation Subprocess Lifecycle

`lexweir wrap -- <agent-cmd> [args...]` wraps a single Coding Agent terminal session without modifying `~/.zcode`, `~/.claude`, or `~/.codex` configuration files on disk:

1. Detects the agent family from the command basename (`zcode`, `claude`, `codex`, `gemini`) or explicit `--agent <id>`.
2. Constructs an in-memory `environ` copy via `merge_process_environment` containing exact base-URL overrides:
   - **`claude`**: `ANTHROPIC_BASE_URL` = `127.0.0.1:<port>/agent/claude` (**no** trailing `/v1`, because Claude Code appends `/v1/messages` itself).
   - **`codex`**: `OPENAI_BASE_URL` = `127.0.0.1:<port>/agent/codex/v1` (**with** trailing `/v1`).
   - **`zcode`**: sets both `OPENAI_BASE_URL` (`.../agent/zcode/v1`) and `ANTHROPIC_BASE_URL` (`.../agent/zcode`).
   - **`gemini`**: `GEMINI_API_BASE_URL` = `127.0.0.1:<port>/agent/gemini`.
3. Launches the child CLI via `posix_spawnp` preserving native TTY descriptors (`SIGWINCH`, colors, raw TUI input), forwards `SIGINT` / `SIGTERM`, emits a compact `stderr` billing summary (`requests`, `bridged`, `shimmed_tools`, `avg_ttft_ms`, `streamed_bytes`) on exit, and propagates the child's exact exit status.
