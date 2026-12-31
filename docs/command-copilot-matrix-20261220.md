# Dunlin Command（CLI）↔ Copilot GUI 与通用 SDK 中文验收清单

下表保留首轮快照。第二轮新增功能和复测结果见[操作指南](q21-desktop.md)与[整包验收](../reports/q21/REPORT.md)。

2026-12-20 09:48 CST · 0.4.1（163）开发轮次 · macOS ARM64 和 Ubuntu 18.04 / 24.04 ARM64 容器。

**同一桌面身份下，Command 可以读取 Copilot 已提交的数据，也可以把任务交给在线宿主。** 改草稿、整理会话或保存设置要等原写者退出。

依据[命令用法](cli.md)、[当前分派][main]、[阶段记录](../reports/qa20/STATUS.md)和下列分项日志整理。[旧对照表](../reports/qa20/cli/FINAL-MATRIX.md)保留为历史快照。第八节先列本轮签名应用及安装包，再列历史失败。表中箭头表示数据或请求的方向。回归链接用于定位用例，结果只适用于所列批次。

| 实际交接方向 | 已观察到的结果 | 覆盖边界 |
| --- | --- | --- |
| GUI → Command | GUI 保存的 10 个模型能按 8+2 读回。GUI 的两轮本机推理在重开后仍能从 `messages` 读回 | [模型与路由](../reports/qa20/mac/native-provider1/cross1-paired.log)和[对话历史](../reports/qa20/mac/realgui4.log)分开验证。公开视图省略凭据，尚在编辑的内容以最后一次提交为准 |
| Command → GUI → Command | `start`、同号再提交、同聊 `followup` 共触发两次模型请求。能查回同一聊天的四条可见消息和任务终态 | [实测步骤](../reports/qa20/mac/paired.py)使用本机固定响应，未调用工具。文件效果另按第五节核对 |
| Command ↔ GUI 轮流保存 | [草稿双向实窗](../reports/qa20/mac/draftui2.log)覆盖正常退出、切换会话和重开。持锁时另一端只能读已提交内容 | 项目、侧栏和模型编辑另有共享库回归，未逐项验证所有图形控件 |

## 一、先选入口和写者

表内桌面子命令均接在 `dunlin --desktop-data "$ROOT" --identity "$IDENTITY"` 后。`ROOT` 为已初始化的桌面数据根绝对路径，`IDENTITY` 为当前所选身份 ID。大写参数换成实际值，方括号表示可选参数。全局选项放在子命令前。先用 `dunlin --help` 确认有 Desktop SDK 命令。

| 条件 | 身份与写者 | 验收要点与回归 |
| --- | --- | --- |
| 只读 | 当前唯一选中的可见 `person` 或 `shared`。通常可省 `--identity`，`draft` 必须显式给出。GUI 或 owner 持锁时仍可读 | `--identity` 只断言当前选择。身份切换与创建在 GUI 完成。拒绝身份不符和目录别名，不跨库、不启动宿主。[身份选择][identity] · [同名隔离][workspace] |
| 独占 | 显式 `--identity`，身份目录和会话仓两份写租约都要空闲。由 CLI 短暂取得，提交时复核。`discover` 虽不保存配置，也走此入口 | 不抢占 GUI 或 owner。确认或读取管道正文时不占写租约。配置版本取 `providers` / `models` 的 `revision`，项目版本取 `project PROJECT_ID` 的 `project.revision`。[保存实现][edit] · [并发与拒绝][controls] |
| 在线 | 当前身份的 Copilot 或独立 `owner` 已启动 Command 服务。CLI 经本机连接提交和查询，由宿主持有写租约 | GUI 退出后可在一个终端运行 `owner`，另一个终端发请求。独立宿主自行获取双租约，不启动 GUI 或入站 MCP。退出释放写者，重开可查原任务。[宿主实现][owner-src] · [移交与重启][owner] |
| 交互 | `permissions CHAT_ID MODE`、`switch-model` 和 `review` 要求标准输入及标准错误均为终端。`owner` 和 `review` 不接受 `--json` | 保存设置和批准具体调用是两件事。桌面域混用 `--config`、`--permissions` 或 `--approval-default`，即使填默认值也在提交前返回 64。[混用复验](../reports/qa20/approval/final-fixes/REPORT.md) |

离线普通列表从 `OFFSET=0` 起，`LIMIT` 默认 25，范围 1–100。按 `has_more` 和 `next_offset` 翻页，各页独立，版本或排序改变后刷新。参数错误通常为 64，身份变化、写者冲突或宿主不可达通常为 69，业务拒绝或查询失败通常为 1。先检查退出码，再解析该命令的 JSON。

