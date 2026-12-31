# 公共组件与宿主接入

共同业务行为由 C 组件实现，Dunlin GUI、Command 与其他宿主通过接口使用。
移植目标是保留组件源码，只增加宿主或插件适配。拆分依据是实际依赖和调用契约，
避免把窗口、产品目录或具体厂商账户隐式带入公共组件。

本仓库维护共享核心、公开接口和独立宿主回归。消费项目维护自己的应用插件、配置、发布及整机验收。发现共享组件报错时，先用独立宿主复现，再在对应组件中修复。多用户身份边界见[访客身份契约](multi-user.md)。

## 当前边界

| 组件 / 接口 | 依赖与职责 | 宿主需要提供 |
| --- | --- | --- |
| `modules/model_credentials` / `model_credentials.h` | C 标准库；凭据解析编排，不访问系统钥匙串或账户数据库 | 不透明凭据引用、vault 回调、可选账户解析插件；回调返回 malloc 所有的 UTF-8 字符串 |
| `modules/provider_catalog` / `provider_catalog.h` | json-c；在调用方快照中按服务商编码和模型查找，歧义时拒绝 | providers/models 数组；返回的行借用于该快照，组件不读写配置 |
| `modules/catalog/plan.c` / `catalog_plan.h` | C11 标准库；从调用方快照解析精确依赖，输出依赖优先的序列 | 调用方提供版本查询、依赖枚举和结果内存。签名、平台兼容、安装状态和下载安装由 Desktop 适配。 |
| `modules/agent_policy` / `agent_policy.h` | C 标准库；取宿主与工作区工具权限中更严格的策略 | 显式策略；未知值拒绝，结果不是单次工具审批 |
| `modules/tool_batch` / `tool_batch.h` | C11 标准库；滚动补位、独占屏障、按调用顺序提交及取消后收尾 | 工具分类、批准和持久 guard、线程票据、结果存储与提交。独立 POSIX 宿主、Compact 和桌面调用级审计已验 |
| `modules/result_capture` / `result_capture.h` | C11、json-c、SHA256 和 Compact 结果预留接口。macOS 后端为完整原始工具回执预分配物理存储，并保留绑定、确认及恢复状态。 | 宿主注入私有目录、配额、可信来源与作用域、结果容量及事务回调。独立宿主和 Loop 已验证此组件。桌面工具路由和下一模型请求的接入仍待验证。 |
| `modules/agent_schema` / `agent_schema.h` | C11、json-c；匹配 Agent 结构化输出的对象 schema 子集 | 宿主提供不可变 JSON 树，负责结果的审批边界、终止和持久提交 |
| `modules/process_jobs` / `process_jobs.h` | POSIX 线程与 SQLite；macOS 可选 content_hash 与注入目录 fd 的8MiB日志；后台作业范围、可读输出游标、终态持久化和 owner 丢失恢复 | 独立数据库连接、排他 owner、作用域和已经授权的 worker。工作区适配器复用 Compact 进程监管。宿主可在事务外显式调用 `dl_process_jobs_prune_terminal`，满额时按最旧顺序回收已完成、失败、取消记录，目标为上限一半。保留运行中、取消中和未知效果；仍满额时返回 `DL_JOB_CAPACITY`，提交接口不自行淘汰记录。 |
| `modules/identity` / `identity.h` | POSIX、SQLite JSON1、json-c；身份目录、单写租约、只读快照及 epoch 切换 | 当前系统用户私有目录；宿主负责认证、打开目标数据域和撤销旧投影 |
| `modules/knowledge/graph_store.c` / `knowledge_graph.h` | C11、SQLite JSON1、FTS5 和 `unixepoch()`；共享桌面图表、关系修订、证据引用和有界一跳读取 | 宿主确认物理数据域、租约和 principal，序列化 SQLite 连接并校验证据 |
| `modules/persistent_shell` / `persistent_shell.h` | C11；单会话串行提交、Bash 输出帧、字节预算、终态与重置 | 宿主注入随机源及 Bash 传输层，负责身份和逐次审批。Linux 通过 `persistent_shell_workspace.h` 接入 Compact 工作区适配。macOS Desktop 的私有传输层依赖 CoreFoundation、libproc 和现有签名 helper，由宿主显式传入已认证 helper 与目录 FD；通用组件不发现应用路径。 |
| `modules/native_command` / `native_command.h` | json-c 与服务商查找组件；无状态 Command 协议适配 | 公开 catalog/start/status/cancel 回调；宿主负责执行、身份、审批和脱敏 |
| `modules/native_task_service` / `native_task_service.h` | POSIX 本地队列与持久日志；不执行模型 | 已持有数据域租约的宿主、私有目录、日志与运行命名空间；显式选择 Command/MCP，二者不互相隐式开启 |
| `modules/local_transport` / `local_transport.h` | POSIX Unix socket；同用户私有连接与有界请求 | descriptor、预期协议与超时；失败不自动重放请求 |
| `modules/account_credentials` / `account_credentials.h` | 可选厂商账户插件；依赖现有 DeepSeek/套餐账户模块及其存储、网络依赖 | 私有数据目录与 vault；其他宿主可替换此插件，通用凭据组件无需修改 |
| `modules/native_vault_macos` / `native_vault_macos.h` | macOS Security/CoreFoundation 适配 | service 命名空间；交互策略；无交互访问时由宿主提供适当的认证上下文 |
| `dunlin-copilot/linux/native_vault.c` / `native_vault_linux.h` | Linux Secret Service、libsecret/GLib 适配 | service 命名空间与数据域；不能当作无 libsecret 的通用库 |
| `modules/context/recent_turns.c` / `context_recent_turns.h` | C11 标准库；按最近普通提问及其相邻排队附件选定保留起点，无堆分配 | 宿主注入稳定的行元数据读取、读取次数预算及可选取消回调。Desktop 的按轮保留和手动整理使用该起点；按词元保留另由压缩器选取。 |
| `modules/context/checkpoint_candidate.c` / `context_checkpoint_candidate.h` | C11 标准库；验证派生投影确有缩减、严格低于输入上限且未取消，无堆分配 | 宿主提供缩减前后同单位的测量值、输入与工具 schema 成本及取消状态。Desktop 负责验证原文来源，并在同一保存点提交来源清单和摘要。 |
| `modules/context/strategy.c` / `context_strategy.h` | C11 标准库；按输入预算比例判断旧策略和本地提示线；`compaction-basic` 的窗口、余量和保留区计算见[桌面设计](desktop.md) | 同单位输入成本、输入预算、已验证的阈值和自动开关；选择历史、实际摘要与恢复仍由压缩器负责 |
| `modules/context/tool_result_pruner.c` / `dunlin/compact/tool_result_pruner.h` | C11 标准库；按 Unicode 码点剪枝 UTF-8 文本，不读取会话或改写输入 | 宿主选择历史工具文本和配置。`dc_tool_result_pruner_prune_text` 返回 1 时调用方 `free(*out)`，0 表示沿用原文，−1 表示参数、编码或处理失败。 |
| `modules/context/advice.c` / `context_advice.h` | C11 标准库及 budget/target_meter；精确比较满足策略的窗口与最大有效窗口的参考输入费用，无分配或 I/O | 完整且同目标的 full/protected 测量、可信能力、稳定单调的实际策略谓词、公开价格与计费线路/版本/有效期、时钟。规划额度是含协议余量的输入上限；缺价不是零价 |
| `modules/content/window.c` / `content_window.h` | json-c、通用 SHA256 和 Compact 独立 UTF8 校验；纯文本分页，不访问文件、环境或应用状态 | 显式文本、显示路径、字节范围和编码结果预算；返回完整内容 SHA256，文件安全与输入大小由宿主负责 |
| `modules/terminal_display` / `terminal_display.h` | POSIX 终端展示适配；转义终端控制数据 | 输出流；不是权限层，也不是 GUI 渲染器 |

