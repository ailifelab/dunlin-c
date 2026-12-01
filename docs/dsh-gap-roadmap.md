# Dunlin C 与固定 DSH 基线的差距路线

本页是早期阶段的历史路线，下面的“缺失/部分完成”不能作为当前验收状态。
此后新增模块也不能自动刷新为等价。当前逐项对照标准、固定源码身份和未验项目见
[DSH 行为验收标准](dsh-behavior-standard.md)及其行为矩阵；保持旧表便于解释历史证据。

本清单对照 `dsh-v0.2.1-rc.3`、commit
`1f81c047fc48fa190a683e469daa699857e9afe8`。完整 366 包库存仍以
`dsh-inventory.csv` 为准；这里按 Dunlin C 的产品边界归并，避免把 DSH 的每个
Electron 或 JavaScript 包机械移植到 C Runtime。

| 功能域 | 状态 | 当前边界 | 后续阶段 |
|---|---|---|---|
| Cordis 核心生命周期与事件 | 部分完成 | 固定轨迹覆盖 Context、Scope、Service、Fiber 和主要分发模式 | service intercept/isolation、动态 readiness、异步重入 |
| Agent Loop 与工具闭环 | 部分完成 | 多轮、取消、预算、审批、持久 pending、多工具回填；已提供 pre/post/unknown/finalized 可观察阶段 | 可改写 hook、extra context、异步 inbox；事件不宣称 DSH wire 兼容 |
| 模型协议 | 部分完成 | Chat、Responses、Anthropic、Ollama、Gemini generateContent；单 PNG 仅 Chat | 完整附件、厂商真实集成；实时音视频待协议决策 |
| 会话与恢复 | 部分完成 | 步骤边界检查点、pending 保守恢复、模型隔离；已提交快照可生成无私有 provider 状态的只读事件投影 | append-only event 真源、订阅、分支、修剪与迁移 |
| 本地文件和进程工具 | 部分完成 | POSIX 工具有目录约束、审批、超时和输出边界；Windows 已有独立的精确 argv、Job Object、超时和字节上限底座 | Windows JSON 工具适配、PTY、背景作业、系统沙箱、SSH |
| 配置与插件装配 | 部分完成 | 静态 C 插件、JSON 配置、运行时 profile | 分层补丁、动态安装、HMR、volatile config |
| MCP、subagent、workflow、skills | 缺失 | 无等价核心实现 | 分别定义 C 服务 ABI，按可独立验收的能力引入 |
| Web/Electron UI、插件市场、账户产品 | 不适用 | 属于 DSH 产品壳和在线生态 | 由 Dunlin C 宿主或产品层集成，不进入微内核 |
| SDK/ACP/Web RPC | 缺失或外部集成 | 当前提供 C API 与 CLI | 先定义稳定宿主协议，再选择独立适配器 |
| 实时音视频 | 缺失且列入待办 | 现有 stream 仅是模型响应流；当前不自行设计或实现 | 未来 DSH 有稳定接入后优先参考其协议和媒体生命周期 |
| Windows | 部分开始 | C11 kernel 提供 CMake 构建入口；桌面 Runtime/CLI 仍为 POSIX 实现 | 先完成 Windows 平台服务，再接 DSH 上层；见 `windows.md` |

## 实施顺序

1. 保持 ABI 与持久数据兼容，完成 Dunlin C 品牌入口和迁移说明。
2. 完成会话事件/投影及工具执行管线，因为它们直接影响恢复和副作用安全。
3. 在统一内部事件之上补协议和附件，不把厂商 wire format 泄漏进微内核。
4. 再评估 MCP、subagent、workflow 和 skills；每项需有确定性 Agent 测试。
5. 将 UI、市场、账户、Web RPC 留给独立宿主，不宣称与 DSH 全产品等价。

工具可改写 hooks、额外上下文 FIFO、异步 inbox 与 append-only 会话迁移的兼容
选项见 [`dsh-next-architecture.md`](dsh-next-architecture.md)。在服务 ABI、claim
持久边界和日志保留策略确定前，不用纯内存队列或扩展现有 `ah_hooks` 冒充等价实现。
DSH 上层到现有 C API、Windows 平台后端和缺失服务的装配关系见
[`dsh-host-surface.md`](dsh-host-surface.md)。

本路线不把“部分完成”当成协议兼容，也不把历史真实模型记录刷新为当前通过。
