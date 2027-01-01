## 1. Semantic Change Description

- **Affected Subsystem & Layer**: <!-- e.g. L3 src/net (streaming-proxy-core) or L1A src/pipeline (protocol-bridge) -->
- **Related Issue**: <!-- e.g. Closes #1 -->
- **Trigger & Runtime Path**: <!-- startup / SIGHUP reload / per-request / per-SSE-chunk -->
- **Observable Before -> After Behavior**:
  - **Before**:
  - **After**:
- **Failure & Compatibility Behavior (`fail_closed` / SSE framing / memory wipe)**:

## 2. Break-It-On-Purpose (Red-Green Ablation) Evidence

> Mandatory: Temporarily break or revert the core invariant guarded by your tests and paste the real behavioral `FAIL` output below (compile errors do not count).

- **Intentional Mutation Applied**:
- **Captured `FAIL` (RED) Output**:
  ```text
  ```

## 3. Executed Checks & Raw Output

- [ ] `bash tests/guards/ablation_verify.sh`
- [ ] `cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON && cmake --build build-guards && ctest --test-dir build-guards --output-on-failure`
- [ ] Subsystem unit / fuzz tests

```text
Paste summary output here
```

## 4. Explicitly Unverified Paths & Manual QA Boundary (Never Leave Blank)

### 4a. Blocking Human Interactive / Visual QA Required Before Merge (阻塞合入的人工交互验收项)

<!-- 仅填写必须由人工在合入前执行的交互/视觉/真机验收项（如缺少无头截图证据的新 GUI/QML 界面、macOS 真实 TTY/剪贴板交互、真实外部 Cookie/鉴权/上游协议联调）。纯后端或已有全覆盖确定性自动化测试的 PR 请明确填写 `无`（填 `无` 且其余门禁全绿时可放行 `p2` / `auto-reviewed:low-risk`）。 -->
- **Blocking Manual QA Items**: <!-- 填写具体阻塞合入的人工交互项，或填写 `无` -->

### 4b. Non-Blocking Platform / Long-Duration Boundary Disclosures (非阻塞跨平台/长时边界声明)

<!-- 诚实披露本 PR 未覆盖的常规平台或长时压测边界（如未在 Windows MSVC 本机编译、未执行 24h 长时压测、仅针对确定性 Mock 上游运行等）。本节仅作透明边界声明，不单独阻断 `p2` 放行。 -->
- **Not Run in This PR (Non-Blocking)**: <!-- e.g. 未在 Windows MSVC 本机测试；未执行长时压测 -->

## 5. Maintainer Stop-Line & Doc Sync Checklist

- [ ] Owning `docs/subsystems/*.md` contract updated in this PR (or N/A for pure internal refactor preserving behavior).
- [ ] PR links `Closes #<num>` so the GitHub Issue closes cleanly on merge (zero proposal docs committed under `docs/rfcs/`).
- [ ] **Maintainer Review Flag**: Does this PR touch `vcpkg.json`, root `CMakeLists.txt` (or restricted compiler/linker/Sanitizer/dependency/forbidden-module lines in `tests/<layer>/CMakeLists.txt` or `apps/studio/CMakeLists.txt`), `.github/workflows/`, `AGENTS.md`, `.agents/skills/`, `scripts/agent/`, or `tests/guards/` budgets? (`Yes — Hold for Maintainer` / `No`)

## 6. Daily Integrated Smoke Recipe (日级综合冒烟点验剧本)

<!-- 供日级集成冒烟与集中点验机读提取；请保留精确的 `SMOKE_SURFACE:` 标记（二选一：`SMOKE_SURFACE: headless-only` 或 `SMOKE_SURFACE: interactive`）。 -->
- **Smoke Surface**: `SMOKE_SURFACE: headless-only` <!-- 纯后端/CLI/脚本/门禁填 `SMOKE_SURFACE: headless-only`；涉及 Studio GUI / 桌面交互 / 真机联调填 `SMOKE_SURFACE: interactive` -->
- **Preconditions**: <!-- 前置条件或测试数据，或填 `无` -->
- **Smoke Commands / Interactive Steps**:
  ```bash
  # 填写 1-3 条可直接执行的最小端到端冒烟命令（或写明 Studio 交互路径）
  ```
- **Expected Observable Signal**: <!-- 预期退出码、关键日志输出或 UI 视觉状态 -->
