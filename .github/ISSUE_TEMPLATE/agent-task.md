---
name: Agent Task Card
about: LexWeir 异步开发任务卡（人工定需求，Agent 隔离实现）
title: "[L?] 简短动词 + 目标"
labels: ["ready"]
---

> **强制中文规范**：Issue 标题描述与正文说明必须全程使用**中文**撰写（技术标识符、文件路径与代码块除外；请通过 `bash scripts/agent/create_issue.sh` 创建，非中文 Issue 将被自动拦截并移除 `ready` 标签）。

## 1. 目标与背景
- **要解决什么问题**：
- **期望的可观测行为（Before → After）**：
- **界面参考与交互状态（仅 UI 任务填写，否则留空）**：
  - 线框图 / 截图（直接粘贴到 Issue，严禁落盘 `docs/rfcs/`）：
  - 核心状态（正常 / 加载 / 空态 / 报错态）：

## 2. 架构边界与影响范围
- **涉及层级**：`L0 core` / `L1A pipeline` / `L1B policy` / `L2 audit` / `L3 net` / `L4 cli` / `UI (gui-shell)`（保留对应项）
- **需同步更新的文档**：`docs/subsystems/<target>.md`（界面类同步至 `docs/subsystems/gui-shell.md` 或对应子系统文档，只写已合入的运行时真相）
- **接口前置依赖**：无 / 需先在 `main` 锁共享 `.hpp` 或后端 JSON API 契约（注明路径或端点）
- **本地 UI 安全红线（涉及界面/HTTP 接口时必守）**：仅绑定 `127.0.0.1` 回环、`Host` 防 DNS-Rebinding、严禁返回明文 Cookie / API Key / Session Secret
- **明确不做（Out of Scope）**：
  - 

## 3. 验收标准与 Red-Green 锚点
- [ ] 功能路径 1：
- [ ] 异常 / 降级路径：
- **Red-Green 破坏验证要求**：临时破坏 `<具体函数/分支>` 时，新增测试必须产出真实行为级 `FAIL`（不能是编译失败或 skip）。

## 4. 人工验收项（CI 覆盖不到的路径）
- [ ] （例如：浏览器打开核对 UI 布局/空态/报错态 / macOS 本地 TTY 交互 / 真实上游协议 / 特定客户端兼容）
