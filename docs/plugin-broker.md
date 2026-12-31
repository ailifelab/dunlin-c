# 插件工具与外部 broker 边界

本轮 macOS 决策：ROS2 节点和蓝牙桥接进程在宿主机、命令子进程沙箱外运行，
Agent 通过插件提供的窄工具接口调用。命令子进程继续保留现有沙箱，主 App
保持现状。这里约定接口与失败语义，不实现 ROS2、蓝牙服务或启动配置，也不引入
ROS2 依赖。家庭 `members` 仅为机器人平台路由预留，本接口不增加家庭路由或投递能力。
**members不得作为授权依据**：插件不能用成员字段放行数据访问、设备效果或跨身份调用。

## 已有接口及适用边界

| 层 | 当前接口与源码 | 可复用能力与限制 |
| --- | --- | --- |
| 内核插件 | [`ak_plugin`、`ak_provide`、`ak_get`](../include/dunlin/compact/kernel.h) | `AK_ABI=1` 的插件生命周期和版本化服务表；函数指针只在宿主地址空间使用，不能跨进程传递。 |
| Agent 工具 | [`ah_tool_service`](../include/dunlin/compact/agent.h) | `schema` 声明模型可见工具，`check` 验参并确定审批和效果，`call` 执行有界同步调用；可由宿主插件实现转发。 |
| 外部进程端口 | [`dc_worker_transport`、`dc_worker_open_transport`、`dc_worker_call`](../include/dunlin/plugin_port.h) | 宿主注入 start/alive/stop，端口通过已连接 stream socket 调用独立进程；不要求通过项目命令执行器启动。当前实现依赖 POSIX，不是 ROS2 SDK 或通用跨平台进程 API。 |
| 协议实现 | [`modules/extensions/worker.c`](../modules/extensions/worker.c) | nonce 绑定的 v1 握手、声明方法白名单、JSON-RPC 请求 ID、取消和期限；传输层不解释工具 schema 或业务授权。 |
| 桌面工具投影 | [`desktop/extension_tools.c`](../desktop/extension_tools.c) | 既有扩展快照中的 schema 投影为独立工具别名；未知插件行为一律要求审批并标记 effect。此路径不是任意新 broker 的自动注册入口。 |

`dc_worker_capabilities` 返回握手声明的拥有权字符串；握手的 `methods` 是 RPC
方法名数组，**不是** Agent 工具 schema。未来 broker 插件应自行提供稳定、有界的
工具 schema，通过 `ah_tool_service` 将每个已允许工具映射到具体方法，或者适配已有
桌面扩展协议。不能仅凭握手方法名把任意方法自动暴露给模型。

现有能力足以容纳“宿主内的薄 C 插件适配器 + 宿主外的桥接进程”。本轮未发现
必须扩展公共结构体或新增符号的缺口，因此不修改 ABI。尚缺的是具体 ROS2／蓝牙
适配器、受信任宿主的启动接线、业务工具 schema、设备授权及真实集成验收；
这些未实现部分不能因端口已存在而宣称交付。C ABI 与 worker v1 wire protocol
是两种独立契约，后续如需新的流式或异步能力，应另行版本化，不改变现有结构布局。

## 调用与数据契约

1. 宿主在空闲时安装插件并绑定身份和允许的设备／操作；插件服务和配置在回合内
   保持有效。ROS2 类型、DDS、蓝牙实现及其依赖留在桥接进程中。微内核和 Agent
   不导入这些依赖，不把 C 指针、json-c 对象或完整配置、凭据跨进程传递。
2. 插件的 `schema` 返回调用者拥有引用的 JSON 数组。`check` 在派发前验证名称、
   最终参数及当前可用性，指定 approval/effect；检查本身不产生设备效果。
   schema 或模型生成的参数都不构成授权。
3. 宿主完成逐次审批和既有 pending 持久化后，才让 `call` 转发有效参数。
   工具名、设备目标和效果参数必须与审批内容一致；重写参数必须重新检查和审批。
   如需已有的持久操作 ID，可使用 `ah_approved_effects_v1`，不能把 RPC 请求 ID
   当作跨重启的效果去重凭证。
4. 外部端口的 start 收到 nonce、单调期限与取消回调，返回独立、拥有权移交的
   RPC／可选反向／诊断描述符。回调表由端口复制，user 借用至 stop；宿主验证
   自己启动或连接的后端。nonce 绑定握手不代替后端身份验证。
