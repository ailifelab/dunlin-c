# Dunlin Command（CLI）

Dunlin Command 是 Dunlin C 的命令行外壳，与 Dunlin Compact 核心共用同一份 Agent Loop
和工具实现。它是跨平台共享部分，可运行在 macOS、Ubuntu 18.04/24.04（含 Jetson Nano）
以及其他具备 POSIX 环境的系统上。ESP32 平台使用同一份 kernel.c，但不装配完整 CLI。

命令行界面以精美的终端排版为目标，支持中文（简体/繁体）、英文、日文等常见语言的
显示和输入。全角字符对齐、多字节退格和 emoji 组合的实际效果仍需按终端验收。libedit 提供行编辑能力，
历史不落盘。显示宽度和换行以实际终端宽度为准，不固定列数。

## 版本 0.2.11

新开一个终端进程默认创建独立会话。仅显式 `--session ID`（启动脚本也兼容位置参数 ID）才续聊；权限授权不随持久会话恢复。

```sh
/Users/sherard/workspace/ailifelab/dunlin-c/scripts/qwen-chat.sh --mac
# Linux ARM64 Ubuntu 18.04
/Users/sherard/workspace/ailifelab/dunlin-c/scripts/qwen-chat.sh --linux
# Linux ARM64 Ubuntu 24.04
/Users/sherard/workspace/ailifelab/dunlin-c/scripts/qwen-chat.sh --noble
```

`dunlin help`、`dunlin --help`、`dunlin -h` 不要求配置或模型连接。在对话中输入 `/help` 查看命令：

| 命令 | 实际作用 |
| --- | --- |
| `/pwd` | 完整、实际解析后的工具工作目录 |
| `/files` | 该目录实际存在的前 100 个条目的完整路径 |
| `/last` | 本进程最后执行工具的名称、实际参数、状态和输出 |
| `/permissions` | 当前模式、默认选择及本进程授权 |
| `/permissions reset` | 撤销所有本进程授权 |
| `/permissions yes` / `/permissions no` | 改变审批回车默认值 |
| `/tool NAME REQUEST` | 仅对这一轮要求指定工具；保留通用循环的一次漏调纠正机制 |
| `/q`、`/quit`、`/exit`、Ctrl-D | 退出 |

这些本地指令不请求模型，不写入模型会话。管道输入中的同名文本继续作为普通用户输入。默认 stdout 显示自然语言结果；显式 `--json` 输出结构化结果，`--events` 输出事件和结果。提示、帮助、审批与可选公开推理内容走 stderr。多模型与显示配置见 [shell-models.md](shell-models.md)。

