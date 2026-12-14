# 公共组件与望仔接入

共同业务行为由 C 组件实现，Dunlin GUI、Command 与望仔（HomeView）宿主通过接口使用。
移植目标是保留组件源码，只增加宿主或插件适配。拆分依据是实际依赖和调用契约，
避免把窗口、产品目录或具体厂商账户隐式带入公共组件。

**望仔接入目标（尚非完整集成）**：望仔（HomeView）运行在 Ubuntu 18.04（魔改版，宿主为 Jetson Nano，
内存受限），是唯一的家庭中枢身份，负责与所有家庭成员交流。每个家庭成员有独立的
身份子域，计划通过宿主路由把消息分发到对应成员账户；`modules/identity` 当前仅提供本地身份目录、租约与 epoch 切换，
成员记忆与对话的完整路由、认证和隔离仍需单独接入验收。望仔不直接持有家庭成员的私钥或
凭据，仅持有路由令牌。后续望仔还要对接 ROS2 机器人系统和蓝牙 Mesh 家居设备。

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
| `modules/process_jobs` / `process_jobs.h` | POSIX 线程与 SQLite；macOS 可选 content_hash 与注入目录 fd 的8MiB日志；后台作业范围、可读输出游标、终态持久化和 owner 丢失恢复 | 独立数据库连接、排他 owner、作用域和已经授权的 worker。工作区适配器复用 Compact 进程监管，桌面 owner 在共享宿主工具层接入 |
| `modules/identity` / `identity.h` | POSIX、SQLite JSON1、json-c；身份目录、单写租约、只读快照及 epoch 切换 | 当前系统用户私有目录；宿主负责认证、打开目标数据域和撤销旧投影 |
| `modules/knowledge/graph_store.c` / `knowledge_graph.h` | C11、SQLite JSON1、FTS5 和 `unixepoch()`；共享桌面图表、关系修订、证据引用和有界一跳读取 | 宿主确认物理数据域、租约和 principal，序列化 SQLite 连接并校验证据 |
| `modules/persistent_shell` / `persistent_shell.h` | C11；单会话串行提交、Bash 输出帧、字节预算、终态与重置 | 宿主注入随机源及 Bash 传输层，负责身份和逐次审批。Linux 通过 `persistent_shell_workspace.h` 接入 Compact 工作区适配。macOS Desktop 的私有传输层依赖 CoreFoundation、libproc 和现有签名 helper，由宿主显式传入已认证 helper 与目录 FD；通用组件不发现应用路径。 |
| `modules/native_command` / `native_command.h` | json-c 与服务商查找组件；无状态 Command 协议适配 | 公开 catalog/start/status/cancel 回调；宿主负责执行、身份、审批和脱敏 |
| `modules/native_task_service` / `native_task_service.h` | POSIX 本地队列与持久日志；不执行模型 | 已持有数据域租约的宿主、私有目录、日志与运行命名空间；显式选择 Command/MCP，二者不互相隐式开启 |
| `modules/local_transport` / `local_transport.h` | POSIX Unix socket；同用户私有连接与有界请求 | descriptor、预期协议与超时；失败不自动重放请求 |
| `modules/account_credentials` / `account_credentials.h` | 可选厂商账户插件；依赖现有 DeepSeek/套餐账户模块及其存储、网络依赖 | 私有数据目录与 vault；其他宿主可替换此插件，通用凭据组件无需修改 |
| `modules/native_vault_macos` / `native_vault_macos.h` | macOS Security/CoreFoundation 适配 | service 命名空间；交互策略；无交互访问时由宿主提供适当的认证上下文 |
| `dunlin-copilot/linux/native_vault.c` / `native_vault_linux.h` | Linux Secret Service、libsecret/GLib 适配 | service 命名空间与数据域；不能当作无 libsecret 的通用库 |
| `modules/context/recent_turns.c` / `context_recent_turns.h` | C11 标准库；按最近普通提问及其相邻排队附件选定保留起点，无堆分配 | 宿主注入稳定的行元数据读取、读取次数预算及可选取消回调。Desktop 用该起点生成模型投影，负责附件校验、来源哈希与原文保管。 |
| `modules/context/checkpoint_candidate.c` / `context_checkpoint_candidate.h` | C11 标准库；验证派生投影确有缩减、严格低于输入上限且未取消，无堆分配 | 宿主提供缩减前后同单位的测量值、输入与工具 schema 成本及取消状态。Desktop 负责验证原文来源，并在同一保存点提交来源清单和摘要。 |
| `modules/context/strategy.c` / `context_strategy.h` | C11 标准库；与生产压缩器共用完整请求的触发阈值和关闭自动压缩时的严格输入判断 | 同单位输入成本、输入预算、已验证的阈值和自动开关；选择历史、实际摘要与恢复仍由压缩器负责 |
| `modules/context/advice.c` / `context_advice.h` | C11 标准库及 budget/target_meter；精确比较满足策略的窗口与最大有效窗口的参考输入费用，无分配或 I/O | 完整且同目标的 full/protected 测量、可信能力、稳定单调的实际策略谓词、公开价格与计费线路/版本/有效期、时钟。规划额度是含协议余量的输入上限；缺价不是零价 |
| `modules/content/window.c` / `content_window.h` | json-c、通用 SHA256 和 Compact 独立 UTF8 校验；纯文本分页，不访问文件、环境或应用状态 | 显式文本、显示路径、字节范围和编码结果预算；返回完整内容 SHA256，文件安全与输入大小由宿主负责 |
| `modules/terminal_display` / `terminal_display.h` | POSIX 终端展示适配；转义终端控制数据 | 输出流；不是权限层，也不是 GUI 渲染器 |

