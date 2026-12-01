# DSH 上层与 Dunlin C 宿主边界

本表用于在 Dunlin C 基座上逐项承接 DSH 上层能力。它描述可复用的稳定边界，
不把相似命名当成 DSH wire 或行为等价，也不要求 Windows 平台代码进入微内核。

| 上层能力 | Dunlin C 当前入口 | Windows 依赖 | 当前状态 |
|---|---|---|---|
| 插件生命周期与服务依赖 | `ak_install`、`ak_provide`、`ak_get`、事件分发 | 仅 C11 kernel | 可装配；完整 DSH 语义仍按固定基线核对 |
| Agent 多轮与工具闭环 | `dunlin_loop_v1`、`ah_tool_service`、`ah_hooks` | 单调时钟、会话、工具执行 | 核心闭环已有；Windows 仅时钟完成源码适配 |
| 模型协议与流式事件 | `dunlin_model_v1`、`transport.v2`、observer 事件 | HTTP/TLS、CSPRNG | 协议已有；Windows CSPRNG 完成源码适配，HTTP 待实测 |
| 多模型会话隔离 | `dunlin_turn_for_model`、profile/session namespace | 原子会话存储和锁 | 语义已有；Windows 私有字节存储已覆盖租约、原子快照和安全枚举，json-c 适配仍缺失 |
| 会话事件投影 | `dunlin_session_events` | 只读会话快照 | C API 已有；Windows 字节快照可读，JSON 校验与投影装配仍缺失 |
| 自然语言 shell | CLI view/input/policy | Windows Console/ConPTY、取消 | POSIX 壳已有；Windows 壳缺失 |
| 工具 hooks | `tool.pre_execute` 等观察事件；可选 `tool.pipeline` v1 配合 `loop` v2 | 工具平台后端 | 已有版本化 C 接缝、改写后重验/重批和持久 effect guard；不是 DSH wire/schema 等价 |
| extra context / async inbox | 设计见 `dsh-next-architecture.md` | 持久队列、claim/ack | 尚未实现；不能用进程内队列冒充恢复语义 |
| append-only session log | 只读投影，快照仍是真源 | 原子追加、锁、迁移 | 仅设计阶段；不得替换旧格式 |
| MCP、subagent、workflow、skills | 待定义独立服务 ABI | IPC/进程/权限边界 | 缺失，按独立能力验收 |
| 实时语音与视频 | 无 | 媒体协议和生命周期 | 只列待办；未来优先参考 DSH 稳定实现 |

## Windows 分层顺序

1. `DunlinC::Kernel` 和 `DunlinC::Platform` 保持无 json-c/curl 的最小基座。
2. 添加 Windows 会话存储后端，必须保留原子提交、写租约、私有访问和保守恢复语义。
3. 验证 libcurl/json-c 的 Windows ARM64 构建，再装配模型协议和 Agent Loop。
4. 添加 Windows 工具执行与控制台壳；命令取消、超时及副作用未知状态必须保持。
5. 上述平台契约稳定后再接 MCP、subagent、workflow、skills 等 DSH 上层。

每层都需区分源码实现、macOS/Linux 回归和 Windows 虚拟机实测。缺少 Windows
编译器、依赖或实机运行时保持 `unverified`。
