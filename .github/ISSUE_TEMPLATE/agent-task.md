---
name: Agent Task Card
about: LexWeir 异步开发施工卡（Maintainer 审定需求与架构边界，Agent 隔离实现）
title: "[L?] 简短动词 + 目标"
labels: ["agent-task"]
---

> **强制中文与 Maintainer 点火规范**：
> 1. 施工卡标题描述与正文说明必须全程使用**中文**撰写（技术标识符、文件路径与代码块除外；本地建卡请通过 `bash scripts/agent/create_issue.sh`，非中文施工卡将被 `.github/workflows/issue-language-guard.yml` 自动拦截并摘除 `ready` 标签）。
> 2. 模板默认仅附加 `agent-task`（**严禁模板自动附加 `ready`**）；仅在 Maintainer 核对设计自包含与架构边界无误后，通过 `--label ready` 或手动打上 `ready` 标签点火进入本地自动认领队列。

## 1. 目标与自包含设计基线
- **要解决什么问题**：
- **期望的可观测行为（Before → After）**：
- **原型与交互状态基线（UI / 交互任务必填，严禁引用 `/tmp` 等本机瞬态路径或落盘主仓 `docs/rfcs/`）**：
  - 在线交互预览（独立原型库 GitHub Pages）：`https://<owner>.github.io/lexweir-prototypes/issue-<num>-<slug>.html`（非 UI 任务填 `N/A`）
  - Agent 锁定源码基线（Commit SHA 锁定的 Raw 链接或下方 `<details>` 折叠 HTML 源码）：`https://raw.githubusercontent.com/<owner>/lexweir-prototypes/<commit-sha>/issue-<num>-<slug>.html`
  - 核心状态流转与四态覆盖（正常 / 加载 / 空态 / 报错与断连降级态，直接内联 Mermaid/ASCII 图或粘贴截图）：

## 2. 架构边界与数据契约
- **涉及层级**：`L0 core` / `L1A pipeline` / `L1B policy` / `L2 audit` / `L3 net` / `L4 cli` / `apps/studio` / `Workflow & Guards`（保留对应项）
- **核心数据与状态不变量**：（如：配置读写 Round-Trip 无损不丢未展示字段 / `ChunkArena` 零堆分配 / `SessionArena` `secure_zero` 物理擦除 / 本地 UI 与控制面仅绑 `127.0.0.1` 回环 + `Host` 防 DNS-Rebinding + 严禁返回明文 Cookie / API Key / Session Secret）
- **前置依赖（硬阻塞，未关闭前禁止认领）**：无（若有硬阻塞填 `#<编号>`，供 `claim_issue.sh` / `run_worker_queue.sh` 自动判阻跳过）
- **并行接口契约与 Mock 边界**：无（说明已在 `main` 锁定的共享 `.hpp` 头文件或 Mock 解耦边界；本行引用并行 `#<编号>` 不构成认领阻塞）
- **Maintainer Stop-Line 施工预授权**：无（触碰即停并挂 `needs-human-review`） / 已授权仅变更 `<具体受保护路径>`（PR 提交后仍挂 `stop-line-hit` 交由 Maintainer 锁 SHA 合并）
- **需同步更新的运行时文档**：`docs/subsystems/<target>.md`（如桌面端同步至 `docs/subsystems/studio-desktop-ui.md`，只写已合入 `main` 的当前运行时真相）
- **明确不做（Out of Scope）**：
  - 

## 3. 验收标准与 Red-Green 锚点
- [ ] 功能路径 1：
- [ ] 异常 / 降级与 Round-Trip 边界路径：
- **Red-Green 破坏验证要求**：临时破坏 `<具体函数/不变量分支>` 时，新增测试必须产出真实行为级 `FAIL`（不能是编译失败或 skip）。

## 4. 人工验收项（CI 覆盖不到的路径）
- [ ] （例如：真机窗口/浏览器核对四态布局、macOS 本地 TTY/剪贴板交互、动态链接 `otool -L` / `ldd` 检查、真实上游协议或特定客户端兼容）
