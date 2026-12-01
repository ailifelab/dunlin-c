![Dunlin C · Free to Soar · 鲲化鹏](docs/assets/dunlin-c-kun-peng.gif)

# Dunlin C

Dunlin C 受 **DeepSeek Harness** 启发，最初面向资源有限的嵌入式设备。项目借助 Codex 搭建了基于 **C11** 的紧凑核心，并在此基础上逐步实现选定的 Harness 能力和兼容接入。

项目由共享核心 **Dunlin Compact**、命令行外壳 **Dunlin Command** 和分平台客户端 **Dunlin Copilot** 组成。模型推理由外部服务提供，设备端与桌面端按各自的资源条件组合能力。

## 安装与平台状态

| 平台 | 当前状态 |
| --- | --- |
| macOS | [Dunlin Copilot 0.3.1 RC 1](https://github.com/ailifelab/dunlin-c/releases/tag/macos-v0.3.1-rc.1) 已提供签名并公证的 DMG。构建目标为 macOS 26.0 及以上、Apple Silicon。 |
| Ubuntu 18.04 / 24.04 | 原生 GTK 3 / WebKitGTK 客户端，提供 ARM64 / AMD64 Debian 包构建入口。目标物理桌面的完整验收仍待完成。见 [Ubuntu 客户端](dunlin-copilot/linux/README.md)。 |
| ESP32 / ESP32-S3 | 独立设备 Agent 和板级固件，能力随目标配置。见 [ESP32 实现与验证](docs/esp32.md)。 |
| Windows | 仓库已有 Dunlin Command 的 Windows 入口和核心平台适配。Dunlin Copilot 的 Windows 目录预留给原生界面。见 [Windows 开发状态](docs/windows.md)。 |

macOS 预发布版已在 macOS 27.2.1 上用真实模型验证流式聊天、停止后续问、项目文件读写审批、文件回退和待审批时异常退出后的恢复。macOS 26 实机首次安装、全新模型配置及升级仍待验证。任意 Shell 命令需单独配置[工作区来宾](dunlin-copilot/macos/README.md#命令运行环境)。完整验收条件见[发布范围](docs/release-scope.md#github-macos-首发)。

从源码运行 macOS 客户端时，在 Xcode 打开 [DunlinCopilot.xcodeproj](dunlin-copilot/macos/DunlinCopilot.xcodeproj)，选择 **DunlinCopilot → My Mac** 并按 **⌘R**。命令行、独立内核和各平台的构建入口见[构建与开发](docs/build.md)。

## 项目架构

Dunlin Compact 将微内核、运行时装配、插件和平台能力分层。微内核负责上下文、作用域、服务、依赖和事件；Agent 循环与模型协议由插件提供；网络、存储和进程执行由平台层实现。

Dunlin Command 调用共享运行时，负责终端交互和审批呈现。Dunlin Copilot 的 macOS 客户端使用 SwiftUI / AppKit，Ubuntu 客户端使用 GTK 3 / WebKitGTK，两端通过共同的 C 接口处理项目、会话和工具记录。ESP32 客户端复用微内核，由独立的设备 Agent 和板级适配提供设备功能。

```mermaid
flowchart TB
    Command["Dunlin Command · 命令行"]
    Mac["Dunlin Copilot · macOS / SwiftUI"]
    Ubuntu["Dunlin Copilot · Ubuntu / GTK 3 + WebKitGTK"]
    Device["Dunlin Copilot · ESP32 / ESP32-S3"]
    Desktop["desktop · 桌面编排服务"]
    Modules["modules · 独立 C 模块"]
    Runtime["Dunlin Compact · runtime 运行时装配"]
    Plugins["plugins · Agent Loop / 模型协议"]
    Platform["platform · 网络 / 存储 / 进程"]
    Kernel["kernel · C11 微内核"]
    Embedded["设备 Agent / 串口 / IO / ESP-IDF"]
    Hosts["可选 Node / Python 宿主与 DSH 兼容接入"]
    Model["外部模型服务"]
    Command --> Runtime
    Command -. "可选桌面任务接入" .-> Desktop
    Mac --> Desktop
    Ubuntu --> Desktop
    Desktop --> Modules
    Desktop --> Runtime
    Desktop --> Hosts
    Runtime --> Plugins
    Runtime --> Platform
    Plugins --> Kernel
    Platform --> Model
    Device --> Embedded
    Embedded --> Kernel
    Embedded --> Model
```

独立模块通过明确的 C API 供宿主组合；SwiftUI、解释器和板级业务不进入微内核。兼容接入位于独立边界内，按需启用。

## 源码目录

| 目录 | 内容 |
| --- | --- |
| `dunlin-compact/kernel/` | C11 微内核：上下文、作用域、服务、依赖与事件 |
| `dunlin-compact/runtime/` | 配置、运行时装配和共享调用入口 |
| `dunlin-compact/plugins/agent/` | Agent Loop 和工具回合调度 |
| `dunlin-compact/plugins/model/` | 模型接口实现及各服务商协议适配 |
| `dunlin-compact/platform/` | 网络传输、会话存储、工具执行和操作系统适配 |
| `dunlin-command/` | 命令行组件，`src/` 包含命令入口、终端交互、显示和审批策略 |
| `dunlin-copilot/macos/` | Xcode 工程与配置，`Sources/DunlinApp/` 包含原生界面，`Sources/CDesktop/` 导入共享 C 接口 |
| `dunlin-copilot/linux/` | Ubuntu GTK 3 / WebKitGTK 客户端、Xorg / Wayland 测试和 Debian 打包 |
| `dunlin-copilot/esp32/` | 设备 Agent、串口、IO 和 Python 适配，`esp32/` 子目录包含 ESP-IDF 板级工程 |
| `dunlin-copilot/windows/` | 原生 Windows 客户端预留目录，仅含说明 |
| `dunlin-copilot/assets/` | 客户端共享图标资源 |
| `desktop/` | 桌面 C 编排、来源存储、项目与会话管理 |
| `modules/` | 可独立组合的身份、上下文、技能、知识、索引、附件、工具记录、轨迹与文件历史等 C 模块 |
| `include/dunlin/` | 公开 C 头文件，`compact/` 为运行时接口，同级含桌面与独立模块接口 |
| `compat/dsh/` | 固定版本的 DeepSeek Harness 兼容环境与装配接入 |
| `compat/context/` | 可选上下文压缩策略 |
| `hosts/` | 可选 Node / Python 扩展宿主 |
| `catalogs/` | DSH 插件目录、测试固定版本和目录源样例 |
| `config/` | 运行时与模型配置样例 |
| `scripts/` | 构建、打包和验证入口 |
| `tests/` | 内核、运行时、协议、工具、宿主与设备回归 |
| `docs/` | 架构、接口、协议与平台说明，`assets/` 保存文档资源 |
| `vendor/` | 随仓库分发的部分第三方源码、许可和构建依赖固定版本 |
| `docker/` | 容器构建与运行环境 |
| `.agents/skills/` | 项目维护与验证技能 |

公开克隆包含源码、构建资源、测试和文档。构建可在本地生成 `build/` 和 `dist/`。仓库内运行状态、验收报告和台账分别保存在维护者本地的 `runtime-data/`、`reports/` 和 `validation/`。原生 macOS App 默认使用 `~/Library/Application Support/Dunlin C`。

## 源码实现的能力

| 功能层 | 当前能力 |
| --- | --- |
| 微内核 | Context / Scope、服务注册与依赖、插件生命周期、事件分发和可撤销资源 |
| Agent 运行时 | 模型与工具循环、参数校验、预算、取消、审批、检查点和会话恢复；外部效果不明时阻止自动重放 |
| 模型接入 | Chat Completions、Responses、Anthropic Messages、Ollama 原生 API 与 Gemini GenerateContent 的选定协议能力，见[模型协议](docs/model-protocol.md) |
| 工具 | 文件读写、命令与进程执行、计算及受限 HTTP 请求，结合宿主权限策略执行 |
| 命令行 | 单次任务、交互对话、显式续聊、多模型配置、结构化结果和执行事件 |
| 桌面 | 原生聊天与项目界面、模型配置、文件引用、工具记录、历史索引及可选扩展接入 |
| 独立模块 | 身份与上下文管理、技能快照、知识记录、附件存储、执行轨迹和文件历史；各模块按宿主组合接入 |
| 设备 | ESP32 / ESP32-S3 串口与板级 IO、远程模型调用和有界对话记忆；具体能力随目标固件组合 |
| Harness 兼容 | 固定版本的来源与行为对照，以及独立的可选宿主接入；逐步扩展兼容范围 |

macOS 和 Ubuntu 共享聊天、项目、协作调度及扩展服务。各平台的功能验收范围见[发布范围](docs/release-scope.md)。

## 开发状态与插件清单

macOS 和 Ubuntu 中的语音及视频通话仍为实验功能，真实设备、实时模型和回看流程待验证。

社区索引与项目维护清单参见 [商店与同步](docs/stores.md)。目录同步只更新列表，不执行远程安装命令；DSH 兼容范围仍按插件逐项验证。