5. v1 握手为 `protocol: "dunlin.worker"`、`major: 1`、本次 nonce 和 `methods`。
   端口最多接受 64 个方法名，每个最多 128 字节；换行分帧上限为 1 MiB。
   每个请求包含 JSON-RPC 2.0、递增 ID、声明过的方法和 JSON params，响应必须
   精确配对该 ID。按 JSON 序列化后的字节数计入末尾换行，超过上限的请求在
   派发前返回 `worker_frame_exceeds_limit`，不消耗 ID。端口在发送请求前
   发现已有响应字节时关闭该 Worker，拒绝把提前响应当作本次回执。等待写入时
   发生取消、期限届满、断连或错配，确认未写入且未处理反向调用时为
   `not_started`。只要发过部分字节或已经处理反向调用，中断就保留 `unknown`。
   两种状态均不授权重试。
   初始化及单次 RPC 采用端口配置期限，范围为 1–120000 ms；
   插件还须服从当前工具的更短期限与取消信号。
6. 每个 worker 只允许一个串行调用者；关闭须与调用串行，不能在回调内递归调用
   同一 worker。Agent 的借用参数和 hooks 只在同步回调内有效；后台桥接不得保留
   这些指针。`call` 的结果字符串由调用者 free；端口调用和 capabilities 返回的
   字符串也由调用者 free。JSON schema 按 json-c 引用计数释放。
7. 外部消息、设备状态和进度始终是不可信观察，不能变成新的审批或持久用户输入。
   反向调用是宿主显式启用的可选通道，按 nonce／sequence／当前 RPC 绑定；普通
   broker 不需要它。启用后仍须由宿主逐项检查、审批和记录效果，不能借此绕开工具准入。

## 失败、取消与审批

端口返回调用者拥有的 JSON 文本 `{ok, data?, error?, effectState}`。适配器必须
保留原始业务失败信息并转换为 Agent 状态，不能把 `ok: true` 当作物理任务完成。

| 情形 | 端口／工具语义 | 宿主与插件要求 |
| --- | --- | --- |
| 工具名、参数或设备不可用，尚未执行 | `check` 可返回 `AH_INVALID_ARGUMENTS` 或 `AH_TOOL_UNAVAILABLE`；端口本地拒绝为 `not_started` | 向 Agent 返回明确原因；不可用不伪装为空结果，不产生设备效果。 |
| 用户拒绝或取消发生在派发前 | 宿主拒绝为 `AH_DENIED`；端口已确认未派发时为 `not_started` | 不调用桥接业务方法，不把进度通知或早前允许当作本次授权。 |
| 收到有效 RPC result | `ok: true`、`effectState: reported` | 插件再解释业务回执；只有业务证据支持成功才返回 `AH_DONE`。长任务“已受理”须明确为未完成，后续状态查询是另一个有界工具调用。 |
| 收到有效 RPC error | `ok: false`、`error: worker_method_error`、`effectState: reported_failure` | 这是后端报告失败，不能推断无副作用；保留 code/message，已知执行失败映射 `AH_EXEC_FAILED`，纯读取失败仅在确有无效果依据时使用 `AH_READ_FAILED`。 |
| 派发中或派发后取消、超时、断连、响应不匹配 | `effectState: unknown`，端口停止该 worker | 保留未知效果并返回 `AH_UNKNOWN`；不能改写成“未执行”，不能重发原效果。重新连接只可查询／核对已有操作；再次执行需新的明确授权。 |
| 回执过大或业务效果不确定 | 工具输出受 `max_output` 约束，不能丢掉未知状态 | 输出诊断保留“可能已有外部效果”；协议响应、设备观测和用户任务完成分别记录。 |

取消能结束本次等待，不证明机器人或设备已停止。未来插件如提供物理 stop，必须
定义为单独、可审计的工具能力，明确目标、授权与可观察回执。不得自动重放旧命令
来“恢复”状态，也不把 transport.stop 等同于设备 stop。

现有内核 `tools@1` 每个服务键只允许一个提供者；新增工具插件需要由宿主组合为
一个 `ah_tool_service`，不能覆盖正在使用的服务。安装、移除、身份切换和桥接关闭
必须遵守宿主串行队列与服务寿命；身份变化后旧参数、审批和设备绑定不得沿用。
未来实现必须验证这一接线，本轮不声明原生 macOS 已具备 ROS2 工具或设备连接。

## 本轮验证范围

公共声明与实现链路已做源码核对；严格 C11／C++11 消费者编译、链接的具体命令、
输入哈希和结果保存在本地 `reports/G3/`。这类检查验证声明可被两个语言消费，
不代替真实 ROS2、蓝牙、模型调用或原生 App 验收。本轮没有改变命令子进程
entitlements、内核守卫、身份租约或其他平台代码。

相关契约：[运行时](runtime.md)、[可复用组件](reusable-components.md)。
