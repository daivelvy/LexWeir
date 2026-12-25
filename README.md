# LexWeir

Modern C++20 GC-free AI coding security firewall, lossless context compactor, and 3-tier compliance routing data-plane.

- **Architecture Blueprint**: [`docs/ARCHITECTURE_RFC.md`](docs/ARCHITECTURE_RFC.md)
- **Coding Agent Contract**: [`AGENTS.md`](AGENTS.md)
- **Code & Review Standards**: [`docs/code-standards.md`](docs/code-standards.md)
- **Subsystem Contracts**: [`docs/subsystems/README.md`](docs/subsystems/README.md)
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
