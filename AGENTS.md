# AGENTS.md — LexWeir Multi-Contributor & Coding Agent Operating Contract

Read and follow these rules before modifying any source file, CMake target, or documentation page in **LexWeir**.

## 0. Mandatory Development Workflow Red Lines (No Ad-Hoc / No Free-Form Coding)

Violating the project workflow or improvising outside these rules is strictly forbidden:

1. **No Issue, No Coding (Mandatory Chinese Issues & PR Reviews)**: Every code, config, or workflow change must be backed by a tracked GitHub Issue authored in **Chinese (中文)** from `.github/ISSUE_TEMPLATE/agent-task.md` via `bash scripts/agent/create_issue.sh` (enforced locally and by `.github/workflows/issue-language-guard.yml`), and every PR review report/comment must also be written in **Chinese (中文)** (enforced by `scripts/agent/post_review.sh`). Do not start coding directly from an ad-hoc prompt without an Issue (create/claim the Issue first; never store proposals under `docs/rfcs/`).
2. **Isolated Worktree Only via `scripts/agent/claim_issue.sh`**: Always claim the task and create the isolated worktree with `bash scripts/agent/claim_issue.sh [--issue <num>]` (worktree path `../lexweir-issue-<num>`, branch `feat/issue-<num>-<slug>`). Never edit files directly in the `main` checkout, never share one working tree across tasks, and never invent ad-hoc worktree paths or branch names.
3. **Strict Scope Discipline (No Going Rogue)**: Implement only what the claimed Issue explicitly specifies. Never opportunistically refactor unrelated files, expand scope, weaken guards, or deviate from documented architectural boundaries.
4. **Hard Stop on Maintainer Stop-Lines**: If a task touches `vcpkg.json`, root `CMakeLists.txt` (or compiler/linker/sanitizer flags, compile definitions, or external dependency resolution such as `find_package`/`find_library`/`pkg_check_modules`/`FetchContent` in `tests/<layer>/CMakeLists.txt`), `.github/workflows/`, `tests/guards/`, `docs/code-standards.md`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, outbound network endpoints/telemetry, or `web_session_sidecar` / `@confidential` `fail_closed` boundaries without explicit Maintainer authorization (canonical path/patch rules live in `scripts/agent/stop_lines.json`), **STOP immediately**—comment the blocker on the Issue, add `needs-human-review`, and wait. Adding normal unit-test targets/sources in `tests/<layer>/CMakeLists.txt` without changing compiler/linker/sanitizer flags, compile definitions, or external dependency resolution is permitted.
5. **Complete PR & Review Closure (No Direct Push / No Self-Merge)**: Do not leave finished work stranded as uncommitted local diffs. Commit on the feature branch, run the full verification loop, push to `origin`, and open a PR using `.github/pull_request_template.md` with all 6 required evidences (`Closes #<num>` + synchronized `docs/subsystems/*.md`). Never push directly to `main` and never self-merge; merges happen only after CI + `/lexweir-pr-reviewer` audit via SHA-locked `gh pr merge --match-head-commit <sha>`.

## 1. Mandatory Pre-Change Reading Order

1. **`LESSONS.md`** — Read recent rework, cross-platform traps, and thin-verification failures so you never repeat a known mistake.
2. **`docs/subsystems/README.md`** — **Sole source of current runtime truth on `main`**. Locate the owning subsystem contract for the code you touch and verify its linked `src/` files.
3. **`docs/code-standards.md` & `docs/contributors.md`** — Follow C++20 physical layering, isolated `git worktree` rules, Maintainer stop-lines (`vcpkg.json` / `CMakeLists.txt` / guard budgets), and the 6 required PR evidences.
4. **Claimed GitHub Issue Card (`gh issue view <num>`)** — Proposals, task cards, and UI/interface specs (wireframes, screenshots, interaction states) live exclusively in **GitHub Issues** written in **Chinese (中文)** (pure Magpie mode; never store proposal docs in `docs/rfcs/`). Read only the single Issue assigned to your worktree. When your PR merges, link `Closes #<num>` and update the target runtime contract under `docs/subsystems/` (e.g., `docs/subsystems/gui-shell.md` for UI changes) in the **same PR**.

## 2. Non-Negotiable C++20 Architectural Red Lines

- **Acyclic Physical Hierarchy & Header-First Decoupling (`L0` → `L4`)**:
  - `src/core/` (L0) → `src/pipeline/` (L1A, **100% pure I/O-free**, decoupled from `L3` via `src/pipeline/pipeline_hook.hpp`) & `src/policy/` (L1B, **isolated from `pipeline`**) → `src/audit/` (L2, depends only on `core`) → `src/net/` (L3) → `src/cli/` (L4).
  - Every component `.cpp` (except `src/cli/main.cpp`) must `#include` its own `.hpp` as its **very first** include directive.
- **Banned Dependencies & Primitives**:
  - Zero conflicting/unsafe Boost components (`<boost/asio...>`, `<boost/regex...>` globally; `<boost/thread...>`, `<boost/sync...>`, `<boost/fiber...>` on hot paths; `<boost/filesystem...>`, `<boost/process...>`, `<boost/iostreams...>`, `<boost/beast...>` in `src/pipeline/` — modular `vcpkg.json`-approved headers like `<boost/url.hpp>` or `<boost/unordered/...>` are permitted), zero standard backtracking `<regex>` (use `re2::RE2` / `RE2::Set`), and zero namespace-scope or static eager `RE2` constructors.
  - Zero mutexes or condition variables (`<mutex>`, `<shared_mutex>`, `std::mutex`, `std::lock_guard`, `std::unique_lock`, `std::scoped_lock`) in Shared-Nothing hot-path modules (`src/core/`, `src/pipeline/`, `src/net/`).
  - Zero network, socket, filesystem, thread, or stream I/O headers inside `src/pipeline/`.
- **Two-Tier `std::pmr` & Physical Secret Scrubbing**:
  - Per-SSE-frame scratch parsing/serialization must use `core::ChunkArena` (32KB inline) and call `reset_chunk()` after each frame flush (**0 steady-state global heap allocations**).
  - Session secret mappings (`__LEXW_SEC_XXXX_`) must live in `core::SessionArena` (16KB inline + tracked spillovers) and be physically scrubbed via `core::secure_zero` upon teardown.
- **Opt-In User Control**: Never mutate external Agent configs permanently without explicit user request, and keep semantic-lossy transforms (such as `tree-sitter` AST folding) strictly **Opt-In**.
- **Magpie-Style UI & Local Console Security**: Treat UI/local web console surfaces as regular subsystems (`docs/subsystems/gui-shell.md` records only merged runtime behavior; proposals/screenshots stay in GitHub Issues). All local UI endpoints must bind loopback-only (`127.0.0.1`), enforce `Host` header DNS-rebinding checks, and never expose plaintext cookies, API keys, or session secrets.

## 3. Mandatory Verification Loop (Before Every Commit / PR)

Never run only a single cherry-picked unit test. Every PR must pass and report:

```bash
# 1. 9-way C++20 architecture, zero-heap, loopback & doc contract Red-Green ablation gates
bash tests/guards/ablation_verify.sh

# 2. CMake + CTest guard & contract target verification
cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON
cmake --build build-guards
ctest --test-dir build-guards --output-on-failure
```

When fixing a bug or adding a feature, **break the guarded code on purpose** to confirm your new test fails with a real behavioral `FAIL` (**RED**) before committing **GREEN**, and fill out `.github/pull_request_template.md` completely.