## 二、会话、项目和草稿

| 验收项 | GUI → Command 可核对 | Command → GUI 可交回及限制 | 已有回归 |
| --- | --- | --- | --- |
| 侧栏与正文 | 只读 `sessions [OFFSET [LIMIT]]`、`session CHAT_ID`、`messages CHAT_ID [OFFSET [LIMIT]]` | 单条用 [`chats.summary`](../desktop/reader.c) 按 ID 在一个快照内读取八项摘要，含归档。正文只列用户和助手可见消息。没有按标题、项目或置顶筛选的参数 | [精确查找与翻页变动][draft] · [两轮实窗读回](../reports/qa20/mac/realgui4.log) |
| 普通或项目会话 | `session CHAT_ID` 核对标题、模型、项目、活动与归档等标志，再查 `permissions CHAT_ID` | 独占 `session-add CHAT_ID TITLE` 建未绑定空会话，或 `--revision N session-add CHAT_ID TITLE PROJECT_ID` 沿用可用项目目录。后者用项目版本且不递增。两者均固定 `request`，不选模型、不发消息 | [创建与故障注入][workspace] · [事务回滚日志](../reports/qa20/mac/broad12/cli_desktop_workspace.log) |
| 改名、置顶、归档 | `sessions` 复核顺序，`session` 复核标志，`messages` 核对原正文 | 独占 `session-rename CHAT_ID TITLE`、`session-pin CHAT_ID`、`session-unpin CHAT_ID`、`session-archive CHAT_ID`、`session-unarchive CHAT_ID`。不传版本号，重复设置同一标志不翻转，保留关联与历史 | [edits / retained / leases][workspace] |
| 项目 | 只读 `projects [OFFSET [LIMIT]]`、`project PROJECT_ID`。含可用性、策略、模型、版本和未归档会话数，省略路径、书签和指令 | 独占 `project-add PROJECT_ID NAME ABSOLUTE_DIR` 登记已有规范目录，不能与桌面根重叠，默认 `ask`。`--revision N project-rename PROJECT_ID NAME` 只改名，项目版本加一。目录重关联、完整属性和删除留给 GUI | [目录与冲突][workspace] · [项目身份](../tests/desktop_project_identity.py) |
| 文本草稿 | 显式身份只读 `draft CHAT_ID` 取已提交的 `draft`、`bytes` 和 `etag`。输出有私密正文 | 独占 `--stdin draft-save CHAT_ID ETAG`，仅管道或重定向。整份替换 1–65536 字节 UTF-8，保留换行，不回显正文、不发送、不改附件。空输入不能清稿。清空用 `draft-clear CHAT_ID ETAG` | [草稿回归][draft] · [清空与冲突](../reports/qa20/cli-draft/clear9a.log) · [签名应用双向交接](../reports/qa20/mac/draftui2.log) |
| 单聊模式 | 只读 `permissions CHAT_ID` 返回有效 `mode`，不能区分显式设置和继承，也不能证明某次调用获批 | 独占、交互 `permissions CHAT_ID MODE`，不传版本号。可选 `request`、`agent`、`full-access`，无有效目录只能设 `request`。运行中切换及身份默认值由 GUI 管理 | [终端确认][controls] · [实际三档](../reports/qa20/mac/permgui8.log) · [默认值来源](../reports/qa20/approval/final-fixes/source1.log) |
| 下一轮模型 | `session CHAT_ID` 看当前模型，`models` 查配置版本和模型配置 ID | 独占、交互 `--revision N switch-model CHAT_ID PROFILE_ID`。预览后确认，已有历史可能送往新模型。空会话需先选模型，释放租约后才能交给在线宿主 `followup` | [未绑定选模][workspace] · [历史与切换](../tests/desktop_model_switch.py) |

新会话与项目 ID 由调用方指定，限 1–64 个英文字母、数字、短横线或下划线。名称与标题为 1–256 字节的单行 UTF-8，不能全为空格。重复 ID 不覆盖原记录。

**创建后核对**　[创建事务](../desktop/desktop.c)用 `dc_add_chat_with_request_mode` 一次提交会话、目录绑定和权限。权限写失败三者一起回滚。[命令端][edit]随后读回权限和绑定。`session created` 表示提交后核对失败，中断也可能导致结果不明。先按原 ID 查会话和权限，必要时在 GUI 核对目录，避免重建。