交互编辑使用系统 libedit，支持中文、emoji、Backspace、Delete、左右箭头、Ctrl-A/E、Ctrl-U（删除光标之前内容）、Ctrl-W 和本进程内输入历史。历史不另存到文件。输入提交后仍受消息字节上限和 UTF-8 校验。测试覆盖普通中英文和 emoji；没有宣称任意复杂 Unicode 字素簇或所有终端仿真器都已验证。[libedit API](https://man.netbsd.org/editline.3)

## 只读与审批

`dunlin --config FILE models` 离线列出该 Compact 配置的模型别名、模型 ID、协议和当前
选中项；也可用 `--model ID` 检查一次性选择，不改配置或聊天。输出与 `/models`
共用 Compact 模型清单，不含地址、凭据或密钥环境变量名称。该命令不打开桌面账号库、
不发起登录和服务商目录请求，不等同于共享桌面服务商管理或账号授权命令。

Ubuntu Copilot 安装包提供 `/usr/bin/dunlin` 和匹配的共享 SDK。自行构建时，
使用单独的 `BUILD` 并将 `DESKTOP_SDK` 指向可信、匹配的
`libdunlin-desktop.so.1` 所在目录来构建桌面接入版 Command。
`dunlin --desktop-data /绝对/桌面根 providers` 通过共享 C 只读接口读取当前选中身份；
GUI 可以继续持有写租约。它不读 Compact 配置，不创建身份或写入 SQLite，不联网，
只返回公开服务商、模型、身份 ID 和配置 revision；不输出 endpoint、凭据引用、
连接诊断或凭据。身份切换导致两次读取不一致时拒绝输出；不提供写入或账号授权。

桌面接入版 Command 还可连接当前选中身份的在线原生宿主。

```sh
dunlin --desktop-data /absolute/desktop-root catalog
dunlin --desktop-data /absolute/desktop-root start PROVIDER MODEL REQUEST_ID '任务说明' [PROJECT_ID]
dunlin --desktop-data /absolute/desktop-root status TASK_ID [OFFSET [LIMIT]]
dunlin --desktop-data /absolute/desktop-root cancel TASK_ID
dunlin --desktop-data /absolute/desktop-root continue TASK_ID CONTINUATION_REQUEST_ID
dunlin --desktop-data /absolute/desktop-root followup CHAT_ID REQUEST_ID '新消息' [ask|none]
dunlin --desktop-data /absolute/desktop-root --terminal-approval start PROVIDER MODEL REQUEST_ID '任务说明' PROJECT_ID
dunlin --desktop-data /absolute/desktop-root review TASK_ID
dunlin --desktop-data /absolute/desktop-root owner
```

`PROVIDER` 可用公开服务商 ID 或路由编码，`MODEL` 是该服务商的模型 ID。宿主解析已保存的
模型配置和凭据，返回持久任务 ID，随后用 `status` 查询结果。指定项目时请求逐次原生审批，
省略项目则禁用工具。重复提交同一个 `REQUEST_ID` 和相同内容返回同一任务，改变内容会拒绝。
连接中断导致提交未确认时，查询或复用原请求 ID，避免创建第二份任务。`continue` 仅接续明确的
`waiting_budget`，保持原聊天、模型和项目，续接使用新的稳定请求 ID。unknown 或 interrupted
需要在原生客户端核对。 `followup` 使用当前身份内已有聊天的 ID，例如原任务状态的
`chat_id`，沿用其模型、项目和工作区，保留本地草稿和未发送附件。默认 `none`；
显式 `ask` 仍由桌面宿主与聊天权限决定逐次审批。未完成、归档或有未确认效果的聊天
需要先在桌面处理。GTK 验收覆盖 Ubuntu 18.04 和 24.04 AMD64 的隔离 X11 环境。

`--terminal-approval` 显式选择在命令行逐次审批。它也可用于 `followup … ask`。
提交后，在交互式终端对返回的任务 ID 运行 `review`。终端显示工具及完整参数，
输入 `y` 或 `yes` 只批准当前调用，回车或其他答复拒绝。每次等待最多 120 秒；
断开正在审批的连接或取消任务会拒绝未决定的调用。MCP 和普通桌面任务继续使用原有审批流程。
在线宿主负责校验权限、记录决定并执行工具。

关闭桌面应用后，可在终端运行 `owner`，由该进程持有当前身份的写租约并处理 Command 请求。
在另一个终端使用 `start`、`followup`、`status`、`cancel` 或 `review`。后台宿主的工具调用
使用显式终端审批。它通过已有模型配置和系统凭据读取接口运行，锁定或不可用的凭据需要回到桌面处理。
按 Ctrl-C 或发送 SIGTERM 停止宿主，释放租约后可重新打开桌面。重启后可查询旧任务，同一个请求 ID
仍指向该任务。硬中断的任务进入待核对状态。

长结果通过 `status` 的字节 `OFFSET` 和 `LIMIT` 分页读取，使用返回的 `next_offset` 继续，
直到 `has_more` 为 false。偏移必须落在 UTF-8 字符边界；单页最多 16384 字节。

CLI 默认 `--permissions read-only`。标准 `read_file` 本来就是工作区内只读工具，无需审批。命令字符串只在能解析为字面参数、固定系统程序时自动执行：date（查询形式）、pwd、uname、sw_vers、ls（当前目录及有限显示选项）、echo、printf，以及只允许单个 HTTP(S) GET URL 的 curl。curl 自动执行关闭用户 curlrc、URL glob，限制协议；不接受写文件、上传、请求头、重定向跟随或关闭证书验证选项。自动执行使用固定系统程序，避免 PATH 中的同名程序替换。

管道、重定向、变量/命令替换、解释器代码、安装、写入、未知选项和无法确定的命令继续询问。`cat` 等任意路径的 shell 读取也保守询问，工作区文件可使用 `read_file`。这不是完整安全沙箱，也不能证明远端 GET 没有服务器副作用。shell 的工作目录不是文件访问隔离边界。

审批中 `y` / `yes` 允许一次；`n` / `no` 拒绝；`a` / `all` / `session` 允许这个工具在**本次 CLI 进程中的全部参数**，不会扩大到另一个工具。该选择适合信任当前任务时减少重复询问，仍可能授权后续高风险命令。`/permissions reset` 撤销；重启必定清除，即使指定原会话 ID。

`[yes/No]` 表示回车拒绝（默认）；`[Yes/no]` 表示回车允许一次，可通过 `--approval-default yes` 或 `/permissions yes` 显式选择。非交互的未知/高风险操作始终拒绝；不会因默认 Yes 而批准。使用 `--permissions strict` 恢复原来的标准工具审批行为，shell/exec 每次均询问（除非显式授予本进程工具权限）。

## 实际目录与脚本

Mac 启动脚本读取正式配置的 workspace，目前为 `/Users/sherard/workspace/ailifelab/dunlin-c/dunlin-trial/work`。Linux CLI 的 `/trial/work` 映射同一个宿主目录；启动器展示两端路径。配置、镜像根文件系统仍只读，**该工作目录挂载改为可写**，允许获批工具保存文件。会话目录单独可写。

`python3 -c '...'` 等内联代码并不自动产生 `.py` 文件。旧对话执行的是内联算术，因此不能据此寻找所谓脚本；模型声称的 `/var/folders/xx/...` 没有工具证据。以 `/last` 和 `/files` 为准。保存脚本时使用 `write_file`（须审批），再用 `read_file` 或实际执行结果核验。工具说明附带真实 workspace，要求仅报告观察到的文件路径；模型仍可能漏调或口头承诺，CLI 不把它当作文件存在的证明，可用 `/tool write_file ...` 明确要求执行。

## macOS 上的 Swift Package 构建

在含有普通 `Package.swift` 文件的工作区根目录中，可以通过 `shell` 单独调用系统的 `xcodebuild`，也可以通过 `exec` 调用 `/usr/bin/xcodebuild` 并传入字面参数。例如：

```sh
xcodebuild -scheme App -destination 'platform=macOS' -derivedDataPath derived build > build.log 2>&1 && derived/Build/Products/Debug/App
```

将 `App` 换成项目的 scheme。同时省略 `-destination` 和 `-sdk` 时使用本机 macOS；可通过 `xcodebuild -scheme App -showdestinations` 查询可用目的地。省略 `-derivedDataPath` 时，输出在 `.dunlin-xcode/DerivedData`。显式输出须为工作区的直接子目录，日志须为根目录下的 `.log` 文件。首次使用时由 Dunlin 创建，后续构建会核对身份再复用。如果系统清理了登记记录，可选择新输出路径。Shell 支持示例中的日志重定向和成功后执行产物，其他开发步骤可单独调用工具。

Dunlin 在启动构建进程前施加离线沙箱，覆盖包清单、编译器和同一调用内启动的产物。源码、包元数据和其他已登记工作区只读。构建可写入指定输出、私有缓存、受限的系统编译临时文件和显式指定的日志。需要下载的依赖须提前准备。此模式为该次 Xcode 进程设置清单开关，使用 Dunlin 的构建权限模型；用户的 Xcode 全局偏好保持原值。

## 分层

编辑器、帮助、本地指令、只读命令政策、授权缓存和显示全部在 `dunlin-command/src/`。libedit 只链接 CLI 与其政策测试，不链接 libdunlin.a / libdunlin-kernel.a 或 C 嵌入宿主。CLI 复用标准工具适配和原 Agent Loop，没有独立 Agent 实现。

公开 C API 仅新增借用的 `dunlin_workspace()` 数据查询，以及 `dunlin_turn_with_tools(..., adapter)` 通用宿主装配入口；NULL adapter 沿用注册服务。既有调用、权限服务和事件语义保持。适配器由受信任宿主提供，生命周期覆盖一次调用，schema/check/call 遵守 ah_tool_service 契约；不允许在调用中并发变更或卸载。其他宿主可自行选择政策，不继承 CLI 的自动审批或授权。

默认 CLI 对 read_file/write_file 的 path 若出现成对的额外围绕引号，会返回具体参数错误给既有 Loop，最多纠正一次；不默默改名。实际 JSON 字符串的引号语法不受影响；文件正文保留原样。strict 模式及 C 宿主沿用原工具路径契约。

## 命令引号与程序路径

shell.command 是 shell 源码，不是再次编码的 JSON 字符串。整条源码被引号变成一个不存在的程序名时，默认 CLI 返回具体参数错误，进入已有的一次纠正；不会偷偷去掉引号。真实存在的带空格可执行路径、参数内部引号仍可使用。

字面简单命令确认退出 127，且未观察到其程序时，CLI 在原退出码和错误后附上实际检查到的同名/数字版本路径（若输出空间允许）。候选查找只做文件元数据检查，没有执行候选；只覆盖有限 PATH/系统目录，不代表列出所有安装软件，也不保证候选版本语义相同。模型决定下一条参数，再经正常校验/审批。管道等无法可靠解析的语句不据此推断缺失的程序。

纠正额度仍与现有参数/执行错误流程共用，每回合最多一次；第二个坏提议明确失败。strict 模式与 C 宿主不继承这项 CLI 政策。程序实际能否运行仍取决于目标环境：Mac 的 Python 不会自动出现在 Linux 容器中。

0.2.12 的模型格式恢复和执行修复属于 Loop 插件，见 [运行库契约](runtime.md)。Qwen 配置改为一般编程 Agent 指令，并把 max_rounds 从 6 调到 12，允许修改/诊断/修复/四组运行；并发、256 输出 token、8192 上下文及其他限制保持。当前配置含请求级 oMLX 模板覆盖，需要 0.2.12+ 客户端；新型恢复检查点不能降级交给旧 CLI。

## 固定开发容器

`scripts/qwen-chat.sh --linux` 与 `--noble` 复用固定的可读写 Ubuntu 24.04 容器 `dunlin-agent-dev`。
容器内以 root 执行，允许安装开发依赖。工作区挂载自 `dunlin-trial/work`，软件、HOME 和会话保留在容器中。
模型配置为 `dunlin-trial/qwen-dev.json`，凭据沿用原 env 文件。首次初始化安装编译依赖。
`scripts/qwen-chat.sh --linux --update` 在同一容器编译当前源码并原子替换 CLI，保留容器 ID 和安装内容。
退出聊天不会删除容器。删除该容器会删除容器内软件和会话，应先备份。
默认 Linux 入口由临时只读 Bionic 改为固定可读写 Noble，依据用户要求支持长期开发和软件安装。
未知外部效果检查点仍需检查，不可将 pending 删除来自动重试安装。已安装路径不等于版本核验。

## 安装追问与运行状态

紧邻安装请求的“那 node 呢？”、“那么 wget 呢？”会在模型请求视图中解析为继续安装该软件并核验版本。
原始用户消息仍保留在会话日志。独立查询、否定安装、无关话题和带额外命令的文本不会由该规则展开。
解析后的安装追问若立即重复已成功完成的同一 shell 步骤，提议在执行前被拒绝，使用已有的一次提议纠正机会继续。
新用户回合仍有自己的调用，不将上一回合的调用当作重复。

普通终端在工具开始时显示执行状态；长工具约每 5 秒显示已运行秒数与收到的输出字节数，静默进程也更新。
模型等待阶段约每 5 秒显示本轮等待时间。它们是执行观测，完成比例没有估算。
JSON events 对应 exec.progress 和 model.progress；普通 --json 仍只输出最终结果。
审批等待仍显示审批提示，批准前不会执行命令。状态事件不替代最终退出码、取消、超时或未知结果检查。

已解析的安装追问还会检查工具结果中的版本核验。仅说“现在检查版本”会触发一次必需工具纠正，不会作为成功收尾。
核验接受目标程序名或带路径的同名程序，以独立 shell 命令执行 --version 或 -v，退出码必须为 0 且输出非空。
版本结果需要是当前任务最后一条工具结果，避免后续安装覆盖已核验的状态；管道、条件跳过或 echo 模拟文本不作为版本执行证明。
明确的命令失败仍可解释为 failed，审批拒绝、取消、超时和 pending 继续沿用原契约。

交互壳仅将 `/` 开头（可带前导空白）的输入视为本地命令。未知 `/命令` 在本地报错，不发给模型；裸写 `help`、`quit`、`exit` 等均是自然语言。命令行子命令 `dunlin help` 和管道输入规则保持不变。