Agent 执行仍由 `dunlin-compact/runtime` 和已装配的 Loop/工具服务负责。
桌面配置的持久化与模型设置映射仍在 C registry 中；无状态查找组件不另建一份配置。
GUI 与 Command 不能同时打开同一数据域作为写入者，也不能用复制配置或明文令牌文件
绕过租约。原生窗口、账户登录交互、钥匙串授权和最终展示由各宿主适配。

POSIX 队列、系统钥匙串和桌面 SQLite 服务各有平台要求；不能因此声称 ESP32、Windows
或完整望仔已集成。望仔如果不需要桌面 IPC，可直接嵌入核心和所需组件，提供自己的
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
家居设备；实际协议、网关与平台授权逐项确认）、ROS2 数据链路插件、望仔人偶接入插件。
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

上面的链接命令适用于 Linux。macOS 可将 pkg-config 参数替换为
`"${JSON_C_PREFIX:-/opt/homebrew/opt/json-c}/lib/libjson-c.a" -lsqlite3`。
宿主只需包含 `<dunlin/identity.h>`，
并用 `free()` 释放 JSON 字符串。SQLite 需要支持 JSON1 和本地 WAL 自带的共享内存
文件。建议先用 `dc_identity_snapshot` 取查询视图，在宿主完成认证并成功打开目标
数据域后，由持有租约的宿主提交带预期 epoch 的选择。共享身份成员限制仍由组件校验。
库包含现用身份实现、严格 JSON 解析及 UTF-8 校验，不需要 Compact Agent、GUI、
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
望仔生命周期接入、Qt 界面或 Ubuntu 发布包；这些仍需各自的集成证据。

`include/dunlin/agent_presentation.h` / `modules/agent_presentation` supplies
bounded UTF-8 action/outcome summaries and a natural-language Agent communication
contract. Dependencies: json-c and Compact's standalone UTF-8 validator. No UI,
filesystem, vault, model transport or application paths. Hosts retain role identity,
render summaries as plain text, keep raw parameters/results in diagnostics, and
must not infer task completion from a successful tool. The desktop orchestration
adds the communication contract only to new project-tool turns; admitted pending
turns keep their frozen prompt. Prompting encourages useful explanations but does
not prove real-model compliance or reveal private reasoning.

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
改变审批结果。原主窗口包装接口继续可用。该适配不属于 Compact SDK；望仔 Qt
宿主仍须提供自己的窗口展示适配，不能据此声称 GTK 窗口可直接用于 Qt。

`include/dunlin/agent_progress.h` / `modules/agent_progress` is an optional C11/json-c task-list tool wrapper and committed-message projection. Hosts inject the base tool service, owning session, explicit parallel policy, persistence and rendering; no OS, vault or product paths. Independent C host, desktop integration and scoped native UI evidence are tracked in [task progress](agent-task-progress.md). Minimal Compact hosts must opt in; this does not establish complete Wangzai integration.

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