Agent 执行仍由 `dunlin-compact/runtime` 和已装配的 Loop/工具服务负责。
桌面配置的持久化与模型设置映射仍在 C registry 中；无状态查找组件不另建一份配置。
GUI 与 Command 不能同时打开同一数据域作为写入者，也不能用复制配置或明文令牌文件
绕过租约。原生窗口、账户登录交互、钥匙串授权和最终展示由各宿主适配。

POSIX 队列、系统钥匙串和桌面 SQLite 服务各有平台要求；不能因此声称 ESP32、Windows
或外部应用已完成集成。宿主如果不需要桌面 IPC，可直接嵌入核心和所需组件，提供自己的
工具/审批/凭据/传输接口，不必移植 Dunlin 桌面窗口。

参考费用组件计算的是输入容量对应的公开价格情景，未使用的容量不会因此计费，
结果也不代表当前草稿账单或自动费用上限。估算输入保留不确定性；必要信息缺失、
过期或不匹配时不产生建议。macOS 设置可通过公开目录刷新已支持的 DeepSeek 账户线路参考价。
桌面服务在普通保存前重新校验建议来源，独立保存已应用建议的公开凭据与窗口。
标准 App 的应用、恢复和下一次模型请求仍需宿主验收。本地模型资源建议需要真实部署观测。

## 插件层边界

Dunlin C 的插件分三类，各有独立接入条件：

**Node/DSH 插件**：通过 `compat/dsh` 和 `hosts/node-dsh` 接入。需要用户环境已安装
或显式准备了匹配版本的 Node 运行时；当前固定资产使用 Node 26.13.0，安装/升级入口与边界见 [DSH 兼容](dsh-compatibility.md)。已验证的 DSH rc.3/rc.4 插件按
`dsh-compatibility.md` 声明的范围使用；未验证的插件可以按安装器契约尝试，不能保证安装或运行成功；
Dunlin C 不承担 Node 侧兼容性修复责任。Node 是用户显式信任的完整宿主进程，不是文件/网络沙箱；C 所有者握手后才启动，工具调用仍经过 C 审批。

**Python 插件**：通过 `hosts/python` 接入。需要用户环境已安装 Python 3。
Python 使用独立宿主进程，C 宿主控制生命周期和工具注册；独立进程不等于 OS 沙箱，完整原生接入仍需验收。

**C/C++ 原生插件**：直接链接到 Dunlin C 核心，通过插件 ABI 注册工具和事件。
无需 Node/Python 运行时；依赖 POSIX、ROS2 或平台 SDK 的插件不能因此推定可用于 ESP32。各目标须分别构建和验收。
规划中的原生插件包括：蓝牙 Mesh 插件（对接天猫精灵/HomeKit/米家/小爱同学等生态的
家居设备；实际协议、网关与平台授权逐项确认）、ROS2 数据链路插件。
各插件单独立项并按插件 ABI 验收，不预先宣称可用。

## 独立宿主验证

### 身份组件

在 POSIX 构建环境中生成或暂存公开头与静态库。Linux 构建需要 SQLite 和 json-c
开发头及 pkg-config，macOS 复用 Makefile 的 `JSON_C_PREFIX`。

```sh
make install-identity BUILD="$PWD/build/identity" PREFIX="$PWD/build/identity-sdk"
sdk="$PWD/build/identity-sdk"
cc -std=c11 -I"$sdk/include" host.c -L"$sdk/lib" -ldunlin-identity \
  $(pkg-config --cflags --libs json-c sqlite3) -o host
```

上面的链接命令适用于 Linux。macOS 在仓库根目录执行
`JSON_C_PREFIX=${JSON_C_PREFIX:-$(sh scripts/macos-json-prefix.sh)} || exit 1`，
再将 pkg-config 参数替换为 `"$JSON_C_PREFIX/lib/libjson-c.a" -lsqlite3`。
宿主只需包含 `<dunlin/identity.h>`，
并用 `free()` 释放 JSON 字符串。SQLite 需要支持 JSON1 和本地 WAL 自带的共享内存
文件。建议先用 `dc_identity_snapshot` 取查询视图，在宿主完成认证并成功打开目标
数据域后，由持有租约的宿主提交带预期 epoch 的选择。共享身份成员限制仍由组件校验。
macOS 访客的管理、修订绑定和候选接口在 `identity.h`，对话入口 `dc_guest_chat` 在 `desktop.h`，需链接桌面服务。独立身份库包含现用身份实现、严格 JSON 解析及 UTF-8 校验，不需要 Compact Agent、GUI、
账户配置或知识库。归档和独立宿主记录见
嵌入身份组件验收（本地记录）。

### 轻量关系图

宿主可从 `CURRENT-VERSION.json` 的 `components.compact.embedded_sdks` 找到身份
和关系图的版本、ABI、归档及清单哈希。图谱使用如下独立构建和链接方式。

```sh
make install-knowledge-graph BUILD="$PWD/build/graph" PREFIX="$PWD/build/graph-sdk"
sdk="$PWD/build/graph-sdk"
cc -std=c11 -I"$sdk/include" host.c -L"$sdk/lib" -ldunlin-knowledge-graph -lsqlite3 -o host
```

可通过 `SQLITE_CPPFLAGS` 指定部署用 SQLite 头。Ubuntu 18.04 的交付测试使用项目
锁定的 SQLite 3.54.1 及 FTS5 构建选项，Ubuntu 24.04 还用系统 SQLite 3.45.1
重验了相同归档。图谱库不捆绑 SQLite，宿主按目标配置链接。

宿主持有写入租约并传入数据库连接及已核验的 principal。`put` 以修订 0 新增关系，
以当前正修订更正方向、类型或证据引用。相同请求紧邻重试返回已提交修订。撤销
生成新的修订并保留历史，从一跳读取中隐藏该关系。每条记录只保存证据 ID 和 SHA-256，
证据内容及校验由宿主保管。关系和桌面其余图记录共用 owner、事务及历史表。轻量入口
不会建立向量表或索引队列。验证范围见
嵌入图谱验收（本地记录）。

