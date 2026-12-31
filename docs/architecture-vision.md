# Dunlin C 顶层架构愿景（修订稿 2026-12-06）

本页把项目的整体定位、层次边界和平台策略固化为一页决策记录。各专题设计
（权限、凭据、CLI、桌面、ESP32、插件兼容）按本页描述方向演进。愿景不覆盖已冻结契约、固定 DSH 基线或逐项验收；当前实现边界以专题文档与验收台账为准。

## 一、定位与根本约束

Dunlin C 是参考 DeepSeek Harness（DSH）组件结构与「一切皆组件」设计思想、用 C11 实现的多平台 Agent。
兼容验证固定在 [基线](baseline.md) 记录的版本，后续版本单独验收。选择 C 而不是直接使用 DSH 的原因：
资源有限的嵌入式宿主需要控制内存，因此核心需要支持裁剪；
后续还要与 ROS2 机器人系统对接，需要原生 C ABI 的插件通路。

设计目标（不代表以下完整能力已验收）：

1. 核心行为对照 DSH：凡是 DSH 的 Agent Loop 语义（多轮无感续跑、
   工具批次结算、恢复检查点、运行中输入），C 版必须等价实现，
   不允许以"预算终止"或"抛给用户"替代。
2. 一切皆组件：微内核 + 版本化服务 + 插件。业务能力不进内核。
3. 多平台一处核心：Dunlin Compact 是唯一的 Agent 核心，macOS Copilot、
   Ubuntu Copilot、Dunlin Command、ESP32 串口外壳全部装配同一份核心，
   不复制第二套实现。
4. 轻量化可移植：可构建不依赖 json-c/curl/SQLite 的核心子集；
   既有 ESP32 子集证据不等于当前所有组件真机验收。

## 二、命名与层次（防止再混淆）

| 名称 | 是什么 | 不是什么 |
| --- | --- | --- |
| Dunlin C | 整个项目 | 任何一个可执行文件 |
| Dunlin Compact | C11 核心（kernel + runtime + plugins + platform） | 不含 CLI、GUI、Node/Python |
| Dunlin Command | 跨平台命令行外壳（macOS/Ubuntu，含 Jetson Nano） | 不是核心本身 |
| Dunlin Copilot | 各平台原生客户端（macOS SwiftUI / Ubuntu GTK3 / ESP32 串口） | 各端不持有独立 Agent 实现 |

注意：早期文档曾把「核心」称作 dunlin command，本页更正为上表；
后续文档一律沿用本表命名。

## 三、多用户与身份（家庭路由本阶段只留壳）

**2026-12-06 决策**：本轮不实现家庭路由，`modules/identity` 的 `members`
字段仅为机器人平台保留，注释为 `reserved: robot platform routing`。除机器人平台外，任何平台都不开放家庭路由入口。
本阶段只做多用户身份切换。

macOS 开发版的 [访客身份 v1](multi-user.md) 是仅限文字对话的用户角色，按请求绑定独立数据域。访客没有命令权限。宿主候选仅供推荐，不随桌面全局选择切换。

当前 `modules/identity` 提供的是本地身份目录、单写租约与 epoch 切换，
本阶段要把它补完整：

- 每个身份使用独立数据域（`local` 沿用宿主数据根，其他身份为 `Identities/<id>/`）；
  对话、知识、凭据、草稿隔离是本轮验收要求，不能仅凭目录分开就宣称通过。
- `dunlin_set_session_owner` 必须由桌面在每个回合前绑定当前身份，
  使 Compact 层的 per-person 会话隔离生效。
- 跨身份读取必须返回明确错误码，不得返回空结果掩盖越权。
- 切换时 chat 列表、知识库、插件投影、凭据缓存、草稿、附件队列全部失效重载。
- 逐人会话清理（preview / apply）端到端可用。

上述为本轮补齐目标，源码边界、切换流程与尚待实测项见 [多用户身份](multi-user.md)。
`shared` 是可手动选择的独立数据域；`members` 不授予访问、消息投递或成员记忆读取权限。

未来仅机器人平台可单独立项家庭路由；当前不设计或实现路由表、成员投递和记忆共享。
保留 `members` 不代表已有路由能力，也不构成任何访问授权。

## 四、插件体系（三类，边界互不渗透）

1. **Node/DSH 兼容插件**：经 `compat/dsh` + `hosts/node-dsh`。前置条件是
   用户已准备匹配版本的 Node 或可用的固定运行时资产；安装/卸载界面是独立验收项。
   已验证的插件按 `dsh-compatibility.md` 清单；未验证插件可安装使用，
   第三方兼容性不作整体保证。C 宿主握手、独立进程、逐次审批；独立进程不构成文件/网络沙箱。
