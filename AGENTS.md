# AGENTS.md — LexWeir Multi-Contributor & Coding Agent Operating Contract

Read and follow these rules before modifying any source file, CMake target, or documentation page in **LexWeir**.

## 1. Mandatory Pre-Change Reading Order

1. **`LESSONS.md`** — Read recent rework, cross-platform traps, and thin-verification failures so you never repeat a known mistake.
2. **`docs/subsystems/README.md`** — **Sole source of current runtime truth on `main`**. Locate the owning subsystem contract for the code you touch and verify its linked `src/` files.
3. **`docs/code-standards.md` & `docs/contributors.md`** — Follow C++20 physical layering, isolated `git worktree` rules, Maintainer stop-lines (`vcpkg.json` / `CMakeLists.txt` / guard budgets), and the 6 required PR evidences.
4. **Claimed GitHub Issue Card (`gh issue view <num>`)** — Proposals and task cards live in **GitHub Issues** (pure Magpie mode; never store proposal docs in `docs/rfcs/`). Read only the single Issue assigned to your worktree. When your PR merges, link `Closes #<num>` and update the target runtime contract under `docs/subsystems/` in the **same PR**.

## 2. Non-Negotiable C++20 Architectural Red Lines

- **Acyclic Physical Hierarchy & Header-First Decoupling (`L0` → `L4`)**:
  - `src/core/` (L0) → `src/pipeline/` (L1A, **100% pure I/O-free**, decoupled from `L3` via `src/pipeline/pipeline_hook.hpp`) & `src/policy/` (L1B, **isolated from `pipeline`**) → `src/audit/` (L2, depends only on `core`) → `src/net/` (L3) → `src/cli/` (L4).
  - Every component `.cpp` (except `src/cli/main.cpp`) must `#include` its own `.hpp` as its **very first** include directive.
- **Banned Dependencies & Primitives**:
  - Zero Boost (`<boost/...>`), zero standard backtracking `<regex>` (use `re2::RE2` / `RE2::Set`), and zero namespace-scope or static eager `RE2` constructors.
  - Zero mutexes or condition variables (`<mutex>`, `<shared_mutex>`, `std::mutex`, `std::lock_guard`, `std::unique_lock`, `std::scoped_lock`) in Shared-Nothing hot-path modules (`src/core/`, `src/pipeline/`, `src/net/`).
  - Zero network, socket, filesystem, thread, or stream I/O headers inside `src/pipeline/`.
- **Two-Tier `std::pmr` & Physical Secret Scrubbing**:
  - Per-SSE-frame scratch parsing/serialization must use `core::ChunkArena` (32KB inline) and call `reset_chunk()` after each frame flush (**0 steady-state global heap allocations**).
  - Session secret mappings (`__LEXW_SEC_XXXX_`) must live in `core::SessionArena` (16KB inline + tracked spillovers) and be physically scrubbed via `core::secure_zero` upon teardown.
- **Opt-In User Control**: Never mutate external Agent configs permanently without explicit user request, and keep semantic-lossy transforms (such as `tree-sitter` AST folding) strictly **Opt-In**.

## 3. Mandatory Verification Loop (Before Every Commit / PR)

Never run only a single cherry-picked unit test. Every PR must pass and report:

```bash
# 1. 8-way C++20 architecture, zero-heap & doc contract Red-Green ablation gates
bash tests/guards/ablation_verify.sh

# 2. CMake + CTest guard & contract target verification
cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON
cmake --build build-guards
ctest --test-dir build-guards --output-on-failure
```

When fixing a bug or adding a feature, **break the guarded code on purpose** to confirm your new test fails with a real behavioral `FAIL` (**RED**) before committing **GREEN**, and fill out `.github/pull_request_template.md` completely.