### 逐人 Compact 会话清理

认证后在宿主串行队列调用 `dunlin_set_session_owner`，再用
`dunlin_turn_for_model` 写入。新增检查点把不透明人物 token、公开会话 ID 和
模型身份放在同一次原子提交里。同一物理存储中的人物可以使用相同公开 ID，
其历史仍各自独立。会话列表和事件读取继续限定当前人物及模型。旧记录没有
持久归属，切换到已认证人物时不自动接入旧记录。

宿主完成逐人清理的认证和确认后，调用 `dunlin_preview_session_purge` 读取数量
及审阅 token。将该 token、人物 token 和新生成的请求 ID 持久保存，再调用
`dunlin_apply_session_purge`。审阅后目标改变会拒绝，无需去逐个确认模型。
目录锁覆盖整个物理会话存储，清理批准的各代际和已移出配置的模型记录。
若遇到恢复状态，用原请求 ID 和 token 重试。中途中断会暂停该存储的普通访问，
直到重试完成。完成回执可重复查询。旧的无归属记录报告数量并保持原状，
由宿主另行依据作者证据处理。此接口只处理 Compact 本地检查点和可核验的临时文件。

清理启用前需停止未实现目录门控的旧客户端。Linux ARM64 包和链接命令见
逐人会话 SDK 验收（本地记录）。

### 宿主事务中的关系与人物撤销

已维护人物库的宿主可用独立的 `<dunlin/host_knowledge_graph.h>`，链接目标仍为
`libdunlin-knowledge-graph.a`。在已有写入事务中调用 `dc_host_graph_prepare`
创建 `dunlin_host_*` 关系表。写入、修订、撤销及清理各有保存点，宿主用同一次
COMMIT 或 ROLLBACK 处理其人物库和图谱。关系表由宿主选作该集成的关系存储。

传入的授权回调可在同一连接读取当前有效人物、域权限和需明确批准的跨账户端点。
授权以账户和人物的组合标识为准。读取按指定域和人物分页，每行重新检查两端；
分页游标仅用于受信宿主继续扫描。逐人撤销时，宿主在一个事务中停用该人物和
调用 `dc_host_graph_erase_person`。该调用删除现存相连边及其历史，并移除其他边
的旧版本中对该人物的端点引用。保留无关的现存关系与历史。宿主持久管理撤销标记，
拒绝再次写入已撤销人物，另行管理证据库、备份及物理存储回收。

“删除此关系”可在宿主已打开的事务内调用 `dc_host_graph_erase_relation`，传入关系域、ID
和用户确认时所见的当前修订。授权回调需分别允许 `DC_HOST_GRAPH_ERASE_RELATION`
在该域及该边的两端。事务提交后，选中关系及其全部关系历史已从表中删除，也支持
清理已撤销的关系。修订过期返回 `DC_GRAPH_CONFLICT`，查无此关系返回
`DC_GRAPH_NOT_FOUND`。宿主应保留该 ID 的防复用约束，按自身策略管理证据、SQLite
存储页和备份。

该入口使用 SQLite 关系表。旧单属主入口继续使用桌面图表。包、版本、ABI 和哈希
见 `CURRENT-VERSION.json`，运行结果见
宿主事务图谱验收（本地记录）和
单条关系删除验收（本地记录）。

### 凭据和策略组件

```sh
python3 -B scripts/test-reusable-host.py \
  --json-prefix build/native-deps/macos26 \
  --report reports/<owned-report>/reusable-host.json
```

`--json-prefix` 指向宿主工具链匹配的 json-c 静态安装目录。脚本将三个原有组件作为
C11 对象编译，再用 `tests/reusable_host.cpp` 这个独立 C++17 宿主链接、运行。
不链接 Dunlin 应用、桌面数据库、厂商账户模块或原生钥匙串，也不读取用户配置。
它验证注入 vault/账户插件、无认证时不读取凭据、未知认证不隐式回落、服务商隔离、
歧义模型拒绝，以及权限取交集。编译和执行命令、输入/二进制哈希、结果写入新报告；
临时对象与可执行文件在成功或失败后自动删除，旧报告不会被覆盖。

这是有限的独立宿主与 C/C++ 链接证据。它没有验证所有组件、真实厂商授权、
外部应用生命周期接入、Qt 界面或 Ubuntu 发布包；这些仍需各自的集成证据。

`include/dunlin/agent_presentation.h` / `modules/agent_presentation` supplies
bounded UTF-8 action/outcome summaries and a natural-language Agent communication
contract. Dependencies: json-c and Compact's standalone UTF-8 validator. No UI,
filesystem, vault, model transport or application paths. Hosts retain role identity,
render summaries as plain text, keep raw parameters/results in diagnostics, and
must not infer task completion from a successful tool. The desktop orchestration
adds the communication contract only to new project-tool turns; admitted pending
turns keep their frozen prompt. Prompting encourages useful explanations but does
not prove real-model compliance or reveal private reasoning.

The same header exposes allocation-free C11/C++ predicates without link dependencies.
Use `dc_agent_needs_review` and `dc_agent_limit_for_model` to distinguish a current
limit from a notice eligible for display. Pass the current record's matching
run IDs and model comparison as facts to `dc_agent_restart_matches`. The host
must still revalidate ownership, credentials, receipts and admission before
continuing. `dc_agent_unfinished_after_reply` takes the total and completed count
from one canonical progress snapshot. It never schedules a task.

The linked presentation component also validates plain decimal balances and
quota windows. Use the sign returned by `dc_agent_balance_amount` before display
rounding. Collect all windows with `dc_agent_quota_window` and pass one sample to
`dc_agent_quota_recheck`. Keep the ticket and prior observation keys in the host.
A missing window makes coverage incomplete. Retain blocked keys until a fresh
observation at or after their reset. Use the earliest outstanding reset for the
next check and the provider retry deadline as its lower bound. The result
does not authorize a model request. Static hosts must relink.

`include/dunlin/portal_capture_linux.h` / `modules/portal_capture/linux/portal.inc`
provides optional asynchronous Linux screenshot requests through the freedesktop
Screenshot portal. A Linux host compiles the implementation once in a C translation
unit (Dunlin uses `dunlin-copilot/linux/portal_capture.c`), links GIO >= 2.50 and drives
the initiating GLib context. It supplies a window handle or the permitted empty
parent, consumes one completion callback and validates the returned URI before
opening a file. Cancellation, timeout and host destruction detach or complete the
callback; late portal replies cannot revive a cancelled capture. This component
does not depend on GTK, know application paths, import a file, delete portal files,
or enter the Compact SDK. A working desktop portal backend remains a deployment
requirement; private Xvfb/DBus peers cannot establish Wayland compatibility.

