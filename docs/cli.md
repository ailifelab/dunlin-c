# Dunlin Command（CLI）

要使用和 Copilot 一致的项目、会话、工具和审批，请从[桌面模式](#与-copilot-共享桌面数据)开始。`--config` 走独立的 Compact 配置。已有会话可参考[连续对话、已保存审批、归档和授权管理](q21-desktop.md)。

Dunlin Command 是 Dunlin C 的命令行外壳，与 Dunlin Compact 核心共用同一份 Agent Loop
和工具实现。它是跨平台共享部分，可运行在 macOS、Ubuntu 18.04/24.04（含 Jetson Nano）
以及其他具备 POSIX 环境的系统上。ESP32 平台使用同一份 kernel.c，但不装配完整 CLI。

终端支持中文（简体/繁体）、英文、日文等常见语言的
显示和输入。全角字符对齐、多字节退格和 emoji 组合的实际效果仍需按终端验收。libedit 提供行编辑能力，
历史不落盘。显示宽度和换行以实际终端宽度为准，不固定列数。

## 交互式会话

以下示例从仓库根目录运行。

新开一个终端进程默认创建独立会话。仅显式 `--session ID`（启动脚本也兼容位置参数 ID）才续聊；权限授权不随持久会话恢复。

```sh
./scripts/qwen-chat.sh --mac
# Linux ARM64 Ubuntu 18.04
./scripts/qwen-chat.sh --linux
# Linux ARM64 Ubuntu 24.04
./scripts/qwen-chat.sh --noble
```

`dunlin help`、`dunlin --help`、`dunlin -h` 不要求配置或模型连接。在对话中输入 `/help` 查看命令：

| 命令 | 实际作用 |
| --- | --- |
| `/pwd` | 完整、实际解析后的工具工作目录 |
| `/files` | 该目录实际存在的前 100 个条目的完整路径 |
| `/last` | 本进程最后执行工具的名称、实际参数、状态和输出 |
| `/models`、`/model [ID]` | 查看配置、查看或切换当前进程使用的模型 |
| `/reasoning [on\|off]`、`/effort [LEVEL]` | 控制公开推理显示和模型支持的推理强度 |
| `/permissions` | 当前模式、默认选择及本进程授权 |
| `/permissions mode MODE` | 显式选择当前进程的 `request`、`agent` 或 `full-access` |
| `/permissions reset` | 撤销所有本进程授权 |
| `/permissions yes` / `/permissions no` | 改变审批回车默认值 |
| `/tool NAME REQUEST` | 仅对这一轮要求指定工具；保留通用循环的一次漏调纠正机制 |
| `/q`、`/quit`、`/exit`、Ctrl-D | 退出 |

这些本地指令不请求模型，不写入模型会话。管道输入中的同名文本继续作为普通用户输入。默认 stdout 显示自然语言结果；显式 `--json` 输出结构化结果，`--events` 输出事件和结果。提示、帮助、审批与可选公开推理内容走 stderr。多模型与显示配置见 [shell-models.md](shell-models.md)。

交互编辑使用系统 libedit，支持中文、emoji、Backspace、Delete、左右箭头、Ctrl-A/E、Ctrl-U（删除光标之前内容）、Ctrl-W 和本进程内输入历史。历史不另存到文件。输入提交后仍受消息字节上限和 UTF-8 校验。测试覆盖普通中英文和 emoji；没有宣称任意复杂 Unicode 字素簇或所有终端仿真器都已验证。[libedit API](https://man.netbsd.org/editline.3)

## 给脚本和外部宿主使用的入口

只想使用独立配置和会话时，选 `--config FILE`。要与 Copilot 共享已保存的模型、服务商、聊天与任务时，使用带匹配桌面 SDK 的版本并传入 `--desktop-data DIR`。两条路径共用 Agent 循环，状态域和审批入口各自独立。先用 `dunlin --help` 确认当前二进制是否有 Desktop SDK 命令。

### Compact 单轮输入与历史

```sh
printf '%s\n' '第一行' '第二行' | dunlin --config ./agent.json --session-owner personA --session thread1 --json --stdin run
printf '%s' '继续' | dunlin --config ./agent.json --session-owner personA --session thread1 --events --stdin resume
dunlin --config ./agent.json --session-owner personA sessions
dunlin --config ./agent.json --session-owner personA --session thread1 history
```

- `--stdin` 一直读到 EOF，整段 UTF-8 文本作为同一条消息，保留前后空格和换行。正文中的斜杠命令和 `yes` 不会被当成设置或审批。不能同时给位置参数正文。终端输入、空白消息、NUL、非法编码和超出消息字节限制的输入会失败。`chat` 仍支持原来的逐行管道输入。
- `--session-owner TOKEN` 用于 `run`、`chat`、`resume`、`sessions`、`history`。由宿主提供稳定的非敏感标识，长度为 1 到 64 个英文字母、数字、下划线或短横线。宿主负责认证和分配标识。相同会话名在不同 owner、模型配置或未设置 owner 时分别存放。查询和续聊需要沿用相同配置、模型与 owner。
- `history` 通过 `dunlin_session_events` 读取已提交的事件数组，不恢复执行，也不发送模型请求。内容可能包含用户文本、工具参数和结果，按私有会话数据保管。`--events` 在执行时向 stdout 逐行输出事件和最终结果，普通 `--json` 只输出最终结果。调用方同时检查退出码、状态和实际副作用。

### Compact 配置清单

`dunlin --config FILE models` 离线列出该 Compact 配置的模型别名、模型 ID、协议和当前
选中项；也可用 `--model ID` 检查一次性选择，不改配置或聊天。输出与 `/models`
共用 Compact 模型清单，不含地址、凭据或密钥环境变量名称。该命令不打开桌面账号库、
不发起登录和服务商目录请求，不等同于共享桌面服务商管理或账号授权命令。

## 与 Copilot 共享桌面数据

### macOS 什么时候会请求钥匙串授权

使用免密本机模型无需迁移旧凭据。选择保存 API 密钥时，Dunlin 用系统钥匙串保管密钥。
具备同一访问组的签名版 Command 和 Copilot 可共用已保存的模型凭据。聊天、查询目录、测试连接、
登录后的状态检查和续期、MCP、搜索及凭据的保存和清理都只尝试静默访问。无法静默访问时，
先检查钥匙串是否已解锁和应用签名，再重试。日常操作不会自动迁移或改用旧凭据。
桌面数据目录只隔离项目和会话，不能据此推断钥匙串已隔离。

需要导入旧凭据时，主动运行 `provider-key-migrate ID`、`model-key-migrate ID` 或
`account-migrate deepseek`。在同一前台终端看到提示后输入完整的 `migrate` 并回车，
直接回车即取消。管道、预先输入和 `yes` 都不能确认。仅在确认后读取旧条目时，
macOS 可能请求钥匙串授权。迁移保留旧条目，不覆盖已有的不同密钥。
如未主动发起迁移，请取消意外的授权请求。不要把系统密码填入终端确认提示、模型配置或聊天。

### macOS 从空目录开始

命令行可以独立创建身份、保存模型、添加项目、执行任务和读取历史。示例中的 `dunlin` 指向当前 Debug 应用的 `Contents/MacOS/dunlin`。在空白测试环境中设置 `ROOT` 为仅本人可访问的空目录，`WORK` 为独立的项目目录，两者都使用绝对路径。以下示例假定本机已有无需密钥的 Chat 服务，请替换端口和上游模型名 `wire`。已有数据请先查 `identity-current`、`providers`、`models` 和 `projects`，跳过初始化。

在第一个终端运行以下命令。示例中的版本号只适用于全新的配置。

```sh
dunlin --desktop-data "$ROOT" --identity local identity-init
dunlin --desktop-data "$ROOT" --identity local --revision 0 provider-add lab 验收 chat http://127.0.0.1:8080/v1
dunlin --desktop-data "$ROOT" --identity local --revision 1 model-add lab sample wire 本地模型 1024
dunlin --desktop-data "$ROOT" --identity local project-add demo 验收项目 "$WORK"
dunlin --desktop-data "$ROOT" --identity local owner
```

在第二个终端使用相同的 `ROOT`，将 `TASK_ID` 换成返回的 `data.id`。

```sh
dunlin --desktop-data "$ROOT" --identity local --terminal-approval start lab wire boot-1 '开始验收' demo
dunlin --desktop-data "$ROOT" --identity local wait TASK_ID 30
dunlin --desktop-data "$ROOT" --identity local status TASK_ID
```

- 独立 `owner` 没有图形审批窗口。项目 `start` 需要 `--terminal-approval`。省略后可能已经取得任务 ID，但任务会在调用模型前失败。用 `status` 查看原因，`wait` 退出 0 只说明收到了状态。若状态是 `waiting_approval`，在交互终端执行 `review TASK_ID` 逐项核对。
- 重启 `owner` 后，用 `--chat-permissions followup CHAT_ID boot-2 '读取 sample.txt'` 按会话已保存的策略继续。修改任务内容或审批方式时使用新请求 ID。提交结果不确定时先查原任务，不要换 ID 重发。
- 普通 `ask` 项目默认用受保护的 `shell` 访问文件，`readOnly` 项目提供 `read_file`。用 `messages CHAT_ID` 看可见内容，`actions CHAT_ID` 查工具回执，`grants CHAT_ID` 查审批，`agent-tree PROJECT_ID` 和 `agent-show JOB` 核对子任务。
- 要切换到 Copilot，先停止独立 `owner` 以释放写租约。窗口和 CLI 使用相同数据根和身份时可接续同一份记录。

### 数据根和身份

Ubuntu Copilot 安装包提供 `/usr/bin/dunlin` 和匹配的共享 SDK。自行构建时使用独立 `BUILD`，将 `DESKTOP_SDK` 指向可信且匹配的 SDK 目录。Ubuntu ARM64 使用项目固定的 json-c 0.19 及其 pkg-config 路径，尤其要避免在 18.04 上混入系统旧版。macOS 使用项目已验证的 json-c，版本号相同也需要通过容器释放检查。

桌面根目录必须是绝对路径。`--identity ID` 断言当前选中的身份，既不切换身份，也不打开指定身份的其他目录。建议机器调用每次都带上它。选中身份、目录或版本发生变化时应重新核对。以下示例的 `local`、ID、路径和版本号需要替换成实际值，选项都放在子命令之前。

`--config`、`--permissions`、`--approval-default` 仅供独立 Compact 命令使用。与 `--desktop-data` 混用会在提交前返回 64，即使传入默认值也一样。要查看桌面聊天的实际模式，请运行 `permissions CHAT_ID`。要修改某个聊天，请先关闭占用该身份的写者，再用 `--identity ID permissions CHAT_ID MODE`。要在终端复核本次任务的工具提案，请用 `--terminal-approval`。

### 只读命令

```sh
dunlin --desktop-data /absolute/desktop-root --identity local providers 0 25
dunlin --desktop-data /absolute/desktop-root --identity local models 25 25
dunlin --desktop-data /absolute/desktop-root --identity local model PROFILE_ID
dunlin --desktop-data /absolute/desktop-root --identity local model PROVIDER MODEL
dunlin --desktop-data /absolute/desktop-root --identity local sessions 0 25
dunlin --desktop-data /absolute/desktop-root --identity local session CHAT_ID
dunlin --desktop-data /absolute/desktop-root --identity local project PROJECT_ID
dunlin --desktop-data /absolute/desktop-root --identity local messages CHAT_ID 0 25
```

只读命令通过共享 C 视图读取已提交的数据。GUI 持有写租约时可用，关闭 GUI 后仍可用。不创建身份、不启动 owner、不刷新账户、不查密钥库、不发起模型连接。成功会向 stdout 输出一个 JSON 对象。

| 命令 | 返回值和用途 |
| --- | --- |
| `providers` | 兼容原接口，一次返回 `identity`、`revision`、`providers`、`models` |
| `providers OFFSET [LIMIT]` | 分页服务商摘要，含已设置的 `routeID` |
| `models [OFFSET [LIMIT]]` | 分页模型摘要，`id` 是配置 ID，`model` 是上游模型名 |
| `model ID` | 按配置 ID 查看单条 `profile`，适合编辑前核对，也可查看独立模型 |
| `model PROVIDER MODEL` | 用共享路由解析器按服务商和模型定位，歧义或不存在会失败 |
| `projects [OFFSET [LIMIT]]` | 项目 ID、名称、可用性、策略等公开属性，不含路径、书签和指令 |
| `project PROJECT_ID` | 按 ID 返回单个 `project`，含 `id/name/model/policy/available/revision/chatCount`。`chatCount` 只计未归档会话 |
| `sessions [OFFSET [LIMIT]]` | `chats` 侧栏摘要，含 `id/title/model/project/active/archived/pinned/updated`。未设置的模型、项目为空字符串 |
| `session CHAT_ID` | 在一个已提交的快照中按 ID 精确查找，返回单个 `session`。字段与 `sessions` 的八项摘要相同，含已归档会话，不受列表翻页和排序变化影响 |
| `permissions CHAT_ID` | 当前聊天的已保存 `mode`，不代表某个具体工具调用已获批准 |
| `progress CHAT_ID` | `progress` 含最近运行状态、活动标志和已提交的待办进度 |
| `messages CHAT_ID [OFFSET [LIMIT]]` | 只返回用户与助手的可见正文、序号和已有模型名，省略工具原文、推理、草稿和附件 |
| `actions CHAT_ID [BEFORE_ID]` | 最新 50 条以内的工具记录，含 `stage` 和已有的 `outcome`。按 ID 倒序，`has_more` 为真时用 `next_before` 继续。省略参数、返回正文、诊断和审批详情 |
| `receipts CHAT_ID [BEFORE_ID]` | 文件回执的 `cursor`、授权编号 `grant`、`revision`、`created`、`finished` 和 `state`。状态有 `prepared`、`applied`、`failed`、`unknown` |
| `grants CHAT_ID [BEFORE_ID]` | 授权的 `id`、`status`、`allowed`、`started`、`decided`、`ended`、`waitMs`、`originKind` 和 `executionStatus`。有记录时附带工具记录编号 `recordID` 和审批来源 `via` |
| `goal CHAT_ID` | 未归档会话的目标。无目标时 `goal` 为 `null`，有目标时含 `phase`、`revision`、`roundsStarted`、`maxGoalRounds`、`createdAt` 和 `updatedAt`。阶段有 `active`、`paused`、`blocked`、`complete` |
| `schedules CHAT_ID [TARGET_MS ID]` | 未归档主会话的有效提醒。每条含 `id`、`revision`、`state`、`kind` 和 `targetMs`，按触发时间再按 ID 升序，每页最多 64 条。`has_more` 为真时依次传回 `next.targetMs` 与 `next.id` |

这四项查询都返回 `identity`、`chat` 和命令同名的结果。文件回执和授权每页最多 50 条，分别按 `cursor` 和 `id` 倒序。首屏省略 `BEFORE_ID`，后续仅在 `has_more` 为真时传回同一列表的 `next_before`，该边界行不会重复。请保留 64 位整数精度。回执中的 `grant` 可与授权 `id` 对照，获得授权不代表文件操作成功。`prepared` 或 `unknown` 需要人工核对，查询不会检查当前文件、确认结果或恢复文件。

回执和授权的时间戳以 Unix 秒计，未记录的结束或决定时间为 0，`waitMs` 为等待毫秒数。目标和提醒使用 Unix 毫秒。查询只反映已保存的状态，不启动目标或触发提醒。`active` 不能证明宿主正在执行。摘要省略文件路径、哈希、正文、工具参数、审批人和理由、目标内容、阻塞说明、提醒标题和提示词。

普通列表的 `OFFSET` 从 0 开始，最大为 2147483647，`LIMIT` 默认 25、范围 1 到 100。仅在 `has_more` 为真时使用 `next_offset` 继续读取。各页是独立快照，配置版本或聊天排序改变时从头刷新。`messages` 的偏移按过滤后的消息条数计算，底层仍会加载共享消息视图。服务商和模型视图不输出地址、密钥、凭据引用、环境变量名或系统提示。公开名称、会话标题、正文与待办仍可能含有个人信息。

### macOS 协作、审批和任务进度

以下子命令都在 `dunlin --desktop-data DIR --identity ID --json` 后使用。选择同一个身份和项目时，Command 与 Copilot 可以核对同一份记录。

| Command | Copilot | 核对内容 |
| --- | --- | --- |
| `agent-limits`、`agent-tasks PROJECT`、`agent-show JOB` | Agent 协作 | 并发上限、整个根任务的委派上限、超时、任务正文、状态与失败原因。并发上限与任务总数分开计算。 |
| `agent-native [PROJECT]` | Agent 协作 → 待派发任务与回报 | 等待原生宿主自动派发的任务。项目筛选只影响显示。 |
| `helper-list`、`helper-history [BEFORE_ID]`、`helper-show ID` | Agent 协作 → 模型辅助请求 | 可运行队列受容量限制。历史每页至多 64 条，使用返回的 `before` 翻页。只显示编号、模型、配置版本和状态。 |
| `progress CHAT`、`history-progress CHAT`、`history-outcomes CHAT` | 聊天中的任务进度、历史和本轮结果 | 检查清单是否真正完成。下一轮没有清单时，仍可读取历史进度。 |
| `actions CHAT`、`grant-list CHAT history` | 工具记录、授权记录 | 逐条核对批准、实际执行和提交结果。子任务的工具回执在其自身聊天中。 |

`team-flush` 和窗口中的“投递待送回报”会处理当前身份**所有项目**的待送回报。投递数可包含启动恢复后尚未计数的回报，重复查询不会重复发送。运行、取消辅助请求和投递回报属于显式操作，执行前需核对对象及作用范围。取消不能撤回已发送给模型的内容。

通过 `settings-set` 显式设置 `retain-turns`（1–8）会让两端按完整回合保留，替换原有比例和余量。窗口中的“按完整回合保留”支持切回原文比例。详见[自动整理规则](desktop.md)。

### 查看和修改聊天目标

用 `goal CHAT_ID` 查看公开摘要。需要查看目标正文或编辑时，请明确指定当前身份。例如为会话 `weekly` 建立目标，最多运行 8 轮。

```sh
printf '%s' '把上周的项目记录整理成三条进展' |
  dunlin --desktop-data /absolute/desktop-root --identity local --stdin goal-create weekly 8
dunlin --desktop-data /absolute/desktop-root --identity local goal-detail weekly
```

`goal-detail` 可在 Copilot 打开时读取已提交的目标，输出含目标 ID、正文和可选的阻塞说明，请保护终端输出。修改前，把下表中的 `N`、`GOAL_ID` 分别换成当前目标的 `revision`、`id`。每次修改成功后使用新版本号。

| 要做的事 | 接在 `--desktop-data ROOT --identity ID` 后的参数 |
|---|---|
| 创建目标 | `--stdin goal-create CHAT_ID [MAX_ROUNDS]` |
| 改写目标 | `--revision N --stdin goal-edit CHAT_ID GOAL_ID [MAX_ROUNDS]` |
| 调整轮数上限 | `--revision N goal-limit CHAT_ID GOAL_ID MAX_ROUNDS` |
| 暂停或恢复 | `--revision N goal-pause CHAT_ID GOAL_ID` 或 `--revision N goal-resume CHAT_ID GOAL_ID` |

正文通过管道或重定向传入，限 1–16384 字节的非空白 UTF-8。轮数上限是正整数，创建时默认为 256。写入需要身份和会话仓的独占写权限，且会话空闲。版本冲突后请重新读取目标，核对后再修改。写入只返回状态和版本，不回显正文。`scheduled: false` 表示这次操作没有发起模型请求。恢复为 `active` 后仍须在客户端启动执行。

### 查看和保存会话草稿

读写草稿时要用 `--identity ID` 核对当前身份。先读取指定会话的草稿，核对正文，再把结果中的 `etag` 原样填入保存命令的 `ETAG` 位置。

```sh
dunlin --desktop-data /absolute/desktop-root --identity local --json draft CHAT_ID
printf '%s\n' '第一行' '' '第三行' | dunlin --desktop-data /absolute/desktop-root --identity local --json --stdin draft-save CHAT_ID ETAG
```

`draft` 只读已提交的草稿，Copilot 打开时也能查询。返回的 JSON 包含 `identity`、`chat`、`bytes`、`etag` 和私有正文 `draft`，注意保护终端输出。`draft-save` 成功后返回前四项，不回显正文。它只保存文本，不发送消息、不确认操作，也不改附件、权限或授权。

需要清空时，单独执行 `dunlin --desktop-data /absolute/desktop-root --identity local draft-clear CHAT_ID ETAG`，使用这份草稿最新的摘要。它遵守与保存相同的写入限制，成功后返回 `bytes: 0` 和空正文对应的摘要。附件队列、历史消息和其他会话的草稿会保留。

保存只接受管道或重定向的 `--stdin`，正文为 1 到 65536 字节的 UTF-8，保留空格、空行和末尾换行。拒绝终端输入、空输入、NUL、非法编码和超限内容。替换整份草稿前，命令须取得身份目录和会话仓的写租约，并再次核对身份、空闲状态和摘要。写者占用、会话忙碌或已归档、当前身份仍有待结算的授权时均不能保存。

`etag` 绑定当前身份目录、身份选择代次、会话和完整正文，与配置的 `--revision` 无关。同一代次中改动后恢复相同正文，摘要仍相同。身份切换、摘要过期或保存结果不明时，先重新读取并核对差异，再决定是否保存。

### 整理会话和项目

写入时必须指定当前选中的 `--identity ID`。Copilot 或独立 owner 持有写租约时，先用上面的只读命令核对，待写者关闭后再保存。命令不切换身份、不抢占写者、不启动后台服务。以下示例使用新 ID 和已有的项目目录。

```sh
dunlin --desktop-data /absolute/desktop-root --identity local session-add notes '随手记'
dunlin --desktop-data /absolute/desktop-root --identity local project-add lab '实验室' /absolute/work/lab
dunlin --desktop-data /absolute/desktop-root --identity local project lab
dunlin --desktop-data /absolute/desktop-root --identity local --revision 1 session-add weekly '本周进展' lab
dunlin --desktop-data /absolute/desktop-root --identity local --revision 1 project-rename lab '实验记录'
dunlin --desktop-data /absolute/desktop-root --identity local session-rename weekly '周报草稿'
dunlin --desktop-data /absolute/desktop-root --identity local session-pin weekly
dunlin --desktop-data /absolute/desktop-root --identity local session weekly
```

- `project-add PROJECT_ID NAME ABSOLUTE_DIR` 登记已有目录，使用 `ask` 策略，默认模型、指令和引用列表留空。请传入规范的绝对路径，例如在目标目录运行 `pwd -P` 得到的路径。目录不得与桌面数据根重叠。命令不创建目录、不跟随路径别名重新关联项目。
- `project-rename PROJECT_ID NAME` 只改显示名。它和指定项目的 `session-add` 都需要 `--revision N`，取自 `project PROJECT_ID` 的 `project.revision`。项目改名会递增该版本，创建会话不会。项目版本过期、目录不可用或身份变化时会拒绝操作。其余整理命令不接收版本号。
- `session-add CHAT_ID TITLE [PROJECT_ID]` 创建空会话。省略项目时不绑定任何目录，指定项目时沿用该项目已有的目录。新会话保存为 `request`，不会选模型或发消息。需要续聊时，先按下节的 `switch-model` 选择模型，使用模型配置版本，然后连接在线宿主执行 `followup`。
- `session-rename CHAT_ID TITLE` 改名。`session-pin CHAT_ID` 和 `session-unpin CHAT_ID` 设置或取消置顶。`session-archive CHAT_ID` 和 `session-unarchive CHAT_ID` 归档或恢复会话。重复设置同一标志不会翻转状态。归档保留会话和项目关联。

新 ID 由调用者指定，使用 1 到 64 个英文字母、数字、短横线或下划线。名称和标题为 1 到 256 字节的单行 UTF-8 文本，不能只含空格。重复 ID 不覆盖原记录。成功时项目写入返回 `identity/id/revision`，会话写入返回 `identity/chat` 和所设字段。

创建会话、绑定目录和保存 `request` 权限在同一事务中提交。权限写入失败会一起回滚。命令随后核对已保存的权限和绑定。若收到 `session created` 错误，说明提交后未能完成核对。若命令中断，提交结果也可能未知。两种情况都应先用 `session CHAT_ID` 和 `permissions CHAT_ID` 核对，避免重复创建。

### 显式保存配置

先读取当前 `identity` 和 `revision`。改配置时，关闭持有写租约的 Copilot 或独立 owner。CLI 只在明确要求保存时尝试取得已有的两份写租约，不接管正在运行的写者，不由后台刷新触发写入。每条配置命令都要使用最新版本号。示例从一个已初始化且版本为 0 的空配置开始。

```sh
dunlin --desktop-data /absolute/desktop-root --identity local --revision 0 provider-add lab '本地服务' chat http://127.0.0.1:8080/v1
dunlin --desktop-data /absolute/desktop-root --identity local --revision 1 discover lab
dunlin --desktop-data /absolute/desktop-root --identity local --revision 1 model-add lab demo wire-model '本地模型' 1024
dunlin --desktop-data /absolute/desktop-root --identity local --revision 2 model-edit demo name '翻译模型'
dunlin --desktop-data /absolute/desktop-root --identity local --revision 3 provider-rename lab '测试服务'
```

`discover PROVIDER_ID` 主动连接已保存的 API 服务商，读取可选的远端模型和用量上限。先用 `providers` 查看当前身份、配置版本和服务商 ID。与保存配置一样，需先关闭 Copilot 和独立 owner。命令只使用已保存的服务地址及对应的系统凭据，支持 `none`、`auto` 和 `bearer`。套餐账号请在 Copilot 中刷新。命令不接收密钥、不发起聊天、不添加模型，也不改变配置版本。

成功返回 `models`，最多读取 16 页、1000 项，空目录仍算连接成功。失败不会显示未取完的目录。可用 `httpStatus` 和 `error` 区分认证失败、无访问权限、限流、服务异常与响应格式错误。原有配置和凭据保留。若系统凭据库暂时不可用，先解锁再重试。仅查看已保存的模型请用 `models`，无需联网。

- `provider-add ID NAME PROTOCOL ENDPOINT` 只新增免密服务商。协议使用注册表支持的 `chat`、`responses`、`anthropic`、`ollama` 或 `gemini`。禁止在参数和 URL 中传入密钥。`provider-rename ID NAME` 只改显示名。
- `model-add PROVIDER_ID PROFILE_ID MODEL NAME MAX_OUTPUT` 按已保存服务商 ID 建立配置，复用同一服务商的连接参数与凭据引用。`model-edit PROFILE_ID FIELD VALUE` 可改 `name`、`chatVisible`（`true` / `false`）、`maxOutput`、`contextBudget`、`maxRounds`、`taskTimeoutMs`、`requestTimeoutMs`、`toolTimeoutMs`。后五种可选预算和时限支持 `default` 恢复默认值。范围及相互约束由共享注册表校验。
- 成功返回 `identity`、`id` 和更新的 `revision`。保存只证明配置已写入。下一次启动宿主时可用实际 `start` 和 `status` 验证连通性。账户登录、密钥更新和系统授权仍在原生客户端完成。配置变化、写者忙或未确认提交时先重新读取，禁止盲目覆盖。
- `--identity ID permissions CHAT_ID MODE` 修改单聊模式，不接收 `--revision`。未绑定工作区或目录不可用时只能设为 `request`。设为 `agent` 或 `full-access` 时，保存前再次核对绑定和权限。
- `--identity ID --revision N switch-model CHAT_ID PROFILE_ID` 通过共享预览和应用接口切换下一轮模型，版本取自 `models` 的 `revision`。切换可能把已有历史发送给新模型。修改单聊模式和切换模型均要求 stdin 和 stderr 是交互终端，默认拒绝，核对期间不占写租约。它们不会批准模型提议的任何动作。

### 一次添加多个模型

1. 用 `providers` 核对当前 `identity`、`revision` 和已保存的 API 服务商 `id`，用 `models` 查看已有配置。只支持普通 API 连接（`none`、`auto`、`bearer`），套餐账号请在 Copilot 中管理。
2. 已知上游模型名时可以直接离线录入。需要查远端目录时单独运行上面的 `discover`，逐项核对后手动选取模型名和上限。目录文本来自外部，不要把结果拼成 shell 命令执行。
3. 关闭持有写租约的 Copilot 或独立 owner。运行 `model-add-batch PROVIDER_ID ID MODEL NAME MAX_OUTPUT [ID MODEL NAME MAX_OUTPUT ...]`。每组选项依次是新配置 ID、上游模型名、显示名和最大输出 token 数。服务商 ID 只写一次，使用实际 ID，不用 `routeID`。单项仍可用 `model-add`。

以下示例假设当前身份是 `local`，已有服务商 `lab`，配置版本为 4。请换成实际版本和要添加的模型。

```sh
dunlin --desktop-data /absolute/desktop-root --identity local --revision 4 --json model-add-batch lab \
  translate org/translate '双语校对' 1024 \
  code org/code '代码助手' 4096
dunlin --desktop-data /absolute/desktop-root --identity local model translate
dunlin --desktop-data /absolute/desktop-root --identity local model code
```

成功返回 `{"identity":"local","revision":5,"providerID":"lab","ids":["translate","code"]}`。整批按填写顺序追加，版本只增加一次。命令不接受 `--stdin`，不连接远端、不读取密钥，只沿用服务商现有连接参数和凭据引用。已有模型的顺序、可见性和会话选择保持不变。保存不会验证模型是否在线可用。

配置 ID 在当前身份内必须唯一，限 1 到 64 个英文字母、数字、`-` 或 `_`。上游模型名和显示名分别最多 512 和 256 字节。同一服务商下，ID、上游模型名和显示名都可用于查找，不能与另一条模型的任一查找名称冲突。保存后的模型总数最多 1000 个，整份注册表的大小、协议和输出上限仍由共享配置服务校验。任何一项重复、非法或越限都不会保存整批。版本过期、写者占用或当前连接测试仍在运行时，请先核对状态。中断或未确认提交时，先重新查询 `models` 和版本，避免重复录入。

### 修复已停止的 macOS 兼容环境

当本机 Node 或兼容资源更新导致旧环境停止恢复时，在使用该身份的窗口退出后，
可在交互终端执行以下命令。使用已核对的资源目录和 Node 绝对路径。

```sh
dunlin --desktop-data "$DATA" --identity local plugin-compat-switch "$ASSETS" stopped repair "$NEW_NODE"
```

先确认可信的执行环境，再审核当前与候选身份、资料和代次。`files` 列出迁移内容的摘要，原版插件的多份资料还列出文件名。
`retainedFiles` 中的文件留在原目录。拒绝审核不会发布新身份。运行中的环境仍需使用正常切换入口。
修复成功后，插件安装记录、版本和配置保留，受影响的 DSH 插件暂停，需要重新确认启用。此前停用的插件继续停用。
可用 `dunlin --desktop-data "$DATA" --json --identity local plugin-compat-history` 核对审核摘要和结果。

### 连接在线宿主

桌面接入版 Command 还可连接当前选中身份的在线原生宿主。

```sh
dunlin --desktop-data /absolute/desktop-root catalog
dunlin --desktop-data /absolute/desktop-root catalog models 0 25
dunlin --desktop-data /absolute/desktop-root catalog models NEXT_OFFSET 25 SNAPSHOT
printf '%s\n' '第一行' '第二行' | dunlin --desktop-data /absolute/desktop-root --identity local --stdin start PROVIDER MODEL REQUEST_ID
printf '%s' '继续' | dunlin --desktop-data /absolute/desktop-root --identity local --stdin followup CHAT_ID REQUEST_ID
dunlin --desktop-data /absolute/desktop-root start PROVIDER MODEL REQUEST_ID '任务说明' [PROJECT_ID]
dunlin --desktop-data /absolute/desktop-root status TASK_ID [OFFSET [LIMIT]]
dunlin --desktop-data /absolute/desktop-root --identity local wait TASK_ID 30
dunlin --desktop-data /absolute/desktop-root cancel TASK_ID
dunlin --desktop-data /absolute/desktop-root continue TASK_ID CONTINUATION_REQUEST_ID
dunlin --desktop-data /absolute/desktop-root followup CHAT_ID REQUEST_ID '新消息' [ask|none]
dunlin --desktop-data /absolute/desktop-root --terminal-approval start PROVIDER MODEL REQUEST_ID '任务说明' PROJECT_ID
dunlin --desktop-data /absolute/desktop-root review TASK_ID
dunlin --desktop-data /absolute/desktop-root owner
```

`--stdin` 用于 `start` 和 `followup` 时省略位置正文，末尾仍可给项目 ID 或 `ask|none`。输入上限为 65536 字节，宿主另限 16384 个 Unicode 码点。任务接口返回 `ok` 与 `data`，以 `data.id` 轮询 `status`。`catalog` 仅反映宿主已发布的可选路由，受共享任务服务的目录大小限制。

目录较大时可用 `catalog SECTION OFFSET LIMIT [SNAPSHOT]`，选择 `providers`、`models` 或 `projects`，从第 0 行开始，每页 1 到 100 行。读取 `data` 内同名列表。`has_more` 为真时，下一次原样传回 `next_offset` 和 `snapshot`。同一份快照可用于三张表。服务重开、身份切换或目录变更后，遇到 `catalog_changed` 应丢弃先前各页并从头读取。越过末尾返回 `catalog_offset_out_of_range`，恰好到末尾返回空页。若宿主没有返回有效分页，命令拒绝继续拼接。无参数形式保留原来三张表，装不进单帧时返回 `catalog_requires_paging`，不会悄悄省略后面的模型。

`PROVIDER` 可用公开服务商 ID 或路由编码，`MODEL` 可以是该服务商下唯一匹配的配置 ID、上游模型名或显示名。宿主解析已保存的
模型配置和凭据，返回持久任务 ID，随后用 `status` 查询结果。指定项目的外部 `start` 新建聊天时使用 `request`，不继承本地的自动审批偏好。省略项目则禁用工具。重复提交同一个 `REQUEST_ID` 和相同内容返回同一任务，改变内容会拒绝。
连接中断导致提交未确认时，查询或复用原请求 ID，避免创建第二份任务。`continue` 仅接续明确的
`waiting_budget`，保持原聊天、模型和项目，续接使用新的稳定请求 ID。unknown 或 interrupted
需要在原生客户端核对。 `followup` 使用当前身份内已有聊天的 ID，例如原任务状态的
`chat_id`，沿用其模型、项目和工作区，保留本地草稿和未发送附件。默认 `none`；
显式 `ask` 由桌面宿主和该聊天的既有权限逐次判定。普通聊天可以没有工作目录，`continue` 不会替它绑定目录。原来已有的项目或目录失效时，必须先核对绑定。未完成、归档或有未确认效果的聊天需要先在桌面处理。

`--terminal-approval` 显式选择在命令行逐次审批。它也可用于 `followup … ask`。
提交后，在交互式终端对返回的任务 ID 运行 `review`。终端显示工具及完整参数，
输入 `y` 或 `yes` 可批准所示提案，回车或其他答复拒绝。普通提案只批准当前调用。`temporary_path_access` 申请临时路径权限，终端会单独提示使用范围和期限。同一次运行内匹配的访问可复用这项权限，目录范围包含其下文件，具体文件操作仍需按策略判定。每次等待最多 120 秒。
断开正在审批的连接或取消任务会拒绝未决定的调用。MCP 和普通桌面任务继续使用原有审批流程。
在线宿主负责校验权限、记录决定并执行工具。

关闭桌面应用后，可在终端运行 `owner`，由该进程持有当前身份的写租约并处理 Command 请求。
在另一个终端使用 `start`、`followup`、`status`、`cancel` 或 `review`。后台宿主的工具调用
使用显式终端审批。它通过已有模型配置和系统凭据读取接口运行，锁定或不可用的凭据需要回到桌面处理。
按 Ctrl-C 或发送 SIGTERM 停止宿主，释放租约后可重新打开桌面。重启后可查询旧任务，同一个请求 ID
仍指向该任务。硬中断的任务进入待核对状态。

长结果通过 `status` 的字节 `OFFSET` 和 `LIMIT` 分页读取，使用返回的 `next_offset` 继续，
直到 `has_more` 为 false。偏移必须落在 UTF-8 字符边界，单页最多 16384 字节。若起点切入字符或单页装不下首字符，命令以非零状态返回 `invalid_utf8_offset` 或 `result_limit_too_small`，请沿用上一个有效偏移并把页长调到至少 4 个字节。

`wait TASK_ID [SECONDS]` 只在同一身份和同一条在线连接上轮询 `status`，默认等 30 秒，接受 1 到 3600 的整数秒。排队、运行和等待凭据期间继续等待。退出、超时或中断等待都不会重提、续接、批准或取消任务。

| 退出码 | 脚本应检查的结果 |
| --- | --- |
| 0 | 已观察到 `waiting_approval`、`waiting_budget`、`completed`、`failed`、`cancelled`、`unknown` 或 `interrupted`。请按 `data.state` 判断任务结果，`ok: true` 只说明查询成功 |
| 124 | 等待时间用尽，`data.error` 为 `wait_timeout`，任务仍可能在执行 |
| 1 | 任务不存在时 `data.error` 为 `native_task_not_found`。响应损坏或状态无法识别时也会失败 |
| 69 | 宿主不可达、连接断开、身份变化，或单次状态请求在总等待期限前已超过 5 秒。命令不会自动重连 |

成功时 `data` 只含 `id`、`state`、`cancel_requested`、`effects_may_have_occurred`、`native_recovery_required` 和已绑定时的 `chat_id`。用 `chat_id` 在同一身份下查 `actions`、`receipts` 和 `grants`。需要查看任务正文时另用 `status`。遇到待审批或待续接状态，先核对再决定是否另行操作。结果不明或需要恢复时先在原生客户端核对。

宿主未设置 `maxRounds` 时默认不按请求次数暂停。显式轮数上限到达后的 `waiting_budget` 可以续接。上下文、消息或输出预算耗尽可能直接失败，需要先核对保存的聊天和预算配置。`status` 查询成功并不保证任务已完成，`completed` 表示该轮模型完成，工具是否获准和实际效果还需结合 `actions` 和相应回执核对。

由 Command 提交的失败任务可以在 `status` 的 `data.diagnostic` 中查看失败类别。旧任务和未进入模型回合的错误可能没有该字段。`wait` 仍只返回上文的状态摘要。

| 字段 | 如何理解 |
| --- | --- |
| `status` | 该回合的失败类别，如 `timeout`、`denied` 或 `budget`。任务状态仍以 `data.state` 为准 |
| `transportObserved`、`lastHttpStatus` | 是否观察到模型传输，以及已知时最近的 HTTP 状态。状态码只反映对应请求 |
| `approvalObserved` | 是否观察到审批判定，包含策略自动判定。不能据此推断用户看到弹窗或同意执行 |
| `context` | 部分上下文预算失败会给出 `measure=heuristic-token-estimate`、当前窗口 `selectedWindow`、估算下界 `minimumWindow`、上界 `maximumWindow` 和能否在限制内调大 `canRaiseWithinLimits`。这些是本地估计值 |

诊断不含服务商响应正文、提示词、工具实参或密钥。它不会授予权限，也不触发自动重试。效果未知时请先在原生客户端核对。

参数错误通常返回 64，身份变化、写者占用或在线宿主不可达通常返回 69。桌面视图、配置和任务请求失败通常返回 1。脚本先检查退出码，再按该命令的响应格式读取 JSON。参数用法和部分本地错误仅写入 stderr。

## Compact 的审批与只读命令

Compact 默认使用 `--permissions request`，保留可识别的只读命令自动执行策略，兼容旧名 `read-only`。显式 `agent` 可授权策略认可的普通工作区文件写入，`full-access` 跳过常规审批。两者都不会由 `--stdin` 自动开启。标准 `read_file` 本来就是工作区内只读工具，无需审批。命令字符串只在能解析为字面参数、固定系统程序时自动执行：date（查询形式）、pwd、uname、sw_vers、ls（当前目录及有限显示选项）、echo、printf，以及只允许单个 HTTP(S) GET URL 的 curl。curl 自动执行关闭用户 curlrc、URL glob，限制协议；不接受写文件、上传、请求头、重定向跟随或关闭证书验证选项。自动执行使用固定系统程序，避免 PATH 中的同名程序替换。

管道、重定向、变量/命令替换、解释器代码、安装、写入、未知选项和无法确定的命令继续询问。`cat` 等任意路径的 shell 读取也保守询问，工作区文件可使用 `read_file`。这不是完整安全沙箱，也不能证明远端 GET 没有服务器副作用。shell 的工作目录不是文件访问隔离边界。

审批中 `y` / `yes` 允许一次；`n` / `no` 拒绝；`a` / `all` / `session` 允许这个工具在**本次 CLI 进程中的全部参数**，不会扩大到另一个工具。该选择适合信任当前任务时减少重复询问，仍可能授权后续高风险命令。`/permissions reset` 撤销；重启必定清除，即使指定原会话 ID。

`[yes/No]` 表示回车拒绝（默认）；`[Yes/no]` 表示回车允许一次，可通过 `--approval-default yes` 或 `/permissions yes` 显式选择。需要交互审批的操作在非交互场景中拒绝，回车默认值不会代答。使用 `--permissions strict` 恢复原来的标准工具审批行为，shell/exec 每次均询问（除非显式授予本进程工具权限）。

## 实际目录与脚本

Mac 启动脚本读取正式配置的 workspace，示例为仓库下的 `dunlin-trial/work`。Linux CLI 的 `/trial/work` 映射同一个宿主目录；启动器展示两端路径。配置、镜像根文件系统仍只读，**该工作目录挂载改为可写**，允许获批工具保存文件。会话目录单独可写。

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