**草稿冲突**　`etag` 绑定身份目录、ID、选择代次、会话和原文，不用 `--revision`。切换身份再切回、旧摘要、归档、忙碌、待决效果或身份内未结授权均可能阻止覆盖。先重读再比较。签名实窗已验证 CLI 保存 → GUI 读取并修改 → CLI 读回 → 正常退出后换新摘要再保存 → GUI 重开，旧摘要被拒绝。[实窗步骤](../reports/qa20/mac/draft-gui.py) · [并发与边界](../reports/qa20/cli-draft/REPORT.md)

## 三、模型与服务商

| 验收项 | Command 可跑命令 | 双向覆盖与边界 | 已有回归 |
| --- | --- | --- | --- |
| 查看已保存配置 | 只读 `providers`、`providers OFFSET [LIMIT]`、`models [OFFSET [LIMIT]]`、`model PROFILE_ID`、`model PROVIDER MODEL` | GUI → CLI。无参 `providers` 返回两张完整表，服务商分页可见已有 `routeID`。双参数按唯一路由定位。省略地址、凭据引用、密钥和系统提示 | [服务商](../tests/cli_desktop_providers.py) · [配置及路由][controls] |
| 单条维护 | 独占 `--revision N provider-add ID NAME PROTOCOL ENDPOINT`、`--revision N provider-rename ID NAME`、`--revision N model-add PROVIDER_ID ID MODEL NAME MAX_OUTPUT`、`--revision N model-edit ID FIELD VALUE` | CLI → 已保存配置 → GUI 重开。新增服务商限免密。模型沿用连接和凭据引用，可改显示名、可见性、输出、上下文、轮数和三类超时。使用配置版本。保存成功仅证明配置已写入 | [编辑与版本冲突][controls] · [配置版本](../tests/desktop_config_revision.py) |
| 远端发现 | 独占 `--revision N discover PROVIDER_ID`，用配置版本和真实服务商 ID | GUI 保存连接 → CLI 主动请求该 API 的模型目录。支持 `none`、`auto`、`bearer`，按需读系统凭据。最多 16 页、1000 项，去重，空列表可成功。失败看 `httpStatus` 和 `error`，不返回残缺目录、不新增配置、不聊天、不递增版本 | [发现与坏页](../tests/cli_desktop_discovery.py) · [签名 Command 取得 23 项，已存 10 项未变](../reports/qa20/mac/provider4-flow.log) |
| 批量新增 | 独占 `--revision N model-add-batch PROVIDER_ID ID MODEL NAME MAX_OUTPUT [ID MODEL NAME MAX_OUTPUT ...]` | CLI → 配置。手选同一普通 API 服务商，每项四个参数，使用服务商 ID，不接受路由别名。按序一次提交，返回 `ids`，配置版本仅加一。总数最多 1000，还受注册表大小限制。当前连接测试运行中、查找名称冲突、非法尾项或超限均拒绝整批。无需联网，不读密钥、不接 `--stdin`，不会自动导入发现结果 | [整批回滚及竞争](../tests/cli_desktop_batch.py) · [12 次单项与一次批量对照](../reports/qa20/cli-batch/REPORT.md) |
| 宿主发布的可选路由 | 在线 `catalog` 或 `catalog SECTION OFFSET LIMIT [SNAPSHOT]`，分表名为 `providers`、`models`、`projects` | GUI / owner → CLI。只列宿主公开目录。整表超帧报 `catalog_requires_paging`。首屏从 0 开始，每页 1–100 行。续页传 `data.next_offset` 和 `data.snapshot`，遇 `catalog_changed` 丢弃旧页重读。令牌不能锁定后续 `start` | [132 / 1000 项与坏页](../tests/cli_desktop_catalog.py) · [宿主对照](../tests/gui_native_catalog.py) · [分页记录](../reports/qa20/mac/broad12/cli_desktop_catalog.log) |

`provider-add` 的 `PROTOCOL` 支持 `chat`、`responses`、`anthropic`、`ollama`、`gemini`，参数和 URL 不传密钥。`model-edit` 的 `FIELD` 可填 `name`、`chatVisible`、`maxOutput`、`contextBudget`、`maxRounds`、`taskTimeoutMs`、`requestTimeoutMs`、`toolTimeoutMs`。后五项可用 `default` 移除覆盖值。[已发布目录](../reports/qa20/approval/catalog-contract.md)上限为 256 个服务商、1000 个模型和 4096 个项目，进程内发布输入最多 4 MiB，本机单帧含换行最多 1 MiB。