Linux `ui_window_owner` 与 `ui_*_on` 是 GTK 3 宿主展示辅助接口，依赖 GTK UI
线程及显式的借用窗口/控件。它们不读取焦点、数据目录、钥匙环或模型状态，也不
改变审批结果。原主窗口包装接口继续可用。该适配不属于 Compact SDK；Qt
宿主仍须提供自己的窗口展示适配，不能据此声称 GTK 窗口可直接用于 Qt。

`include/dunlin/agent_progress.h` / `modules/agent_progress` is an optional C11/json-c task-list tool wrapper and committed-message projection. Hosts inject the base tool service, owning session, explicit parallel policy, persistence and rendering; no OS, vault or product paths. Independent C host, desktop integration and scoped native UI evidence are tracked in [task progress](agent-task-progress.md). Minimal Compact hosts must opt in; this does not establish integration with any particular application.

`include/dunlin/environment_inventory.h` / `modules/environment_inventory` is an
optional POSIX environment metadata adapter with injected cwd descriptor, command
PATH and OS release file. It never executes discovered programs. Dependencies,
limits, ownership and threading are stated in the public header; independent host
verification is in `tests/environment_inventory.c`. See
[Agent turn feedback](agent-turn-feedback.md) for inventory versus package/version
claims, desktop outcome roles, unknown-effect recovery and native curl limits.

## 独立任务链

`tests/reusable_agent_host.cpp` 以独立 C++17 进程装配 Compact Agent 和 POSIX 会话服务，
链接现有 C 凭据、服务商选择和工具策略组件。宿主注入数据根、会话命名空间、时钟、
凭据读取、HTTP 传输、工具注册和逐次批准。现有 Agent 循环仍负责状态提交和执行顺序。
`ah_linux_sessions` 是当前 POSIX 工厂名，在 macOS 和 Linux 运行，目录和所有会话租约
由宿主负责。调用方单独管理服务生命周期及传输凭据。

独立宿主向回环服务发出真实 Chat HTTP 请求，在自有目录观察批准写入、原回合续跑、
并发写者拒绝、取消和进程中断。可核实的工具结果可用于继续回合。外部效果未结算时，
原会话拒绝新输入和自动重放。完整的 Qt 宿主装配仍包含应用生命周期、工作区／数据根、
界面审批、设备事件和平台凭据适配。独立任务链验证（本地记录）

## HV-AGENT-1 兼容库交付契约

2026-12-17 范围修订，适用于 0.4.1。消费端接收可静态链接的公共 C 组件。
本次只调整交付内容和验收分工，保留契约名、现有 C ABI、权限策略及其他回归要求。
双方以同一修订的交付单为准。此前要求把官方运行环境与 SDK 一并交付的条款取消。

| 验收对象 | Dunlin C 提供或验证 | 消费宿主负责 |
|---|---|---|
| 公共库 | Compact、身份、关系图、按人会话、原生工具和 Worker、审批与恢复、事件、DSH 管理接口、MCP 客户端、Skills 和单执行器调度 | 注入私有根、时钟、传输、存储、凭据、资源和取消，显式启用写入窗口预留。旧宿主默认行为不变 |
| DC-04 管理 | 以可信管理 Worker 验证最终动作、目标、主体、修订、一次决定、撤权、回读和冷恢复。用外部官方 0.2.1-rc.3 的 todo 和 timeout-policy 实测 | 提供已验证的后端、启动器、隔离和最终决定。产品如何展示及采集决定由宿主验收 |
| 运行环境 | 记录联测版本、来源和结果。SDK 不携带 Node、pnpm、DSH、Cordis、官方插件包及运行目录。SDK 索引不要求下载或锁定运行包 | 启用时独立取得、验证和部署所需环境，管理其来源及许可。未配置时不启动，不自动下载、安装、编译或降低隔离要求 |

### 两种验收

1. **兼容库独立消费**。在指定 Ubuntu 18.04 AArch64 小端、glibc 2.27 环境，
   只用 SDK 和声明的依赖，在源码树外运行下方三参数验证及清单负例。C11 和 C++ 宿主
   必须能在无官方运行目录时链接和运行。SDK 自带的 json-c、SQLite、libyaml 等
   仍须核对来源、版本和许可。Python 回环测试驱动与动态 libcurl 等宿主依赖分列。
2. **外部后端兼容性**。用下方五参数验证单独核验外部目录。保留安装、启停、执行、
   卸载、拒绝、取消、失败对账及重启不重放。模型不能安装或授权。缺少有效审批时拒绝，
   派发后结果不明时只核对。缺环境不能签收联测。宿主产品界面和官方运行环境再分发
   不计入库侧验收。联测材料单独留档，不加入 SDK 清单。

### 交付单与放行

交付单必须给出发布 ID、契约修订、各组件来源提交、ABI、目标与工具链、功能及默认开关、
依赖与许可、链接顺序、错误和限制、复验与回退步骤，以及包外可信索引路径和 SHA-256。
索引锁定同版头、库、示例、校验脚本、许可、逐文件大小和摘要、归档摘要及报告。
保留既有 identity、person_sessions 和 knowledge_graph 的版本与来源校验。
宿主启动前按可信清单核对必需功能、ABI 和接口表大小，缺少必需能力时拒绝启动。
Worker 握手只描述该连接可用的方法，不能替代整套 SDK 的功能核对。
禁止目录猜版、混配头库或用包内自报摘要建立信任。升级和回退均整套重链。

DC-04 只判定兼容能力。DC-08-SDK 单列最终归档、可信索引和同包独立消费。
DC-08 保留原产品和系统回归，分别记录缺失环境、真实服务商和共享组件的影响。
完整交付仍按 DC-00 至 DC-08 的必验条件判定。内部归档和单项通过均不构成接入许可。

### 0.4.1 本地兼容库交接记录

本地交付号 `dunlin-agent-20261217.1`，构建提交 `16896709486cb2a1fd1e3d846f7e938cd33297f3`。
维护者目录 `dist/dunlin-agent-20261217.1/` 内有外置索引、归档及解包副本。
索引 SHA-256 为 `f98d8b09ccb8708b3ec004002ae8d711b009ebf192fd224b69906e46cf4abdcc`。
使用受信副本的 `scripts/verify-agent-index.py`，脚本 SHA-256 为
`c75d7c9ad833539d8025ceb14233af184ce8b8ed82581c6d666b3b32a5724c54`。
交接记录与工具从包外取得，不接受未核对的包内摘要。该记录只适用于这份兼容库，
不表示完整 macOS 产品已放行。没有随包提供官方运行环境。

在隔离的 ARM64 开发容器中执行。BUNDLE 是上述目录的绝对路径，
CONSUMER 是新的私有目录。下列命令从可信维护者仓库运行，不将源码加入搜索路径。

