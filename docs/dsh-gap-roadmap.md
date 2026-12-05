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
| Agent Loop 与工具闭环 | 部分完成 | 多轮无上限（桌面默认）、取消、预算、审批、持久 pending、多工具回填；已提供 pre/post/unknown/finalized 可观察阶段；运行中排队消息 | 可改写 hook、extra context、异步 inbox；事件不宣称 DSH wire 兼容 |
| 模型协议 | 部分完成 | Chat、Responses、Anthropic、Ollama、Gemini generateContent；单 PNG 仅 Chat | 完整附件、厂商真实集成；实时音视频待协议决策 |
| 会话与恢复 | 部分完成 | 步骤边界检查点、pending 保守恢复、模型隔离；已提交快照可生成无私有 provider 状态的只读事件投影 | append-only event 真源、订阅、分支、修剪与迁移 |
| 本地文件和进程工具 | 部分完成 | POSIX 工具有目录约束、审批、超时和输出边界；沙箱拒绝返回结构化纠错回执；Windows 已有独立的精确 argv、Job Object、超时和字节上限底座 | Windows JSON 工具适配、PTY、背景作业、系统沙箱、SSH |
| 配置与插件装配 | 部分完成 | 静态 C 插件、JSON 配置、运行时 profile；Node/DSH 兼容宿主、Python 宿主均作为可选插件层，需用户环境具备对应运行时 | 分层补丁、动态安装、HMR、volatile config；C/C++ 原生插件（蓝牙 Mesh、ROS2、望仔人偶等）逐项按插件 ABI 引入 |
| Node/DSH 插件兼容层 | 部分完成 | DSH rc.3/rc.4 固定版本验证了六个插件；需要匹配的 Node 资产或用户运行时才可用；未验证插件可按安装器契约尝试，不保证安装/运行成功 | 随 DSH 上游版本滚动验证；安装/卸载 Node 运行时的配置界面 |
| Python 插件宿主 | 部分完成 | Python 宿主接口已定义；与 Node 类似，需用户环境具备 Python 3 | 用户可安装/卸载 Python 环境；Python 插件按独立声明验收 |
| C/C++ 原生插件 | 规划中 | 插件 ABI 已定义，具体独立插件的装载、依赖和平台支持须各自验证 | 蓝牙 Mesh 插件（天猫精灵/HomeKit/米家等协议）、ROS2 数据链路插件、望仔人偶接入插件；各插件单独立项验收 |
| 多用户与家庭路由 | 部分完成 | 身份目录、单写租约、epoch 切换；望仔家庭中枢到成员子账户的路由是接入目标，尚非完整集成 | 家庭成员记忆属性隔离存储、跨成员权限边界、家庭中枢统一视图 |
| MCP、subagent、workflow、skills | 缺失 | 无等价核心实现 | 分别定义 C 服务 ABI，按可独立验收的能力引入 |
| Web/Electron UI、插件市场、账户产品 | 不适用 | 属于 DSH 产品壳和在线生态 | 由 Dunlin C 宿主或产品层集成，不进入微内核 |
| SDK/ACP/Web RPC | 缺失或外部集成 | 当前提供 C API 与 CLI | 先定义稳定宿主协议，再选择独立适配器 |
| 实时音视频 | 缺失且列入待办 | 现有 stream 仅是模型响应流；当前不自行设计或实现 | 未来 DSH 有稳定接入后优先参考其协议和媒体生命周期 |
| Ubuntu 18.04 / 24.04 | 部分完成 | GTK3 客户端、ARM64/AMD64 Debian 包；望仔项目的 Jetson Nano 宿主目标平台 | 完整端到端真实桌面验收；Jetson Nano 实机测试；与望仔多用户体系对接 |
| ESP32 / 嵌入式 | 部分完成 | 共享 kernel.c、设备 Agent Loop、HTTP 远程模型调用；不在芯片上运行大模型 | 蓝牙 Mesh 插件实板验证；与家庭中枢消息路由对接 |
| Windows | 部分开始 | C11 kernel 提供 CMake 构建入口；桌面 Runtime/CLI 仍为 POSIX 实现 | 先完成 Windows 平台服务，再接 DSH 上层；见 `windows.md` |

## 实施顺序

1. 保持 ABI 与持久数据兼容，完成 Dunlin C 品牌入口和迁移说明。
2. 完成会话事件/投影及工具执行管线，因为它们直接影响恢复和副作用安全。
3. 在统一内部事件之上补协议和附件，不把厂商 wire format 泄漏进微内核。
4. 完成 macOS Copilot 核心体验：运行中排队、权限 live 切换、钥匙串迁移至 Data Protection、沙箱纠错回执。
5. 推进 Ubuntu 18.04/24.04 对齐：Jetson Nano 实机验收、望仔多用户路由接入。
6. 逐项引入 C/C++ 原生插件（蓝牙 Mesh 优先，其次 ROS2 数据链路，再接望仔人偶）。
7. 再评估 MCP、subagent、workflow 和 skills；每项需有确定性 Agent 测试。
8. 将 UI、市场、账户、Web RPC 留给独立宿主，不宣称与 DSH 全产品等价。

工具可改写 hooks、额外上下文 FIFO、异步 inbox 与 append-only 会话迁移的兼容
选项见 [`dsh-next-architecture.md`](dsh-next-architecture.md)。在服务 ABI、claim
持久边界和日志保留策略确定前，不用纯内存队列或扩展现有 `ah_hooks` 冒充等价实现。
DSH 上层到现有 C API、Windows 平台后端和缺失服务的装配关系见
[`dsh-host-surface.md`](dsh-host-surface.md)。

本路线不把“部分完成”当成协议兼容，也不把历史真实模型记录刷新为当前通过。
