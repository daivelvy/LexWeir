# Lessons from Merged & Verified Work

Read this file before changing code.

Each entry records what had to be fixed during implementation, cross-platform verification, or post-merge review:
1. **The Rule** (imperative, concrete, falsifiable).
2. **Why & Evidence** (which file/commit failed, under which compiler/OS/input shape, and what slipped through).
3. **How to Test** (exact assertion or ablation check required).
4. **Frequency (`Seen N×`)** — counts distinct days a review or gate hit this class of failure. A lesson reaching **`Seen 3×`** on separate days is promoted into `docs/code-standards.md` and, whenever machine-checkable, hardened into `tests/guards/`.

## Active Lessons

### Prevent compiler heap-elision (`N3664`) and Mach-O symbol hiding in zero-heap budget guards, and mark replacement `operator new`/`delete` `noinline`

- **Why & Evidence**: While bringing up `tests/guards/arena_budget_guard_test.cpp` across Linux GCC 12 (`libstdc++`, ELF) and macOS AppleClang 21 (`libc++`, Mach-O ARM64):
  1. GCC 12 `-O2 -Werror=mismatched-new-delete` rejected an inline replacement `operator delete` calling `std::free` paired with a non-inlined `operator new` inside `std::allocator<char>`.
  2. On macOS AppleClang 21 `-O2`, a naive non-SSO `std::string(128, 'X')` inside the ablation self-test allocated **0 times** because Clang's C++14 `N3664` Heap Allocation Elision eliminated the non-escaping `new`/`delete` pair, and `libc++` also routes aligned/PMR allocations through `operator new(size_t, std::align_val_t)` and `std::pmr::get_default_resource()`. Without the ablation self-test (`AblationProvesGlobalHeapTrapCatchesNonPmrEscape`), the zero-heap gate would have silently degenerated into a false-green pass on macOS.
- **How to Test**:
  - Always mark custom replacement `operator new`/`delete` (including `new[]`/`delete[]` and `std::align_val_t` overloads) `[[gnu::noinline]]` with default symbol visibility, and hook `std::pmr::set_default_resource` in scope.
  - Every zero-allocation guard binary must include a companion negative ablation test that forces an allocation escape through an assembly memory barrier (`escape_to_optimizer`) and asserts `alloc_count() >= 1`.
- `Seen 1×` (2026-12-25)

### Never assume `std::pmr::unsynchronized_pool_resource` deallocation clears secret plaintext; assert residual tail bytes are wiped

- **Why & Evidence**: In `tests/guards/arena_budget_guard_test.cpp` (`SessionArenaZeroHeapAndPhysicalCanaryWipe`), destroying a `std::pmr::string` holding a 43-byte canary secret (`sk-live-CANARY-99887766554433221100-SECRET`) behaved differently across standard libraries: on Linux `libstdc++` the full string remained contiguous in `inline_buf_` after container destruction, whereas on macOS `libc++` `unsynchronized_pool_resource::do_deallocate` overwrote **only the first 8 bytes** with an intrusive free-list pointer while leaving the remaining 35 secret tail bytes (`CANARY-99887766554433221100-SECRET`) exposed in memory until `SessionArena::wipe_and_reset()` executed `core::secure_zero`.
- **How to Test**:
  - Assert full plaintext presence in `raw_inline_view()` **while the PMR container is still alive**.
  - After container destruction and `wipe_and_reset()`, assert that **neither** the full secret **nor** its post-8-byte tail substring survives anywhere in the backing arena buffer under `-O2`/`-O3`.
- `Seen 1×` (2026-12-25)

### Anchor root-only ignore rules like `/core` in `.gitignore` so module directories (`src/core/`) are never silently dropped

- **Why & Evidence**: During Phase 0 initial staging, an unanchored `core` rule in `.gitignore` (intended for Linux core dumps) matched the `src/core/` directory (`arena.hpp`, `arena.cpp`, `secure_zero.hpp`), causing `git add src` to stage 23 files while silently skipping all 3 `L0` core files.
- **How to Test**:
  - Anchor root core-dump patterns as `/core` in `.gitignore`, and always inspect `git show --stat` / file counts after staging new module directories.
- `Seen 1×` (2026-12-25)

## Moved to `docs/code-standards.md`

*(Lessons promoted after reaching `Seen 3×` are archived here with promotion date and target guard test name.)*