```sh
set -eu
PIN=f98d8b09ccb8708b3ec004002ae8d711b009ebf192fd224b69906e46cf4abdcc
SUMS=$(python3 -BS scripts/verify-agent-index.py "$BUNDLE/index.json" "$PIN")
mkdir -m 700 "$CONSUMER/sdk"
tar xzf "$BUNDLE/arm64-sdk.tar.gz" -C "$CONSUMER/sdk"
sh "$CONSUMER/sdk/verify-sdk.sh" "$CONSUMER/sdk" "$CONSUMER/out" "$SUMS"
sh "$BUNDLE/agent_sdk_inventory.sh" "$CONSUMER/sdk/verify-sdk.sh" "$CONSUMER/sdk" "$CONSUMER/negative"
sh "$BUNDLE/agent_sdk_startup.sh" "$CONSUMER/sdk" "$CONSUMER/startup"
```

参阅[接入指南](agent-sdk-consumer.md)。C11 和 C++11 宿主都应在初始化前调用
`dunlin_agent_sdk_check_v1`。使用 `DL_SDK_REQUIRED_V1` 检查 13 个必需位，
另核对表大小、SDK 版本、AK_ABI 和 DUNLIN_AGENT_ABI。返回非零立即停止。
此调用无副作用，不代替宿主审批、运行环境验证或显式启用写入窗口预留。

## 0.4.1 独立 Agent 验证入口

以下命令生成内部验证目录，不能用它替换上述交付件。分别在隔离的
macOS arm64 和 Linux AArch64 构建目录分别执行。先在包外核对来源和摘要，使用新的绝对路径。
JSON_PREFIX 提供 json-c 头、静态库和对应 licenses/json-c.txt，也可用
JSON_LICENSE 指定已核对的许可文件。SQLITE_DIR 提供 SQLite 合并源码和头，
CURL_INCLUDE 提供与目标 libcurl 匹配且支持 URL API 的头。Linux 使用 libcurl.so.4 和
binutils。macOS 使用当前 Xcode SDK 的 usr/include、系统 curl、Security、
CoreFoundation 和 otool。打包按平台选择特性宏，库、依赖与摘要不能跨平台混用。
两端需要 C11、C++17、Make、sha256sum、支持空字符分隔的 sort 和 xargs、
pthread、libm、Python 3 和本机回环。Python
用于旧宿主和 HTTP 限流的回环夹具。此构建不下载依赖。时区测试还需固定的 zoneinfo。

macOS 请使用项目原生依赖目录中经核验的 json-c。0.19 的未修补 Release
构建可能在关闭后仍保留序列化容器。仓库构建器会按
vendor/native-macos/json-c-release-free.json 核对并修补固定源码。
Mac 上 Make、桌面测试库与 DSH 资产打包器默认共用
`scripts/macos-json-prefix.sh`。它只读核验项目原生缓存。若缓存不存在，
它会编译小程序检查本机 Homebrew 静态库能否释放序列化容器。已有缓存校验
失败时直接报错。选择过程不下载依赖。首次准备原生缓存可单独运行
`sh scripts/build-macos-native-deps.sh`，这一步可能下载固定的 json-c 和 OpenSSL。
显式设置 `JSON_C_PREFIX` 的调用方自行核验该路径。桌面测试库指定
`--deps-prefix` 时优先使用该目录。切换依赖时选择新的 BUILD 或测试输出目录，
并让所有静态消费者重链。独立宿主 mcp_catalog 会检查释放回执后的存活分配。若失败，先核对实际链接的
静态库及对应头文件，重新打包并重链。不要在宿主重复释放 json-c 对象。

```sh
sh scripts/stage-agent-sdk.sh "$WORK" "$STAGE" "$JSON_PREFIX" "$SQLITE_DIR" "$CURL_INCLUDE"
# TRUSTED_SUMS_SHA256 来自包外交接记录。使用已核对的本地验证脚本。
sh scripts/verify-sdk.sh "$STAGE" "$CONSUMER/out" "$TRUSTED_SUMS_SHA256"
sh tests/agent_sdk_inventory.sh scripts/verify-sdk.sh "$STAGE" "$CONSUMER/negative"
```

CONSUMER 须预先创建且在源码树外，out 由脚本创建。验证脚本记录静态链接顺序、
链接图、输入及二进制摘要和 ELF 或 Mach-O 信息。静态消费者升级和回退都须整套换头库并重链。
INTERNAL 目录只用于当次自测。省略第三个参数仅检查内部一致性。传入摘要时，
使用独立可信脚本，先在包外核对归档再解压到只读或独占目录。验证器按字节顺序
重算完整文件清单，拒绝清单外文件、链接、缺失库和重复强定义。负例只改动
negative 内的隔离副本。通过检查不代表完成 HV-AGENT-1 放行。

| 宿主调用点 | 共用实现 | 仍由宿主负责 | 独立用例 |
|---|---|---|---|
| 打开、按模型运行 | dunlin_open_with_transports、dunlin_turn_for_model | 私有根、凭据、时钟、传输、显式资源预留和续写策略 | tests/reusable_agent_host.cpp |
| 注册原生服务、建立当轮视图 | ak_plugin、ah_tool_service、dl_tool_catalog_open/bind/revoke | 筛选准入行、变更时撤销快照、最终授权与效果回读 | host.c、catalog.c、effects.c |
| 连接 Worker | dc_worker_open_transport、dc_worker_call_with_resources | 启动器、安全隔离和串行调用。缺隔离时拒绝启动 | tests/worker_transport.c |
| 审批、撤销及恢复 | dl_approval_next/decide/cancel、dl_grant_valid_for、dl_tool_catalog_execute、Compact 原回执 | 绑定主体、参数、期限及操作 ID，未决写入禁止重放 | approval.c、effects.c、delivery.c、旧宿主 |
| 插件管理 | catalog_plan.h、dl_switch_begin/stage/finish/recover | 提供已核验包、官方管理后端及同一 SQLite 事务 | switches.c |
| 事件和进度 | agent_progress.h、live_stream.h、trajectory.h、dc_agent_rate_limit | 隐私策略、序号游标、终态展示，事件没有授权效力 | tests/live_stream.c、tests/desktop_trajectory.py |
| MCP 和 Skills | dc_mcp_validate_servers、dc_mcp_server_limits、dc_mcp_project_catalog、dl_skill_dependencies | 指定可用目录、连接、凭据、禁用和修订通知 | mcp.c、mcp_catalog.c、skills.c |
| 单执行器 | dl_schedule_store_due/admit、dl_agent_claim/finish | 时钟、时区、事务、资源租约、执行前复核及效果回读 | host.cpp、delivery.c |

