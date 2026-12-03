# Dunlin Copilot · macOS

在 Xcode 打开 `DunlinCopilot.xcodeproj`，选择共享 Scheme **DunlinCopilot** 与 **My Mac**，然后按 **⌘R**。Xcode 从当前工作树编译并使用本机项目的 DerivedData 启动。启动使用现有 `org.dunlin.desktop` 应用身份和 `~/Library/Application Support/Dunlin C` 数据根。普通运行没有隔离数据参数；自动化夹具需要独立状态时可显式传入 `--data-dir`。

Xcode 使用 Debug 运行。Release 是同一 target 和同一源码的优化配置。签名从 Xcode 项目本地设置或未入库的 `Configuration/Signing.local.xcconfig` 读取。使用同一稳定签名可以沿用已有钥匙串授权；缓存清理不涉及钥匙串、账号、聊天或工作区。

使用私有 Data Protection Keychain 时，Xcode 需为 `org.dunlin.desktop` 配置匹配团队和
签名证书的 macOS 描述文件。构建后的 `com.apple.application-identifier` 应为该团队的精确
应用标识。配置完成后，可在「服务商」中迁移已有凭据或 DeepSeek 登录。Command 的共享访问组
使用各自获授权的描述文件。见 [权限与凭据策略](../../docs/permissions.md)。

## 工程布局

| 目录 | 职责 |
| --- | --- |
| `DunlinCopilot.xcodeproj/` | 唯一 app target、共享 Scheme、自动同步的 Swift 文件组和 Resources 构建阶段 |
| `Configuration/` | xcconfig、Info.plist、entitlements |
| `Sources/DunlinApp/App/` | SwiftUI 应用入口、外观和欢迎页 |
| `Sources/DunlinApp/Chat/` | 消息、编辑区、附件和聊天显示 |
| `Sources/DunlinApp/Workspace/` | 工作区状态、项目和侧栏 |
| `Sources/DunlinApp/Agent/` | Agent、授权、工具记录和运行轨迹 |
| `Sources/DunlinApp/Providers/` | 模型、服务商和账号 |
| `Sources/DunlinApp/Knowledge/`、`Extensions/`、`Settings/` | 知识、扩展和设置 |
| `Sources/DunlinApp/Platform/` | 原生钥匙串、身份、文件历史、截屏和媒体适配 |
| `Sources/CDesktop/` | Clang 模块映射，直接导入根目录的公开 C 头文件 |
| `../assets/` | Xcode Resources 引用的 app 图标源文件 |

添加 Swift 文件时直接放入相应功能目录，Xcode 自动同步。共享 C 组件由项目构建阶段从工作树编译，产物写入仓库的 `build/desktop/xcode-Debug` 或 `build/desktop/xcode-Release`，应用链接参数与构建阶段共用该路径。原生图标由 Xcode Resources 阶段加入，命令客户端、Worker、扩展资源和许可证由资源脚本装入当前构建。公共 C 实现仍由各自核心、插件、桌面和模块目录维护。

Xcode 的 C 构建阶段先校验本地 json-c 和 OpenSSL 缓存。校验器由 C11 编译并使用系统 SQLite 读取清单，核对固定输入、编译器和全部文件摘要。缓存缺失时由现有固定版本构建脚本生成，生成后用同一个 C 校验器检查。清单不完整或文件发生变化时，构建停止并保留现场。

正常 Xcode 构建在应用包之外组装固定的 DSH 资源并生成清单。组装完成后，C 工具以目录替换更新构建缓存及 `ExtensionAssets`。增量构建只打包本次生成的文件，组装中断时保留上一次完整资源。npm 和浏览器编译仍用固定版本的现有工具链。

浏览器依赖的许可证索引与文件由 C 打包工具生成。工具逐个核对锁定版本与已安装版本。锁文件标记为可选的依赖可以缺席；缺少必需包、版本不匹配或许可证符号链接会阻止发布。

## 聊天工作区与工具

普通聊天可在输入区设置、更换或清除自己的工作区。项目聊天沿用该聊天已确认的
目录绑定。工作区可用时，模型可以直接列出目录和读取文件。相对路径和绑定目录
下的规范绝对路径都可用于只读文件工具。文件修改和命令仍受各自的授权规则约束。
目录列表、普通文件内容与搜索由工作区文件工具直接读取。无需逐次授权，也无需
独立虚拟机。macOS 的字面 `pwd`、`ls`（支持 `-a`、`-l` 及其组合）和单文件
`cat` 也可进入此路径，返回有界的工作区结果。当前源码还支持单文件 `head` 的行数或
字节数预览、`rg` 的基本搜索和递归 `grep`。这些命令调用同一个工作区搜索器，返回
结构化结果，使用该搜索器的忽略规则和大小上限。递归 `grep` 使用字面搜索词或通过
`-E` 传入扩展正则。模型不会从这些工具收到常见凭据路径，
如 `.env`、`.ssh`、私钥和凭据文件。普通文件中的敏感文本无法仅凭路径识别。
管道、重定向、动态参数和脚本仍适用命令隔离及审批策略。

### 命令运行环境

「本机用户」选择聊天、配置和授权记录归属。「设置 → 命令运行环境」管理执行任意
Shell 命令所需的独立 macOS 虚拟机。如果命令因缺少环境而未运行，可从聊天提示打开
设置。完成模板准备后，选择「选择已准备好的目录」，然后重新打开应用。过去被阻止
的命令不会自动重跑。

模板目录须由当前 macOS 用户拥有，权限为 `0700`，与聊天数据位于同一卷，且与实际
工作区不重叠。未登记目录时，应用检查数据根下的 `workspace-guest-template`。
默认数据根为 `~/Library/Application Support/Dunlin C`，`--data-dir` 使用独立数据根。

首次准备由维护者在 Apple Silicon 上完成。使用与本机兼容的 Apple macOS 恢复镜像，
以已验证的构建命令（本地记录）
编译并签名安装器和离线控制台。验收报告归档的 `build-install.zsh` 给出编译和真实安装
命令。控制台以 `--open 模板目录 2 4294967296 --media 离线介质目录` 打开已安装模板。
在虚拟机中完成 macOS 首次设置并安装离线工作区服务包，再从虚拟机内正常关机。此后
可在应用设置里登记该目录。设置页的模板加载状态只表示通过初步检查。只有实际运行
命令才能验证模板、服务和可用性。包内扩展 Worker 供 Workflow、PTC 和 Python 扩展使用。
