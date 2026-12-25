# LexWeir

Modern C++20 GC-free AI coding security gateway, multi-agent streaming proxy (`ZCode`, `Claude Code`, `Codex`, `Gemini CLI`), cross-protocol bridge, and compliance routing data-plane.

- **Coding Agent Operating Contract**: [`AGENTS.md`](AGENTS.md)
- **Contributors & Parallel Worktree Workflow**: [`docs/contributors.md`](docs/contributors.md)
- **Code & Review Standards**: [`docs/code-standards.md`](docs/code-standards.md)
- **Current Runtime Subsystem Contracts (`main`)**: [`docs/subsystems/README.md`](docs/subsystems/README.md)
- **Task Cards & Design Proposals**: Managed in **GitHub Issues** (seed via `bash scripts/seed_github_issues.sh`)
- **Lessons & Rework Log**: [`LESSONS.md`](LESSONS.md)

## Quick Guard Verification

```bash
bash tests/guards/ablation_verify.sh
cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON
cmake --build build-guards
ctest --test-dir build-guards --output-on-failure
```

## License

Apache-2.0
