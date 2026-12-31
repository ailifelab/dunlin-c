# Dunlin Copilot · macOS

在 Xcode 打开 `DunlinCopilot.xcodeproj`，选择共享 Scheme **DunlinCopilot** 与 **My Mac**，然后按 **⌘R**。Xcode 从当前工作树编译并使用本机项目的 DerivedData 启动。启动使用现有 `org.dunlin.desktop` 应用身份和 `~/Library/Application Support/Dunlin C` 数据根。普通运行没有隔离数据参数；自动化夹具需要独立状态时可显式传入 `--data-dir`。

Xcode 使用 Debug 运行。Release 是同一 target 和同一源码的优化配置。签名从 Xcode 项目本地设置或未入库的 `Configuration/Signing.local.xcconfig` 读取。使用同一稳定签名可以沿用已有钥匙串授权；缓存清理不涉及钥匙串、账号、聊天或工作区。

## 签名身份与描述文件

`dunlin-copilot` 是项目目录名，工程没有要求同名的独立证书。Debug 采用 Apple Development 和自动签名。站外发行时，Copilot 与 Command 共用同一团队的 Developer ID Application 证书，各自使用授权给 `org.dunlin.desktop` 和 `org.dunlin.command` 的发行描述文件。完整发行步骤见[构建与验收](../../docs/desktop.md#构建与验收)。

在本机的 `Configuration/Signing.local.xcconfig` 中，用 `PROVISIONING_PROFILE_SPECIFIER[config=Release]` 选择已安装的 Copilot 发行描述文件 UUID，用 `DUNLIN_COMMAND_PROFILE[config=Release]` 指定 Command 发行描述文件的绝对路径，可用 `$(HOME)` 表示用户主目录。两个配置都读取本机文件，务必保留 Release 条件。授权续期时在本机更新 UUID 和文件路径。不要将团队标识、描述文件或证书写入共享工程。

同一目标用 Developer ID Application 直接构建 Release 时，资源阶段先核对两个应用标识、证书、团队、有效期和授权组，签好内嵌命令、项目命令、桥接程序、Worker 及原生扩展，再重新计算资源摘要。Xcode 最后签署主应用。构建需要访问时间戳服务。再次构建会验证原有 Command 的来源，遇到不匹配的宿主会停止。Debug 仍走自动开发签名。

可以用 `python3 -B tests/macos_release_signed.py "<应用绝对路径>" "<Copilot 描述文件绝对路径>" "<Command 描述文件绝对路径>"` 只读核对完整产物。独立分发脚本仍需要干净的中间包，不能对已嵌入描述文件的 Xcode 成品再次执行。直签验收不包含公证或导出。

直接分发遵循[macOS 正式发布检查](../../docs/release-scope.md#macos-正式发布检查)。应用 ZIP 和签名 DMG 分别取回 Apple 原始日志。每次装订前阻断任何警告，装订后复核原始回执与本地签名。即使状态为 `Accepted`，归档解包警告仍会阻止发布。

遇到找不到证书时，先在启动 Xcode 的登录用户环境中只读执行 `security find-identity -v -p codesigning`。受限进程或临时 `HOME` 下的结果可能为空。需要隔离试用数据时，使用 `DunlinCopilot-Acceptance` 方案，隔离参数只传给运行中的应用。若手动签名提示缺少描述文件，另查当前团队、应用标识、授权和 Release 的描述文件选择。不要仅凭隔离查询为空重建证书。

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

若 Xcode 升级后出现 `Native dependency cache sdk mismatch` 或 `compiler mismatch`，在仓库根目录用相同 Xcode 的 `xcrun --show-sdk-version`、`xcrun clang --version` 对照 `build/native-deps/macos26/manifest.json` 中的 `key`。清理 DerivedData 不会刷新这份缓存。确认只有工具链变化、旧清单和文件完整且没有构建占用后，将 `build/native-deps/` 下的 `macos26`、`objects` 和 `sources` 一起移到新的专属备份目录，保留 `downloads`。运行 `sh scripts/build-macos-native-deps.sh` 重建，再用 `sh scripts/build-macos-native-deps.sh --cache-only` 复核后重新 Build。回退时先切回原工具链，把新输出另存，再原样放回备份。不要改写清单或忽略摘要失败。

正常 Xcode 构建在应用包之外组装固定的 DSH 资源并生成清单。组装完成后，C 工具以目录替换更新构建缓存及 `ExtensionAssets`。增量构建只打包本次生成的文件，组装中断时保留上一次完整资源。npm 和浏览器编译仍用固定版本的现有工具链。

浏览器依赖的许可证索引与文件由 C 打包工具生成。工具逐个核对锁定版本与已安装版本。锁文件标记为可选的依赖可以缺席；缺少必需包、版本不匹配或许可证符号链接会阻止发布。

## 聊天工作区与工具

普通聊天可在输入区设置、更换或清除自己的工作区。项目聊天沿用该聊天已确认的
目录绑定。工作区可用时，模型可以直接列出目录和读取文件。相对路径和绑定目录
下的规范绝对路径都可用于只读文件工具。文件修改和命令仍受各自的授权规则约束。
目录列表、普通文件内容与搜索由工作区文件工具直接读取。无需逐次授权。macOS 的字面 `pwd`、`ls`（支持 `-a`、`-l` 及其组合）和单文件
`cat` 也可进入此路径，返回有界的工作区结果。当前源码还支持单文件 `head` 的行数或
字节数预览、`rg` 的基本搜索和递归 `grep`。这些命令调用同一个工作区搜索器，返回
结构化结果，使用该搜索器的忽略规则和大小上限。递归 `grep` 使用字面搜索词或通过
`-E` 传入扩展正则。模型不会从这些工具收到常见凭据路径，
如 `.env`、`.ssh`、私钥和凭据文件。普通文件中的敏感文本无法仅凭路径识别。
管道、重定向、动态参数和脚本仍适用命令隔离及审批策略。

### 命令执行环境

「设置 → 命令执行环境」显示本机项目命令组件的签名核验结果。重新检查不会授予权限或执行命令。缺件或签名失败时请重新构建或安装完整客户端，已被阻止的命令不会自动重跑。

宿主按当前身份、聊天权限和项目绑定派发命令。命令子进程保留 App Sandbox，修改先写入隔离工作树，宿主核验项目版本后再提交。macOS 不提供新建后台命令任务。

在终端验证项目 Shell 时，使用 Xcode Debug 产品中的 `Dunlin Copilot.app/Contents/MacOS/dunlin`。单独运行构建目录里的 C 可执行文件时，宿主没有配套的签名助手，工具可能显示 `unsupported_host`。若同一应用只在受限执行环境里失败，先在普通登录环境核对签名与 `command-environment-status`，保留全部签名和沙箱检查。

已有 Debug 构建和验收项目时，在仓库根目录执行下列命令。将 `$APP` 指向 Xcode 当前的 Debug 应用，每次指定新输出目录。

```sh
python3 -B tests/macos_command_signed_dialog.py "$APP" "build/signed-dialog-$(date +%Y%m%d-%H%M%S)"
```

脚本在 `build/macos-acceptance/isolated` 内临时建档，使用本机回环服务和现有签名程序，检查实际文件、拒绝、取消、恢复与审批策略。它只链接临时测试库，不签名、不打包。退出 0 表示两组用例通过且核对的源码匹配。退出 2 且 `status.json` 中 `installed=pass` 表示现有程序通过，当前源码仍待复验，差异列在 `inputs.json` 的 `unmatched`。若签名或测试失败，请检查终端和对应日志。

默认数据根为 `~/Library/Application Support/Dunlin C`，`--data-dir` 使用独立数据根。