**验收顺序**　先用 `models` 核对本地配置。需要上游目录时才执行 `discover`，人工核对名称与上限后可用 `model-add-batch`。保存后查 `model` 和新版本，重开宿主查 `catalog`。能否生成还要单独核对任务结果。套餐目录、登录、凭据更新和系统授权仍由原生客户端处理。[发现实现](../modules/providers/discovery.c) · [GUI 跨页选择与重开](../reports/qa20/mac/largeui4.log)

## 四、在线任务、权限和续接

| 验收项 | Command 可跑命令 | 宿主行为与观察点 | 已有回归 |
| --- | --- | --- | --- |
| 发起新任务 | `start PROVIDER MODEL REQUEST_ID PROMPT [PROJECT_ID]` | CLI → GUI / owner。按服务商 ID 或路由查找，模型配置 ID、上游名或显示名须唯一匹配。省略项目禁用工具。带项目请求 `ask`，受项目策略限制。返回 `data.id` 后再查状态 | [同号去重与 GUI 两轮](../reports/qa20/mac/native-provider1/cross1-paired.log) · [消息与任务](../reports/qa20/mac/native-provider1/cross1-result.json) |
| 续聊已有聊天 | `followup CHAT_ID REQUEST_ID PROMPT [MODE]` | GUI 已有会话 → CLI 提交 → 宿主沿用当前模型、项目与工作区，保留草稿和未发送附件。默认 `none`，显式 `ask` 仍按该聊天有效权限及策略判定，不保证每个工具都弹窗。已归档、忙、无模型、待核对效果或失效绑定会阻断 | [绑定检查](../desktop/workspace.c) · [续聊](../tests/desktop_chat_followups.py) · [回环][controls] |
| macOS 外部新任务 | 项目 `start` 后取 `status TASK_ID` 的 `chat_id`，再查 `permissions CHAT_ID` | [GUI 接收外部新任务](../dunlin-copilot/macos/Sources/DunlinApp/Extensions/InboundMCPHost.swift)时，[新会话][gui]原子固定 `request`，本地 `agent` / `full-access` 保留。已有会话 `followup` 不重置模式。实窗另验该新聊天的 `followup … ask` 等待中取消，面板关闭、未写文件、重开未重放 | [原失败](../reports/qa20/mac/remote-red1.log) → [复验](../reports/qa20/mac/remote-green1.log) · [实窗脚本](../reports/qa20/mac/remote-gui.py) |
| 独立宿主与终端审批 | `--terminal-approval start PROVIDER MODEL REQUEST_ID PROMPT PROJECT_ID` 或 `--terminal-approval followup CHAT_ID REQUEST_ID PROMPT ask`，再交互 `review TASK_ID` | 独立 owner 用 `dc_add_chat` 创建会话，缺少终端审批标记时拒绝 `ask`。无项目 `start` 使用私有 `Chat Workspace`，与空绑定有别。普通提案展示工具和精确参数，`y` / `yes` 仅准这一次，默认拒绝，每次最长 120 秒，断线、超时、取消均不授权。常规 GUI 审批留在原生面板 | [owner 取消和单次写入][owner] · [三档策略](../tests/desktop_permission_modes.py) |
| 临时路径 | `review TASK_ID` 中识别 `temporary_path_access` | 独立 owner 的路径许可在本次运行内可供匹配访问复用，目录含下级文件。具体文件操作另判。macOS 和 GTK 的外部任务在转入终端前拒绝这类新请求。提示复验覆盖三次拒绝，未据此确认正向复用 | [提示复验](../reports/qa20/mac/scope-green1.log) · [终端实现][identity] · [Mac][gui] · [GTK][gtk] |
| 轮数暂停后继续 | `continue TASK_ID NEW_REQUEST_ID` | 仅 `waiting_budget` 且未取消、无恢复要求。保持同一任务、聊天、模型和项目，使用新的稳定续接号。上下文或输出预算失败不满足续接条件。`unknown` / `interrupted` 回原生端核对 | [显式 16 轮暂停与未设限时第 17 轮完成](../tests/cli_desktop_knowledge_owner.py) · [任务服务][service] |
| 未绑定会话继续 | `session-add` → 选模 → `--terminal-approval followup CHAT_ID REQUEST_ID PROMPT ask` → `waiting_budget` → `continue` | macOS 及两版 Ubuntu ARM64 的独立 owner 均已验证合法空绑定，续接不新增目录。`path/project/device/inode` 须明确为空，工作区版本须正且一致。目录被替换、残留字段、模型不匹配、旧待决及取消均拦截。用例经桌面 SDK 选模，设置 `maxRounds=1`，两次模型请求只提交一次 `job_list`。未覆盖交互式确认与 GUI 移交。分批结果见第八节 | [原失败与复测](../reports/qa20/cli-unbound/REPORT.md) · [独立回归][unbound] · [实现][owner-src] |

