# AGENTS.md — LexWeir Coding Agent Operating Contract

Read and follow these rules before modifying any source file, CMake target, or documentation page in **LexWeir**.

## 1. Mandatory Pre-Change Reading Order

1. **`LESSONS.md`** — Read recent rework, cross-platform traps, and thin-verification failures so you never repeat a known mistake.
2. **`docs/subsystems/README.md`** — Locate the owning subsystem contract for the code you touch, verify its linked `src/` files, and keep current behavior strictly separated from unmerged proposals.
3. **`docs/code-standards.md`** — Follow the C++20 physical layering, memory-arena, hostile-input timing, and Break-It-On-Purpose review standards.
4. **`docs/ARCHITECTURE_RFC.md`** — Reference the target architecture blueprint (dual CLI/daemon modes, 5 core data-plane algorithms, 3-tier routing, and capability boundaries) when implementing new subsystems.

## 2. Non-Negotiable C++20 Architectural Red Lines

- **Acyclic Physical Hierarchy (L0 → L4)**:
  - `src/core/` (L0) → `src/pipeline/` (L1A, **100% pure I/O-free**) & `src/policy/` (L1B, **isolated from `pipeline`**) → `src/audit/` (L2, depends only on `core`) → `src/net/` (L3) → `src/cli/` (L4).
  - Every component `.cpp` (except `src/cli/main.cpp`) must `#include` its own `.hpp` as its **very first** include directive.
- **Banned Dependencies & Primitives**:
  - Zero Boost (`<boost/...>`), zero standard backtracking `<regex>` (use `re2::RE2` / `RE2::Set`), and zero namespace-scope or static eager `RE2` constructors.
  - Zero mutexes or condition variables (`<mutex>`, `<shared_mutex>`, `std::mutex`, `std::lock_guard`, `std::unique_lock`, `std::scoped_lock`) in Shared-Nothing hot-path modules (`src/core/`, `src/pipeline/`, `src/net/`).
  - Zero network, socket, filesystem, thread, or stream I/O headers inside `src/pipeline/`.
- **Two-Tier `std::pmr` & Physical Secret Scrubbing**:
  - Per-SSE-frame scratch parsing/serialization must use `core::ChunkArena` (32KB inline) and call `reset_chunk()` after each frame flush (**0 steady-state global heap allocations**).
  - Session secret mappings must live in `core::SessionArena` (16KB inline + tracked spillovers) and be physically scrubbed via `core::secure_zero` (`OPENSSL_cleanse` / compiler-barrier wipe) upon teardown.
- **Opt-In User Control**: Never mutate external Agent configs permanently without explicit user request, and keep semantic-lossy transforms (such as `tree-sitter` AST folding) strictly **Opt-In**.

## 3. Mandatory Verification Loop (Before Every Commit / PR)

Never run only a single cherry-picked unit test. Every change must pass:

```bash
# 1. Instant C++20 architecture, banned-lib, zero-heap & Break-It-On-Purpose ablation gates
bash tests/guards/ablation_verify.sh

# 2. CMake + CTest guard & unit test target verification
cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON
cmake --build build-guards
ctest --test-dir build-guards --output-on-failure
```

When fixing a bug or adding a guard, **break the guarded code on purpose** (revert the fix or inject the failure mode) to confirm your new test turns **RED** before committing the **GREEN** state.