2. **Python 插件**：经 `hosts/python`。前置条件同上（Python 3），
   进程边界与审批模型与 Node 宿主一致。
3. **C/C++ 原生插件**：经 C ABI 安装宿主适配器，由适配器选择进程内实现或外部 broker；
   C ABI 不要求额外语言运行时，因此是 ESP32 和
   Jetson Nano 上的可裁剪插件方向；Nano 的 Node/Python 可用性取决于系统与资源，不能据此排除。规划队列（按序立项，不预宣称可用）：
   - 蓝牙 Mesh 插件：对接天猫精灵、HomeKit、米家/小爱同学等基于
     相关家庭中枢；实际协议、网关与平台授权逐项确认后接入三方设备。
   - ROS2 数据链路插件：打通机器人系统数据链路。

## 五、执行边界与沙箱策略

**2026-12-06 决策：命令子进程保留沙箱。**

| 组件 | 沙箱 | 说明 |
| --- | --- | --- |
| macOS 主 App | 否 | 仅 `network.client` 与 keychain 访问组 |
| 命令子进程 `ProjectCommandRunner` | **是** | App Sandbox + user-selected 读写 + 工具链只读例外 |

macOS 项目命令只走本机签名 helper。宿主核对聊天权限、工作区绑定及组件签名，
在私有工作树中执行，校验后写回。旧命令配置不再加载，操作日志沿用原位置，
避免历史任务重放。独立 Command 缺少执行器时拒绝进程请求。

命令无法执行时，先查 helper 签名与
helper 是否随包分发，**不得以"去掉沙箱"作为解法**。

实际配置以 `ProjectCommandRunner.entitlements` 和 `DunlinCopilot.entitlements`
为准，本轮均不修改。沙箱与三档工具审批分别生效；完全访问不解除命令子进程沙箱。
已有命令后代生命周期的真实失败与验收限制继续保留于 [权限文档](permissions.md)。

### ROS2 / 硬件 IO 的边界

ROS2 与蓝牙由宿主机的外部桥接进程承担协议和设备访问，Agent 只调用插件声明的
窄工具接口。本轮仅确认 ABI 与此模式兼容，不实现 ROS2、蓝牙或引入其依赖。

正确形态是 broker：

```
Agent（主 App 中的共享 C 核心） → 插件工具接口 → 桥接进程（宿主机，命令沙箱外） → ROS2 / BLE
```

主 App 不沙箱，命令 runner 的沙箱不能自动覆盖插件进程。宿主适配器须验证桥接端、
限制 schema 和参数，逐效果审批，并将取消或断连后结果未知的调用保留为待核对，禁止自动重放。
详见 [插件 broker 边界](plugin-broker.md)。

## 六、平台策略

- macOS Copilot：当前主战场，先于其他平台完成核心体验闭环
  （运行中排队、live 权限、Data Protection 凭据、沙箱纠错、自动续跑）。
- Ubuntu 18.04 / 24.04：GTK 客户端。两版分列验收。
- ESP32：同一份 kernel.c，串口外壳 + 设备 Agent（HTTP 远程模型，
  不在 MCU 跑大模型）；蓝牙 Mesh 插件落板后成为家庭设备接入端。
- Windows：已有部分平台底座，完整桌面仍未交付，当前 macOS 收口不扩展该范围。

## 七、与早期设计的差异清单（本页修订内容）

1. 命名更正：核心 = Dunlin Compact，跨平台 CLI = Dunlin Command
   （早期两词混用，已在本页与 desktop.md、cli.md 同步更正）。
2. 三档权限重定义：「帮我批准」逐段检测组合命令，核验内建工具和签名 broker，普通操作逐次自动授权。
   自动安装（brew/apt/pip）任何档位都不得静默执行（permissions.md）。
3. 新增「运行中回合的交互可用性」契约：运行中输入必可排队、live 权限
   可切换、附件可整理、停止立即可用（permissions.md）。
4. 凭据存储策略：Data Protection Keychain + 请求路径禁交互
   （permissions.md「macOS 模型凭据」）。
5. 插件三类边界成文（reusable-components.md + 本页）。
6. 平台优先级与宿主边界成文（本页第六节、dsh-gap-roadmap.md）。

### 2026-12-06 修订

7. **家庭路由降级为预留**：`members` 字段保留并标注 reserved，
   本阶段不实现路由；除机器人平台外不开放入口（本页第三节）。
8. **命令子进程沙箱确定保留**：明确为决策而非缺口，保持既有配置，
   不得以去掉沙箱作为解法（本页第五节）。
9. **ROS2 / 蓝牙改走 broker**：Agent 不直接操作硬件 IO，
   桥接进程在沙箱外运行，Agent 通过插件窄接口调用（本页第五节）。