单执行器按会话取到期任务时，给 `dl_schedule_store_due` 传入已核验的
`scope.session`。传 NULL 会扫描该身份下的所有会话。桌面已为 local 身份建立
会话索引。独立宿主如需频繁查询大量会话，可评估在私有库增加
`(identity, session, target_ms, id) WHERE state=1` 索引及其写入成本。
公共库不自动创建这个额外索引。扫描结果按到期时间和 ID 排序，调用者用
`dl_schedule_record_clear` 释放每行。组装输入时只接纳能完整放入的提醒，
提前释放正文前须复制交付项引用的 ID。写入消息和 `dl_schedule_store_admit`
共用事务，任一失败整批回滚。见 `tests/schedule_store.c` 和
`tests/desktop_schedule_batch.c`。

宿主可以注入自己的 dc_mcp_io。使用内置 Streamable HTTP 时，在受信端确认
服务配置、URL、权限和凭据引用后，再通过 `dunlin/mcp_http.h` 的
`dc_mcp_http_io_limits` 或 `dc_mcp_http_io` 创建连接适配器。构造时不联网，
`dc_mcp_open` 成功后由 `dc_mcp_close` 收尾，打开失败由调用方关闭 io。
宿主在初始化前仍需检查撤权和期限。仅允许 HTTPS 和字面回环 HTTP，不跟随跳转。
回环直连，其他 HTTPS 仍遵从宿主 curl 代理设置。SDK 不包含 stdio 进程启动器。
桌面沿用 `mcp_host.h`。两端链接同一份 C 实现，需提供有 URL API 的 libcurl。
`verify-sdk.sh` 的临时不受信证书反例另需 openssl 命令和 Python ssl 模块。

在单个执行线程内，先用 dc_mcp_validate_servers 校验配置，再将已启用的单台
服务器配置、当次 dc_mcp_tools 解析出的数组及 dc_mcp_has_resources 结果交给
dc_mcp_project_catalog。该函数向私有数组追加模型可见的行，失败时撤销本次追加。
配置缺少 allowedTools 时沿用全部工具，空数组不选工具，显式 null 无效。
目录变更、刷新失败或撤权时，宿主应立即使旧视图和授权失效，重新发现并校验后
才可派发。别名与摘要只用于匹配，不能替代调用前的授权。

表中省略路径的示例位于 tests/embedded_agent/。catalog 返回的行只读，
MCP 行须在视图关闭前保持不可变。每个审批信箱仅用于一次请求，先取消等待，
等所有回调和读者退出再释放。切换记录要在独占冷启动时恢复。

每轮由内向外绑定独立的 `dl_tool_binding_v1`，调用最外层服务的 schema 检查组合重名。
把该服务交给 `dunlin_turn_for_model`。桌面扩展和 MCP 使用同一个目录适配器。
注册表变更、身份或策略失效时，先撤销最外层目录并取消待决审批，等所有借用者退出再关闭。
撤销阻止后续派发，已启动的 Worker 仍须接收宿主取消信号。更换目录必须使用新的绑定。

独立宿主的写工具应设置 `require_operation=1`。将最外层绑定作为
`ah_approved_effects_v1.user`，使用宿主安全随机源和 `dl_tool_catalog_execute`，
检查 `dunlin_set_approved_effects` 的返回值。只有此链内的写操作可以走这个入口。
宿主在 invoke 内按最终参数、主体、配置版本、权限和剩余时限重新校验。效果未知必须返回
`AH_UNKNOWN`，保留原 pending 等待查询。明确未执行才可返回 `AH_DENIED`。
测试宿主 effects.c 使用固定输入和受信测试进程，不提供通用启动器、沙箱或自动对账。
完整能力由交付清单与宿主共同核对。官方包生命周期另走外部后端联测，
实际设备效果由接入设备的宿主核验。

### 外部 DSH rc.3 离线联测宿主

下述目录只供独立联测或宿主自行部署，须与兼容库分开保存。运行环境是否启用由宿主决定。

`scripts/stage-dsh-offline.py CACHE NEW_DESTINATION linux-arm64` 只在构建机执行。
`darwin-arm64` 目标使用宿主 Node 26.13.0。输入为按小写 SHA-256 命名的文件，
取值见 `compat/dsh/offline-rc3.json`。锁定版本与 `compat/dsh/pin.json` 一致。
构建机用 Node 和 TypeScript 5.9.3 转译官方源码，不运行安装脚本。产物包含
Cordis、官方 app-boot、config-editor、plugin-manager 和 pnpm 11.28.5。
todo 与 timeout-policy 是单独的本地归档，保留原始元数据和 MIT 许可，
新增 bundle patch 并由固定宿主提供依赖。它们是从固定源码构建的包，
不代表上游按此格式分发或将两项列为按需安装包。Linux 用配套 Node 24.9.0
和进程私有的 libstdc++、libgcc_s，宿主须核验整个目录并将 LD_LIBRARY_PATH
限定为该进程的绝对 lib 路径。没有默认目标、桌面资源或系统包变更。

Linux 打包只从固定的 pnpm 11.28.5 输入中排除 Darwin 和 Windows 使用的
`@reflink` 加载器及四个原生包、两个 Windows fastlist 程序和两个批处理入口。
Linux 的克隆操作走 Node POSIX 路径。保留 pnpm 启动时解析的 node-gyp 模块，
离线安装继续禁用生命周期脚本。升级 pnpm 时复核安装器、Worker 和文件能力探测
三处平台分支，再运行 `python3 -B tests/dsh_offline_stage.py`。打包器核对
Linux 原生模块、Node 和共享库的 ELF 文件头。目标机仍须验证动态依赖、实际加载
及两个官方插件的生命周期。运行清单摘要随裁剪变化，需与对应头库和外部索引一起锁定。

