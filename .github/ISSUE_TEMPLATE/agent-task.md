---
name: Agent Task Card
about: LexWeir 异步开发任务卡（人工定需求，Agent 隔离实现）
title: "[L?] 简短动词 + 目标"
labels: ["ready"]
---

## 1. 目标与背景
- **要解决什么问题**：
- **期望的可观测行为（Before → After）**：

## 2. 架构边界与影响范围
- **涉及层级**：`L0 core` / `L1A pipeline` / `L1B policy` / `L2 audit` / `L3 net` / `L4 cli`（保留对应项）
- **需同步更新的文档**：`docs/subsystems/<target>.md`
- **接口前置依赖**：无 / 需先在 `main` 锁共享 `.hpp`（注明头文件路径）
- **明确不做（Out of Scope）**：
  - 

## 3. 验收标准与 Red-Green 锚点
- [ ] 功能路径 1：
- [ ] 异常 / 降级路径：
- **Red-Green 破坏验证要求**：临时破坏 `<具体函数/分支>` 时，新增测试必须产出真实行为级 `FAIL`（不能是编译失败或 skip）。

## 4. 人工验收项（CI 覆盖不到的路径）
- [ ] （例如：macOS 本地 TTY 交互 / 真实上游协议 / 特定客户端兼容）
