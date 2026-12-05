# Dunlin C 顶层架构愿景（修订稿 2026-12-03）

本页把项目的整体定位、层次边界和平台策略固化为一页决策记录。各专题设计
（权限、凭据、CLI、桌面、ESP32、插件兼容）按本页描述方向演进。愿景不覆盖已冻结契约、固定 DSH 基线或逐项验收；当前实现边界以专题文档与验收台账为准。

## 一、定位与根本约束

Dunlin C 是参考 DeepSeek Harness（DSH）组件结构与「一切皆组件」设计思想、用 C11 实现的多平台 Agent。
兼容验证固定在 [基线](baseline.md) 记录的版本，后续版本单独验收。选择 C 而不是直接使用 DSH 的原因：
望仔宿主是 Jetson Nano（内存受限），必须有一个可裁剪、低开销的核心；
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

## 三、多用户与家庭路由（望仔需求）

以下为接入目标，当前 `modules/identity` 是本地身份目录、租约和 epoch 切换，不提供完整家庭认证/路由。望仔（HomeView）计划作为唯一家庭中枢身份：对外是唯一交流入口，对内按成员路由。

- 家庭中枢账户 = 望仔身份，持有路由表，不持有成员私钥或明文凭据。
- 每个家庭成员是独立身份子域（`modules/identity` 的 epoch 租约模型），
  其对话历史、记忆属性、知识图谱边都落在本成员私有域。
- 路由语义：中枢收到消息后解析目标成员，通过身份路由进入该成员上下文执行；
  成员的工具授权、审批记录、凭据互不可见。
- 记忆写入永远归属实际成员；中枢只保留「谁在何时说过什么」的路由事实，
  不复制成员记忆内容。
- 望仔运行在 Ubuntu 18.04 魔改版（Jetson Nano），是 Compact 的一等宿主；
  其验收以实机为准，不以容器仿真替代。

## 四、插件体系（三类，边界互不渗透）

1. **Node/DSH 兼容插件**：经 `compat/dsh` + `hosts/node-dsh`。前置条件是
   用户已准备匹配版本的 Node 或可用的固定运行时资产；安装/卸载界面是独立验收项。
   已验证的插件按 `dsh-compatibility.md` 清单；未验证插件可安装使用，
   第三方兼容性不作整体保证。C 宿主握手、独立进程、逐次审批；独立进程不构成文件/网络沙箱。
2. **Python 插件**：经 `hosts/python`。前置条件同上（Python 3），
   进程边界与审批模型与 Node 宿主一致。
3. **C/C++ 原生插件**：直接走插件 ABI，无额外运行时，因此是 ESP32 和
   Jetson Nano 上的可裁剪插件方向；Nano 的 Node/Python 可用性取决于系统与资源，不能据此排除。规划队列（按序立项，不预宣称可用）：
   - 蓝牙 Mesh 插件：对接天猫精灵、HomeKit、米家/小爱同学等基于
     相关家庭中枢；实际协议、网关与平台授权逐项确认后接入三方设备。
   - ROS2 数据链路插件：打通机器人系统数据链路。
   - 望仔人偶插件：把 HomeView 中制作的人偶能力移植到各平台 Agent。

## 五、平台策略

- macOS Copilot：当前主战场，先于其他平台完成核心体验闭环
  （运行中排队、live 权限、Data Protection 凭据、沙箱纠错、自动续跑）。
- Ubuntu 18.04 / 24.04：望仔宿主与 GTK 客户端；18.04 是望仔魔改基线，
  必须与 24.04 分列验收；Jetson Nano 实机为准。
- ESP32：同一份 kernel.c，串口外壳 + 设备 Agent（HTTP 远程模型，
  不在 MCU 跑大模型）；蓝牙 Mesh 插件落板后成为家庭设备接入端。
- Windows：已有部分平台底座，完整桌面仍未交付，当前 macOS 收口不扩展该范围。

## 六、与早期设计的差异清单（本页修订内容）

1. 命名更正：核心 = Dunlin Compact，跨平台 CLI = Dunlin Command
   （早期两词混用，已在本页与 desktop.md、cli.md 同步更正）。
2. 三档权限重定义：「帮我批准」包含逐段识别通过的组合只读探测；
   自动安装（brew/apt/pip）任何档位都不得静默执行（permissions.md）。
3. 新增「运行中回合的交互可用性」契约：运行中输入必可排队、live 权限
   可切换、附件可整理、停止立即可用（permissions.md）。
4. 凭据存储策略：Data Protection Keychain + 请求路径禁交互
   （permissions.md「macOS 模型凭据」）。
5. 插件三类边界成文（reusable-components.md + 本页）。
6. 家庭路由多用户模型成文（本页第三节）。
7. 平台优先级与望仔宿主地位成文（本页第五节、dsh-gap-roadmap.md）。