准备 Linux 离线缓存时，按 `runtime.linux-arm64` 中的 SHA-256 分别保存
[Node 24.9.0 的 LICENSE](https://github.com/nodejs/node/blob/v24.9.0/LICENSE)、
[GCC 12.5.0 的 COPYING3](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.5.0/COPYING3)
和 [COPYING.RUNTIME](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.5.0/COPYING.RUNTIME)
的原始字节。打包脚本在转译前校验并写入 `licenses/node/` 和 `licenses/gcc/`。
任何一份缺失或摘要不匹配都中止打包。已有缓存须补齐这三个输入。不要将旧运行包
的清单摘要用于新包。构建机和目标机都不会自动获取这些文件。

受信宿主加载 `profile.mjs`，用 `openProfile(root, expected, mode)` 打开。
root 是由宿主创建的目录，须为运行目录直属子目录，所有者为当前用户，权限 0700。
仅受信单写入者可访问数据，环境、工作目录和 HOME 由启动器隔离，禁止外连。
expected 为由外部可信清单认证的 receipts.json SHA-256。启动前核验资产，
运行期间不允许其他写入者。这个适配器本身不提供沙箱、身份校验或授权。

* create 只供空目录初始化。manage 提供 inspect 和 change。调用
  `change(action, key, revision, signal?, onPhase?)` 时 action 仅限 install、
  enable、disable、remove，key 仅限 todo 和 timeout-policy。安装支持 AbortSignal。
  同步阶段通知不得抛异常或重入。revision 是内容摘要，不能代替单调的权限修订。
* 变更先撤销旧工具快照，排空调用并关闭执行进程。管理结果中的 restartRequired
  表示需要重启。只把新进程 execute 返回的 applied 当作已激活清单。
  execute 仅向受信宿主提供借用的 Cordis context，不加载管理器。宿主必须先按
  Compact 的最终参数和审批回执规则放行，禁止把整个 context 暴露给模型。
  每个进程只开一次，串行使用，调用完成后 await close() 并退出。未知效果只核对。
* 验证时复制 `tests/dsh_offline_profile.{sh,mjs}` 和 `tests/dsh_offline_refusals.mjs`
  到一次性宿主副本，在其根下为 HOME 创建私有空目录，设私有 TMPDIR，执行
  `sh dsh_offline_profile.sh "$ABSOLUTE_NODE" "$EXPECTED_RECEIPT_SHA256"`。
  测试会在副本内临时置换文件。当前只覆盖指定单版本，任意包安装和跨版本更新均关闭。
  如另行分发该环境，须单独核对其许可和宿主恢复流程。

#### 外部后端的独立 C 宿主验证

分别从 SDK 交接记录和外部联测环境记录取得对应 SHA256SUMS 的可信摘要。
使用可信的验证脚本和工具链。Mac 的 Node 由验证机提供。
以下命令使用新的私有输出目录，SDK 和运行目录维持只读。

```sh
sh scripts/verify-sdk.sh "$STAGE" "$CONSUMER/out" "$SDK_PIN" "$RUNTIME" "$RUNTIME_PIN"
sh tests/agent_sdk_inventory.sh scripts/verify-sdk.sh "$STAGE" "$CONSUMER/negative" "$RUNTIME"
```

省略运行目录及其摘要时不启动 DSH。启用时核验运行目录及其隔离副本的全部文件。
参考 `examples/dsh.c`，通过现有 `dc_worker_open` 启动 Node，参数依次为 worker.mjs
绝对路径、已认证的 receipts.json 摘要和角色。只允许已验证的受信代码。宿主承担
沙箱、网络策略、凭据、用户身份和权限检查。示例仅接受固定模型夹具和测试审批，
不能直接作为生产授权回调。

* create 和 manage 只声明 profile.inspect、profile.change 和 shutdown。change
  接收 action、key 和 revision，不接受模型提供的路径、命令或包。执行进程不加载管理器。
  离线 SDK 的可信宿主可用 `dunlin/dsh_profile.h` 的 `dc_profile_change_v1`。
  采用现有 SQLite 授权库时，用 `dc_profile_change_with_grant_v1` 绑定同一套管理流程。
  受信端为原主体每次申请独立租约。用 `dl_grant_issue` 将 chat 设为部署引用
  （唯一确定私有根、已核验运行包及策略），protocol 设为 `dsh.profile`，
  resource 设为十进制身份 epoch、动作、插件键以冒号连接的字符串，例如
  `7:disable:todo`，scope_hash 设为 inspect 返回的修订。宿主串行提供当前身份
  epoch 与 Unix 秒，切换身份后即使切回原人也要使用新 epoch。租约不能替代弹窗。
  回调仍须检查策略变更、取消与单次决定。禁止将租约或部署引用交给模型。
  未决变更先核对原根，不再调用。样例中固定时间、部署引用与批准仅供测试。
  宿主独占私有根，绑定主体、版本和撤权检查。适配器先检查修订，再按最终参数审批一次，
  只提交一次变更并回读状态。回执丢失或回读不一致时须对账，禁止自动重放。
  审批前拒绝重复键和无效包记录。回读按键比对，允许重排。其他包增删或状态变化时，
  即使后端声称已回滚，也按未知结果处理。
  管理器报告空间或配额不足且回读确认修订及包状态未变时返回
  `DC_PROFILE_DISK_FULL`（9）。此状态不保证 pnpm 未启动。重试需要重新审批。
  提交期间中断、回读失败或状态不符仍返回 `DC_PROFILE_UNKNOWN`，先对账。
  启用状态以新执行进程的快照为准。此接口不注册为模型工具。
* execute 只声明 tools.snapshot、tools.invoke 和 shutdown。snapshot 返回 revision、
  applied 及供 DL_TOOL_EXTENSION 使用的 rows。工具别名由 dc_extension_tool_alias 生成。
  每个执行进程只服务一个主体和一次运行。服务端状态仅用于本轮投影，最多接纳 128 次调用。
  达到上限时返回 busy，宿主必须妥善结束本轮，禁止自动重发写入。
* 通过 Compact 已批准效果回调向 tools.invoke 提交原始工具名 name、当前 revision、
  已持久化的 operationId 及最终 arguments。todo_write 在审批和派发时分别用
  `dl_agent_progress_is_canonical` 核对原参数和规范化输出的字节上限，拒绝需要裁剪的内容。
  校验不授予权限，写入后核对工具返回和本轮会话事件，回传 operationId 和写入数。
  受信宿主在已批准效果回调内核对别名、主体、版本和租约后，调用
  `dc_profile_write_todos_v1(executor, revision, operation, arguments, hooks)`。
  必须传入取消回调，同时检查撤权和截止期限。适配器仅转发取消能力，拒绝会被
  规范化改写的参数。只有返回 `DC_PROFILE_APPLIED` 才确认本轮恰好一个匹配事件。
  其他结果不可据此宣称写入成功。适配器不发起审批、不保存状态、不重放。
  模型仅收到宿主生成的摘要。跨重启由 Compact 已配对的工具记录负责，不依赖 Node 内存。
  仅当回执与持久化的操作一致且回读成功时结算。遇到失联、outcome_unknown 或
  无法证明结果时返回 AH_UNKNOWN，保留待核对记录。关闭前先等待 shutdown，应答后
  调用 dc_worker_close。示例还故意保留旧进程测试撤权保护，产品须按上文先撤销和排空。
* 宿主在每个新开的运行时绑定 `ah_tool_reservation_v2` 和
  `AH_RESERVE_EFFECT_WINDOW`。绑定失败应停止启动，禁止退回旧窗口策略。
  `examples/dsh.c` 给出单执行器的 prepare、returned 和 finish 顺序，每轮从
  Worker 行创建独立目录，只绑定一次。预留票据不能替代审批。拒绝后释放票据，
  收到工具结果后仍需检查配对提交。若宿主在插件确认写入后、Compact 提交前退出，
  重新打开同一会话时保留原操作 ID 和待核对状态，禁止重发。示例的管道只用来
  断言一次写入，恢复路径不读取管道。
* 对具体工具的租约，使用 `dl_grant_valid_for` 同时核对协议、目标引用、会话和范围。
  `dl_grant_valid` 保留旧语义，无法单独证明目标匹配。两者共用原租约表和到期规则。
  工具示例把 “dsh”、工具别名和配置修订分别作为协议、资源引用和范围，
  由受信宿主在模型调用前提供租约，审批前和最终写入前复验。示例每个会话只演示一次
  写请求。产品需按调用选择唯一租约，范围绑定部署、版本和策略，另核对最终参数和时限。
  在同一宿主队列更新选中身份和 epoch，切回原人不得恢复旧审批。取消回调也要检查撤权，
  异步宿主应遵循 SQLite 连接和身份写者的线程约定。示例使用真实身份目录和租约数据库，
  决定与时钟为本地测试输入。运行该示例还需链接 libdunlin-identity.a。

#### 在新目录部署同一版本

pnpm 将绝对路径记录到包清单、锁文件和本地元数据。保留原目录，避免直接搬迁已安装的
profile 或手工改写路径。更换目录时由受信宿主按以下顺序操作。

1. 排空执行进程，确认旧根无未决写入，核对原管理器的 inspect 结果。单独核验新运行包、
   新位置和权限，禁止混用版本。目录必须是部署后的固定位置。
2. 在新位置用 create 初始化私有空根。只按已安装清单为每个包重新申请安装授权。
   通过 dc_profile_change_v1 逐次使用最新修订。install 默认启用，因此需要先完成
   原禁用项的独立 disable 审批，再允许启动执行进程。任何一步拒绝或中断都不得
   启用这份候选。结果未知须先对账，禁止自动重放。
3. 新管理进程核对安装、启用选择、版本及失败字段。新执行进程核对实际 applied、
   工具投影和本根修订。核验通过后由宿主切换所选根。切换或回退都需使旧授权与快照失效。
   配置修订可能随位置变化，禁止跨根移用。会话与写入日志仍由既有宿主管理。

macOS 和 Linux 使用独立 Compact 文件会话库时，撤销快照并排空后仍需防止新写入。
宿主保持停接单，核实外部回执和新旧根，最后用 `ah_session_publish_if_idle_v1`
在旧会话目录独占锁内同步切换宿主选择。每次只读取一份已提交的检查点。
仅接受空库或全部为非活跃 v1/v2 信封且无未决字段的库。遇到未决字段返回
`AH_UNKNOWN`，活动会话、租约冲突或待恢复清理返回 `AH_BUSY`，读取或格式失败
返回 `AH_FAILED`。首次阻断即停止，不保证枚举全部原因。任何阻断都保留原选择，
不得重放。回调只做短暂本地切换，不进入会话库。宿主另行检查切换结果，失败时
继续停接单。该锁只约束同目录、遵守文件租约的写入者，外部日志仍由宿主核对。
回退也需同样检查。独立示例故意保留失联回执，验证候选匹配后仍禁止切换。

切换前调用 `dc_profile_selection_matches_v1(source, candidate, snapshot, receipts)`。
前两项为原根与候选根的管理结果，第三项为候选根新进程的执行快照，最后一项为宿主
独立核验过的候选 `receipts.json`。两侧均限 todo 与 timeout-policy。按键比对安装和
启用选择，已安装版本应匹配候选回执，允许不同于原版本。核对候选修订、实际启用集合、
todo_write 投影的版本和摘要。返回零时禁止切换。该检查不授予权限，不替代运行包核验、
工具参数校验、未决操作对账或宿主持久化选中目录。核验及切换期间保持独占。

带运行包执行 verify-sdk.sh 时，examples/dsh.c 的 --stage 用例使用两个独立校验的
运行目录，验证第二个包遭拒后的旧根冷开、新审批部署及回退。验证需额外一份运行包
的临时空间。固定审批仅适用于该夹具。此流程未验证插件跨版本升级。

#### 离线 profile 的安装中断

受信宿主独占私有根，切换管理者前先确认旧管理进程和 pnpm 子进程均已退出。
只在这个前提下打开 manage。每次变更前在同一文件系统的 `.dunlin-profile-v1`
保留一份 profile，包含选择、清单、锁和包文件。缓存、宿主运行库、用户会话和
Compact 回执均不在备份内。预留一份 profile 的临时空间。校验通过并提交后清除。

管理器在启动安装或修改选择前复核副本中的包文件及配置修订。副本必须与调用方
传入的修订相同。新事务把这份修订写入事务目录的 `owner-v2/revision`，完成同步
后才发布未决备份。恢复时先校验备份和修订，再移动当前目录。配置修订不一致、
记录缺失或链接替代记录时返回 `configuration_mismatch`，保留现场供人工核对。
该记录只用于检测不一致，不授予权限，也不能替代受信宿主对私有根的保护。

旧管理器留下的空 `owner` 标记没有修订记录，仍按原规则核验和恢复。新事务在
结算并清理完毕后恢复空标记，旧运行包可重新打开。若发现 `owner-v2`，先用
新版管理器完成对账再回退。不要手工删除标记或改名来跳过检查。

管理、执行和未决备份恢复共用安装校验。启用列表重复时返回 `package_scope`。
在 pnpm 解析出的单个插件包内，只允许回执列出的常规文件和必要目录。
多余文件、包内链接、缺失文件或摘要不符均返回 `installed_digest_mismatch`。
已核验的 package.json 名称或版本与回执冲突时返回 `installed_version_mismatch`。
这些检查依赖受信的外部回执摘要和单写私有目录。

检测到未提交的变更时，execute 启动失败，已有快照失效。直接调用 openProfile
可得到 `recovery_required`，Worker 启动失败没有握手。受信 manage 冷开校验并还原
旧目录，inspect 在本次进程报告 `recovery: "rolled-back"`。恢复过程中再次退出时，
下次仍可恢复，禁止自动重试安装或工具调用。损坏的备份需人工核对。准备阶段的
ENOSPC、EDQUOT 对应 `disk_full`。若 pnpm 已完成且提交时移动 previous 失败，
未决备份仍在，管理端返回 `recovery_required`。此时先停止旧进程并冷开 manage，
核对恢复后的实际状态和修订，不能根据 pnpm 退出码认定安装成功。
若移动 previous 已成功，后续目录同步或清理失败也返回 `recovery_required`。
原管理实例拒绝继续读取和变更。关闭并冷开 manage 后，若已提交的新选择仍在，
以 inspect 的实际状态和修订为准。不要假设已回滚，也不要自动重发变更。
此机制只针对固定的两个 rc.3 包和进程退出，未验证物理掉电或跨版本升级。

在验证过的隔离运行目录中复制 `tests/dsh_offline_recovery.{mjs,sh}`，设 HOME 为
该目录的全新私有直接子目录，TMPDIR 指向隔离目录，执行
`sh dsh_offline_recovery.sh "$NODE" "$TRUSTED_RECEIPTS_SHA256"`。脚本注入磁盘不足
与配额错误，不会实际写满文件系统。提交前中断用例只向当前测试子进程自身发送
SIGKILL。脚本核对提交点标记、退出码 137、执行拒绝、冷恢复和再次启动后的工具集。