桌面任务的 `REQUEST_ID` 和 `NEW_REQUEST_ID` 使用 1–128 个英文字母、数字、下划线或短横线。`start` 和 `followup` 可在子命令前加 `--stdin` 并省略 `PROMPT`，保留末尾项目或模式。管道读至 EOF，最多 65536 字节，服务另限 16384 个 Unicode 码点。相同请求号和相同请求对应原任务，改参会冲突。提交中断先查原任务或复用原请求号，不换号重放。

## 五、状态、失败诊断和实际效果

| 核对对象 | Command 可跑命令 | 通过条件与边界 | 已有回归 |
| --- | --- | --- | --- |
| 等待与取消 | 在线 `wait TASK_ID [SECONDS]`、`cancel TASK_ID` | 等待默认 30 秒，范围 1–3600 秒。排队、运行、等凭据时继续。遇审批、轮数暂停或终态时退出 0，须看 `data.state`。超时 124，不存在或响应损坏 1，失联或身份变更 69。等待超时或中断不取消任务，也不自动重连、批准或续接。`cancel` 只发请求，须再查终态和效果 | [waiting / wire / locked][readonly] · [取消与重启][owner] |
| 结果与分页 | 在线 `status TASK_ID [OFFSET [LIMIT]]` | 读 `data.state`、`chat_id`、`cancel_requested`、`effects_may_have_occurred`、`native_recovery_required`。终态正文按 UTF-8 **字节**续读，单页 1–16384 字节。按 `next_offset` 前进，切开字符时回到上一有效偏移并增大页长 | [IPC 与长结果][controls] · [协议](../modules/native_command/protocol.c) |
| 失败原因 | 在线 `status TASK_ID` 的 `data.diagnostic`，`wait` 仅给摘要 | 只有 Command 提交的失败任务（`data.state=failed`）才展示有效诊断。看 `diagnostic.status`、`transportObserved`、可选 `lastHttpStatus` 和 `approvalObserved`。后者包含策略判定，不能据此推断用户看过弹窗或同意。部分 `budget` 给出 `context` 的窗口估算及能否调大。旧任务、进入模型回合前的错误可能没有诊断。只取本任务的记录 | [原缺字段](../reports/qa20/mac/diag-red/cli_desktop_owner.log) → [6 项复验](../reports/qa20/mac/diag-green1-run.log) · [跨任务重启保留](../reports/qa20/mac/broad12/cli_desktop_owner.log) |
| 进度和工具 | 只读 `progress CHAT_ID`、`actions CHAT_ID [BEFORE_ID]` | 宿主 → CLI。最近运行、待办、工具名、`stage` 和已有 `outcome`。省略实参及结果原文。进度不能授予权限，`completed` 只说明模型回合结束 | [工具记录](../tests/desktop_tool_records.py) · [actions][controls] |
| 文件与授权 | 只读 `receipts CHAT_ID [BEFORE_ID]`、`grants CHAT_ID [BEFORE_ID]` | 回执 `grant` 对授权 `id`，可用时再按授权 `recordID` 对工具 `id`。分别核对 `allowed`、`originKind`、可选 `via`、`executionStatus` 和文件状态 `prepared`、`applied`、`failed`、`unknown`。不输出路径、哈希、正文、审批人或理由 | [分页与隔离][readonly] · [文件历史](../tests/desktop_file_history.py) · [授权审计](../tests/desktop_approval_audit.py) |
| 聊天目标 | 摘要 `goal`，显式身份下读取正文 `goal-detail`，独占时用 `goal-create`、`goal-edit`、`goal-limit`、`goal-pause` 和 `goal-resume` | 修改既有目标要求 ID 和版本一致。创建、编辑通过标准输入传正文。写入返回 `scheduled: false`，在 Copilot 启动执行。活动状态不表示模型正在运行 | [命令和限制](cli.md#查看和修改聊天目标) · [身份、冲突及重开](../reports/qa20/mac/goals13/cli_desktop_goal.log) · [实窗两回合](../reports/qa20/mac/goalui4.log) |
| 提醒 | 只读 `schedules CHAT_ID [TARGET_MS ID]` | 未归档主聊天的有效提醒按时间和 ID 升序，每页 64 条，续页传 `next.targetMs`、`next.id`。不返回标题和提示词，查询不投递 | [64+1 条提醒][readonly] · [已有提醒执行](../tests/cli_desktop_schedule_owner.py) |

**区分失败和暂停**　[macOS owner 预算用例](../reports/qa20/mac/broad12/cli_desktop_owner.log)的 `selectedWindow=8192`，估算 `minimumWindow=8799`。该次任务在传输和审批前失败，`continue` 被拒绝。另一个窗口为 65536 的用例中，取消后无文件回执，批准一次则有一条已应用回执。这里的数值仅对应这组输入。诊断不披露提示词、模型响应正文、工具参数或密钥。

**从任务查到效果**　用 `TASK_ID` 查 `status`，将同一身份下返回的 `data.chat_id` 赋给 `CHAT_ID`，再查下列三张表。各自按记录编号倒序，每页最多 50 条。回执用 `cursor`，授权和工具记录用各自的 `id`。只在 `has_more` 为真时传回**同一张表**的 `next_before`，保留 64 位精度。工具、授权与回执按聊天列出，须核对对应记录，不能把同聊最新一条归给指定任务。

~~~sh
dunlin --desktop-data "$ROOT" --identity "$IDENTITY" status "$TASK_ID"
dunlin --desktop-data "$ROOT" --identity "$IDENTITY" actions "$CHAT_ID"
dunlin --desktop-data "$ROOT" --identity "$IDENTITY" grants "$CHAT_ID"
dunlin --desktop-data "$ROOT" --identity "$IDENTITY" receipts "$CHAT_ID"
~~~

批准不保证落盘，零文件回执也不能排除其他工具产生效果。`prepared`、`unknown` 或要求原生恢复时，回 GUI 核对文件历史、当前内容与待决状态。Command 没有确认恢复、强清或重放命令。[只读字段][views] · [效果检查点](../tests/native_task_effect_checkpoint.py)

## 六、GUI 专属操作与 Command 独立入口

| 能力 | 有效入口 | 不能据此推断的能力 | 已有回归 |
| --- | --- | --- | --- |
| 附件、排队、计划与协作 | GUI 选择或移除附件、排队或插入、审计划、管理协作。Command 桌面任务只给正文 | `draft-save` 不改附件队列。Compact 的 `--image PNG` 不能附到 Copilot 草稿上。`progress` 不控制子代理 | [附件](../tests/desktop_attachment_queue.py) · [计划](../tests/desktop_plan_review.py) · [协作](../tests/desktop_agents.py) |
| 知识、扩展与提醒 | `--local-knowledge owner` 开启已有本地检索，`--compat-assets ABSOLUTE_DIR owner` 恢复已启用兼容引擎。owner 可处理已有到期提醒 | 无知识导入、插件安装或日程增改子命令。定时回合没有交互式审批应答器 | [检索](../tests/cli_desktop_knowledge_owner.py) · [插件](../tests/desktop_plugin_configuration.py) |
| 工具限制和 MCP | `--ptc-only` 配合项目与终端审批，仅暴露 `run_code`。`--persistent-shell` 仅 Linux，要求终端审批，两者互斥。`dunlin-mcp --descriptor ABSOLUTE_FILE` 是独立桥 | 需匹配宿主和资产。默认 owner 回归不含两条可选路径。入站 MCP 由 GUI 开启，六工具不提供 Command 的 `followup`、终端审批或目录分页 | [owner 可选场景][owner] · [MCP](../tests/mcp_server.py) · [服务协议][service] |
| 独立 Compact | `dunlin help`、`dunlin version`。独立配置用 `dunlin --config FILE` 接 `init`（写配置）、`models`、`doctor`、`plugins`、`tools`、`validate`。交互 `chat` 可用 `/model`、`/last`、`/permissions` | 管理独立配置与当前进程。`doctor` 不证明桌面账号或远端配额可用。进程内授权不随会话恢复 | [基础命令](../tests/cli.py) · [进程策略](../tests/cli_policy.c) |
| 脚本按人续聊 | `dunlin --config FILE --session-owner PERSON --session THREAD --json --stdin run`，同配置、模型、主体和会话可改用 `resume`。查 `sessions` 或带 `--session THREAD` 的 `history` 时去掉 `--stdin` | 宿主认证后分配稳定主体标识。`--events` 逐行输出，`history` 只读已提交事件，可能含工具参数。管道正文不回答审批。`--session-owner` 无法切换 Copilot 身份 | [分人、分模型及非交互拒绝](../tests/cli_machine.py) · [C 运行时](../include/dunlin/compact/runtime.h) |

## 七、通用 SDK 的独立验收

| 验收项 | 端令提供的接口 | macOS 隔离回归 |
| --- | --- | --- |
| 版本与授权 | 调用 dunlin_agent_sdk_check_v1 核对结构尺寸、ABI 和所需能力。宿主另行注入凭据、身份和审批 | [能力协商](../reports/q23/sdk/mac1/capabilities.log) |
| 会话与调度 | 同一会话保留单写者。重开后从已提交事件继续，不重复投递 | [会话恢复](../reports/q23/sdk/session1/run.log)和[文件调度](../reports/q23/sdk/mac1/file_delivery.log) |
| 无模型单动作 | ah_local_action_run_v1 检查主体、动作和参数。AH_UNKNOWN 保留待决记录，ah_local_action_pending_v1 只查不派发 | [动作矩阵](../reports/q23/sdk/mac1/local_action.log)和[并发](../reports/q23/sdk/mac1/contention.log) |

应用插件和整机验收由消费项目维护。这里仅记录 SDK 的可观察行为。

## 八、批次结论与待核对项

| 范围 | 已有结果 | 证据边界 |
| --- | --- | --- |
| 本轮 macOS | **pass** · [签名 Debug](../reports/qa20/mac/xcode-normal5.log) 与 [broad17](../reports/qa20/mac/broad17/results.json) 108/108，含 14 项命令测试。三档权限、普通文件写入、重启保留见[实窗](../reports/qa20/mac/permgui14.log) | 协议测试链接 pinned15 测试库。上轮 [Python 测试进程异常](../reports/qa20/mac/step-retry-sigbus.json)发生在读取 WAL 索引时。辅助 SQL 改用独立进程后，[强制中断测试](../reports/qa20/mac/broad17/step_retry.log)通过 |
| 本轮 Ubuntu ARM64 | **pass** · [18.04](../reports/qa20/ubuntu/bionic-broad11/results.json) 和 [24.04](../reports/qa20/ubuntu/noble-broad11/results.json) 各 105/105，各含 14 项命令测试。两版使用安装后的程序和共享库 | GTK 以 X11 和 Wayland 无头环境测试。另有[并行读压力失败](../reports/qa20/ubuntu/noble-disk5-probe.log)，[慢存储独立复验](../reports/qa20/ubuntu/noble-slow1-probe.log)验证了预算内完成和超出预算停止 |
| 模型、草稿与目标 | [服务商](../reports/qa20/mac/provider6-flow.log)保存后命令可用，空白密钥编辑保留原凭据。[草稿](../reports/qa20/mac/draftui4.log)按摘要清空。[命令行建目标](../reports/qa20/mac/gcliui3.log)由用户在 Copilot 主动恢复，运行两轮达上限，重开未重放 | 仅验证独立身份和合成凭据。保存不等于已产生推理。真实 CPU 推理的两轮结果见 [Mac](../reports/qa20/mac/realgui8.log)、[18.04](../reports/qa20/inference/bionic-gtklive7.log)和 [24.04](../reports/qa20/inference/noble-gtklive10.log) |
| macOS 桌面版 Command | **pass** · [broad12](../reports/qa20/mac/broad12-run.log) 107/107，其中 CLI 用例 13/13（`cli_machine` 和 12 项 `cli_desktop_*`），含 [未绑定继续](../reports/qa20/mac/broad12/cli_desktop_unbound_owner.log) | [Debug 命令与 pinned12 测试库](../reports/qa20/mac/broad12/results.json)。[broad11 截止失败](../reports/qa20/mac/broad11/context_deadline.log)与[定向复验](../reports/qa20/mac/deadline-c12-run.log)分别保留。不能外推发布版或所有实窗交互 |
| macOS 实窗 | **pass** · [草稿](../reports/qa20/mac/draftui2.log)、[外部权限与取消](../reports/qa20/mac/remote-green2.log)、[CPU 两轮历史](../reports/qa20/mac/realgui4.log)各有记录 | 本地审批面板 [permgui7](../reports/qa20/mac/permgui7.log) 未找到拒绝控件，保留 **fail**。[permgui8](../reports/qa20/mac/permgui8.log)、[permgui9](../reports/qa20/mac/permgui9.log) 和 [permgui10](../reports/qa20/mac/permgui10.log) 均见面板，拒绝后无写入，重开三档保持。[焦点复核](../reports/qa20/mac/focus8.log)另验手动回查和焦点行为，原故障原因未确认 |
| 三端未绑定继续复验 | **pass** · [macOS goals13](../reports/qa20/mac/goals13/cli_desktop_unbound_owner.log)、[18.04 unbound10](../reports/qa20/ubuntu/bionic-unbound10/cli_desktop_unbound_owner.log)、[24.04 unbound10](../reports/qa20/ubuntu/noble-unbound10/cli_desktop_unbound_owner.log) 均从轮数暂停继续到完成，重启后不重放。两版 Ubuntu [本次专项](../reports/qa20/ubuntu/full-unbound10.log)各 3/3 | [Mac](../reports/qa20/mac/goals13/results.json)、[18.04](../reports/qa20/ubuntu/bionic-unbound10/results.json)、[24.04](../reports/qa20/ubuntu/noble-unbound10/results.json)记录的用例摘要均以 `79e9e253` 开头。Linux 用例还检查未绑定时提供作业查询，未开放作业启动、取消或 shell。专项通过不改变以下历史批次结果 |
| Ubuntu ARM64 原失败 | [18.04 broad8](../reports/qa20/ubuntu/bionic-broad8-run.log) 与 [24.04 broad8](../reports/qa20/ubuntu/noble-broad8-run.log) 各 103/104。CLI 子集各 12/13，`cli_desktop_unbound_owner` 为 **fail** | [18.04 原因](../reports/qa20/ubuntu/bionic-broad8/cli_desktop_unbound_owner.log)和 [24.04 原因](../reports/qa20/ubuntu/noble-broad8/cli_desktop_unbound_owner.log)均为首次暂停后工具清单未含 `job_list`，断言先于 `continue` 失败。仅凭该批无法判断续接结果 |
| Ubuntu ARM64 中间失败 | `unbound9` 的未绑定用例为 **fail**。[18.04](../reports/qa20/ubuntu/bionic-unbound9/cli_desktop_unbound_owner.log) 与 [24.04](../reports/qa20/ubuntu/noble-unbound9/cli_desktop_unbound_owner.log) 的首轮均为 `failed`，模型请求数为 0 | 两版 `transportObserved` 和 `approvalObserved` 均为假，尚未到达 `waiting_budget`。与 `broad8` 失败位置不同，均未执行 `continue` |
| Ubuntu ARM64 历史对照 | [18.04 broad7](../reports/qa20/ubuntu/bionic-broad7-run.log) 和 [24.04 broad7](../reports/qa20/ubuntu/noble-broad7-run.log) 各 103/103，该批未包含未绑定继续用例 | [18.04](../reports/qa20/inference/bionic-gtklive5.log) 和 [24.04](../reports/qa20/inference/noble-gtklive5.log) 的 GTK 两轮推理与 Command 读回只覆盖对话历史 |
| 完整交接 | **pass** · [同一聊天和任务](../reports/qa20/mac/hand1.log)从空会话开始，交互式 `switch-model` 后由 Copilot 打开，正常退出后交给命令宿主。两次模型请求，一次 `job_list`，轮数暂停，重启命令宿主后继续，Copilot 重开显示已完成 | [暂停](../reports/qa20/mac/native-hand1/waiting_budget.json)和[完成](../reports/qa20/mac/native-hand1/completed.json)使用相同任务 ID。[可见消息](../reports/qa20/mac/native-hand1/messages.json)按原文核对。只覆盖 macOS 回环、空历史和只读操作 |

[main]: ../dunlin-command/src/main.c
[identity]: ../dunlin-command/src/desktop_providers.c
[edit]: ../dunlin-command/src/desktop_settings.inc
[views]: ../dunlin-command/src/desktop_views.inc
[owner-src]: ../dunlin-command/src/desktop_owner.c
[service]: ../modules/native_task_service/service.c
[gui]: ../dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceStore.swift
[gtk]: ../dunlin-copilot/linux/chat.c
[local]: ../include/dunlin/compact/local_action.h
[workspace]: ../tests/cli_desktop_workspace.py
[controls]: ../tests/cli_desktop_controls.py
[draft]: ../tests/cli_desktop_draft.py
[owner]: ../tests/cli_desktop_owner.py
[readonly]: ../tests/cli_desktop_readonly.py
[unbound]: ../tests/cli_desktop_unbound_owner.py
