# Dunlin Copilot 桌面客户端

## macOS 0.4.1 开发版

以 Command 的行为为基准。两端共享 C11 调度、审批、插件和记忆逻辑，SwiftUI/AppKit 负责窗口展示和平台交互。窗口沿用 [v5.1 原型](../dunlin-copilot/macos/design/2026-11-07-v5.1/)，当前交互按下表和[验收记录](macos-open-items.md)核对。

| 场景 | 两端行为与窗口反馈 |
| --- | --- |
| 并行委派 | 分项展示任务、状态、结果和失败原因。同文件写入排队并复核版本，独立文件可并行。 |
| 长任务与中断 | 进度、待审批和终态分开展示。续接依据工具回执，已发生的副作用不得重放，结果不确定时明确标记。 |
| 审批与凭据 | 授权绑定具体动作。日常访问凭据保持静默，旧凭据迁移由用户主动发起。 |
| 上下文压缩 | 保留目标、约束、未完成事项与动作回执。通过 context_search 按会话检索，需要实现细节时重新读取源码。 |
| 语言选择 | 英语、简体中文、繁体中文和西班牙语。美英澳英语区域共用英语包。 |

| 用户操作 | 客户端行为 | 设计依据 |
| --- | --- | --- |
| 在聊天中切换模型 | 在输入区选择服务商、模型和思考强度。额度提示保留输入区 | [模型与额度](model-selection.md) |
| 退出后重新打开 | 按身份和聊天核对最近一轮，区分手动暂停、退出中断和等待额度 | [恢复条件](agent-task-progress.md) |
| 清理本机 Docker 镜像 | 先选择目标或补充要求，再对具体清单授权。执行结果逐项返回 | [授权与执行](permissions.md) |
| 移除身份 | 可恢复。永久删除另需输入身份名称 | [身份数据域](multi-user.md) |

macOS 开发版可在“身份与家庭”添加、切换访客或新增用户时绑定已有访客。权限、确认与重启规则见[访客身份 v1](multi-user.md)。

### macOS 长任务与会话管理

输入区的加号打开当前聊天的工具列表。聚焦加号后可用方向键打开列表，上下移动，回车选择，Esc 取消。列表在显示前就设为即时收起。选择后先等待本浮窗关闭，再核对聊天和身份。切换聊天、身份或退出会撤销尚未派发的选择。目标、计划、附件和工具授权继续使用各自原有的入口和确认条件。

工具列表与工作区的模型、上下文等面板共用 AppKit 浮窗创建逻辑。每个锚点只管理自己的浮窗。工作区面板在主线程合并一轮内的绑定变更，退出时等待已显示面板的关闭回执。若键盘焦点停在加号上，先把焦点交还窗口，再禁用工作区，避免布局过程中重新查找焦点。这个步骤不会结束文本编辑或改写草稿。

侧栏按组显示最近 6 个会话，另保留选中、活跃和正在运行的行。展开和收起只改变显示范围。首次显示先建立固定入口，再挂载目录。批量管理按当前筛选范围勾选，提交前显示明确清单和跳过数。切换筛选、取消或切换身份不能沿用旧确认。共享 C 服务在提交时再核对归属、版本、运行状态和已启用的目标。清理结果按会话返回，缓存清理失败必须可查。

任务清单默认收起，展开状态由用户控制。工具回执更新不能抢走输入空间。明确回到底部后，惰性行和网页补算高度时跟随最新消息。滚动阅读历史、查找和切换会话时解除跟随。目标面板的外框在读取、编辑、确认和返回期间保持 680 × 500 点。状态说明和长目标可滚动，编辑区高 222 点，底部按钮独立于滚动区域。进入确认页时从执行条件开始显示。

读取持久 Bash 偏好先等待此前的写入，再在独立队列调用共享的 C 只读接口。切换聊天时取消未开始的旧读取，忽略过期响应。助手可用性仍须完整验签，不能把上次结果当作本次许可。保存和实际执行继续使用原有的单写者、签名校验、沙箱及逐动作审批。

目标工具在自主轮内登记完成意向。最后一次推理、任务清单、工具回执和持久化检查全部满足后，才在同一事务提交目标与回合终态。已结算的正常续接和上下文边界允许换轮。出错、取消、拒绝或达到预算时保留原结果，只有满足核验条件的记录才能由用户重新发起。存在待决动作或未知副作用时禁止自动续接。网络故障的自动重试限于未出现可见结果且仍有待办的合格请求，最多两次，并遵守显式关闭设置。

长目标在成对的原生工具调用和回执之后检查上下文压力。新轮仅压缩此前可归纳的历史，保留本轮输入、目标和待办。摘要不能替代索引或动作回执。代码索引过期或摘要缺少实现细节时，按当前工作区重新读取原文件。压缩前后的字节数、摘要请求的输入 token 和下一次主请求的输入 token 分开计量。

macOS 共享 C 压缩器为带会话日志的历史引文记录从零开始的原消息序号。投影跳过消息或出现同文时，通过规范记录定位，来源无法确认就跳过。原生目标的文本摘要在保留约束后，可从已压缩前缀最近两个不同目标的最新有效版本各补引一句编号关系。每句最多 384 字节，全部引文共用 1,024 字节缓冲区。预算不足时先撤下补引。保留区的输入、代码围栏、疑似凭据和已取消轮次不作为补引来源。引文只供查证，不能授予权限或恢复已完成的动作。旧摘要保留原始字节，新缓存按引文版本和目标模式区分。

## 整体架构层次

Dunlin C 的整体结构分三层：

**Dunlin Compact**（核心，所有平台共用）：C11 微内核、Agent Loop、工具执行、
会话存储、模型协议适配。可轻量化部署到 ESP32；Ubuntu 18.04 Jetson Nano 宿主
使用同一份核心。

**Dunlin Command**（命令行外壳，跨平台）：终端交互、排版、语言选择和审批展示。macOS、Ubuntu 通过同一份 Command 实现 CLI 操作；ESP32 使用独立串口外壳，不装配完整 CLI。

**Dunlin Copilot**（原生客户端，各平台独立）：macOS 使用 SwiftUI/AppKit；
Ubuntu 18.04/24.04 使用 GTK3；ESP32 使用串口外壳。各端共用 Dunlin Compact 核心。

**插件层**（可选，按平台和用户配置装载）：Node/DSH 兼容插件（需 Node 运行时）、
Python 插件（需 Python 3）、C/C++ 原生插件（蓝牙 Mesh、ROS2等，
无需 Node/Python；能否用于内存受限平台取决于插件自身依赖与目标平台验收）。

[发布范围](release-scope.md)区分实际发行和其他验收目标。维护者本地的 `validation/requirements.json` 仅覆盖保留证据所对应的范围。

## 目录与边界

| 目录 | 职责 |
| --- | --- |
| `dunlin-compact/{kernel,runtime,plugins,platform}` | C11 内核、Agent 运行、模型协议和平台工具；无 SwiftUI、Node 或 Python 依赖。 |
| `dunlin-command/src` | 命令行输入、输出与应用装配。 |
| `dunlin-copilot/macos` | SwiftUI、AppKit、AVFoundation、Keychain、Xcode 工程和 macOS 打包。 |
| `dunlin-copilot/esp32` | 设备端装配；不装配复杂桌面服务。 |
| `dunlin-copilot/linux` | GTK 3 原生客户端，使用系统 Secret Service 和 WebKitGTK。支持 Ubuntu Xorg 与 Wayland。 |
| `dunlin-copilot/windows` | Windows 客户端预留目录。 |
| `desktop` | C 应用编排、权威会话、项目文件与命令、配置、扩展管理及恢复。 |
| `include/dunlin` | 独立 C 模块和桌面接口；`compact/` 为轻量核心接口。 |
| `modules/identity`, `modules/knowledge` | 身份路由、隔离存储、图语义记忆、来源和本地文本 RAG。 |
| `modules/history_index`, `modules/context` | 本地异步词项索引、来源检查、上下文预算与压缩。索引不等于人物记忆。 |
| `modules/agent_scheduler`, `modules/agent_mailbox` | 持久有界调度、工作区互斥、子任务和作用域收件箱。 |
| `modules/grants` | 单次工具审计和可插拔撤销租约；本地失效与外部撤销结果分开。 |
| `modules/media` | 媒体生命周期、WebSocket 和实时服务协议；设备采集由平台提供。 |
| `modules/skills`, `modules/catalog`, `modules/content` | 不可变版本、三级作用域、统一目录和内容完整性。 |
| `modules/extensions` | 独立进程和 RPC；不绑定具体语言。 |
| `compat/dsh`, `hosts/{node-dsh,python}` | 可移除的固定 DSH 适配与语言宿主。默认不开启 DSH 环境。 |
| `modules/tool_records`, `modules/trajectory`, `modules/file_history` | 工具事实、可选模型轨迹、文件前后快照与回退。 |
| `config` | 不含密钥的示例配置。 |

## 执行与并发

普通聊天的工作区可选。macOS 新建普通聊天默认没有工作区，仍能发送消息，并按原有
策略使用独立于工作区的服务，例如网页抓取和已启用的 Skill 资源。项目环境检查和任意
Shell 执行需要已核对的工作区。未绑定的普通聊天可针对明确路径单独请求临时访问，
当前任务或会话内的授予受路径、操作类型和聊天约束。拒绝、过期或撤销会阻止后续调用。
普通聊天关联目录后仍是普通聊天，
即使这个目录也属于一个项目。项目聊天继续使用自己捕获的目录绑定。

macOS 的聊天窗口默认跟随末尾。消息、富文本高度和输入区大小同时变化时，只排入一次延后滚动。
文档内的观察视图只监听所属滚动区的可见范围和文档尺寸。布局结束后读取最新位置，同一批变化合并处理。
窗口移除或滚动区更换时解除原监听。底部距离不超过 24 点视为接近末尾。
手动上翻优先，收到新消息时保留阅读位置。回到底部或点击“回到最新”恢复跟随。富文本重排期间保留按钮，实际视口到达底部后再收起。新的滚动手势、会话切换或搜索定位会取消尚未完成的回到底部操作。搜索跳转按消息或对应工具组定位。
切换会话、身份或离开视图后，旧滚动请求失效。计划模式和上下文用量仅合并可重读的展示状态，
每次返回都校验当前会话和请求归属。用户触发的设置、审批和工具动作仍逐次处理。

会话工具栏的分段按钮与辅助功能的横向单选组使用同一组选项和选择状态。按钮先更新选中项，
待当前点击退出嵌套事件循环，再按身份、会话和页面核对请求。返回聊天时，列表可能再次估算历史行高。
窗口只弱引用已挂载行，按可见消息标识与相对坐标校正阅读位置。校正限于返回后的半秒，最多四次。
新手势、跳转、切换身份或会话会使旧坐标失效，期间无需等待即可操作。

普通回复和富文本使用同一 Markdown 解析结果。原文不超过 4,096 字节、最多 16 段，段间恰好一个空行，
且每个单行段落的渲染结果都与转义原文逐字节相同，才用可选中的原生文字显示，沿用主题颜色和字号。
只要一段含格式、链接、代码或图形预览，整篇仍使用受限网页。结构化摘要也保留原渲染路径。
最新两条记录和当前输出即时渲染。较早记录只在视口及上下各一屏内预取，停留 65 毫秒后再创建网页。
离开预取区会取消待加载请求并释放旧网页，已测量的行高随当前列表项保留。不同网页不共用临时存储。
复制取原文。显示方式不改变持久化、检索或送给模型的内容。

macOS 侧栏允许在项目 A 运行时展开或折叠项目 B、创建或打开 B 的聊天并行运行。展开状态只保存界面偏好。
收展按钮按项目标识读取最新状态。项目列表异步刷新时，保留发出读取请求后用户对同一项目的最后一次点击。
列表中的项目顺序、属性和删除仍以存储返回的数据为准。保存失败时显示错误并从存储回读，切换身份时清空未完成的刷新。
任务运行时可通过项目行、右键菜单或项目列表查看项目主页。切换会话时保留各自的草稿和运行状态。
身份切换或工作区切换期间暂缓导航。任务运行期间禁用新建项目、编辑项目属性和修改引用。
**移除项目按目标项目复核**。其他项目在运行不阻止移除空闲项目，
但目标项目有运行中聊天、未结算回合或待核对回执时不能移除。确认前后都要复核项目和身份状态。

macOS 设置中切换 Skill 版本时，保留当前作用域的启用意图。已请求启用的 Skill
即使因旧版本缺少依赖而暂时未生效，切到可用版本后也会按新版本参加下一回合的依赖检查。

macOS 聊天输入区可设置、更换或清除普通聊天的工作区。选择目录或清除之后先核对，
只有确认后才写入。底层预览及确认使用同一套 `chats.workspace.preview`、
`chats.workspace.apply` 接口，空 `path` 表示解除普通聊天的绑定。确认检查聊天、
项目和绑定版本、目录身份及历史摘要。活动回合或扩展请求未结算时禁止变更；关联目录时
拒绝应用私有数据及其祖先。变更保留聊天、草稿、模型、已保存的执行记录和项目默认目录，
仅影响后续工作区操作。已有聊天的绑定按原样保留。无工作区的普通聊天分支有自己的
调度标识，并继续以关闭工具的策略运行。

工作区的 `list_files` 按文件名排序列出目录的直接子项。结果超过单次条目或输出字节
上限时，返回 `entries`、`truncated: true` 和 `nextAfter`。继续读取时使用同一
`path`，并将 `nextAfter` 传给 `after`。`limit` 可指定每页 1 至 1000 项。
未指定分页参数且结果可一次返回时，仍返回条目数组。目录分页是只读操作。

聊天使用本地短语作为临时标题。收集到前三条有效用户文本后，可用该回合模型请求一次
短主题。标题请求借用本次回合凭据，超时为 8 秒。失败保留本地标题，手动改名优先。
因此外部模型路线可能收到一次额外请求，并计入该路线用量。

每个 C store 由自己的串行队列使用。主 store 持有进程独占锁并负责启动恢复；
`dc_open_agent_worker` 创建独立 SQLite 连接、复制同一进程锁描述符，不执行启动恢复。
协作页先显示当前项目正在执行、等待和停止中的任务，再显示当前聊天及其分支的结果。
旧协作会话仍可用于安排任务。卡片只调整已加载项目的显示顺序，加载更早的任务仍用服务返回的分页游标。
并行委派遵守协作资源中配置的并发上限。共享 C 调度器处理资源冲突，写入时重新核对文件版本。
在 Agent 协作中选择「普通聊天」，可从已有已完成回合的普通聊天创建分支，
为该分支单独选择模型并启动任务。分支保存已提交的历史和附件引用。
普通聊天分支任务以关闭工具的模式执行，项目协作仍使用工作区绑定与逐次批准。
已完成的本地项目任务可用「继续任务」将新输入排入原聊天。继续使用原模型和
父任务关系，按当前项目权限逐次批准工具。入队时记录聊天和模型配置的依据，
执行前发现历史、工作区绑定或模型配置已变化时，保留原聊天并要求重新提交。
选定项目后，可在「任务树」中逐层展开已登记的子任务并翻页。树中保留每项
任务的来源聊天、当前状态以及运行、停止和查看记录入口。刷新会重新读取当前项目。
父任务在子任务委派边界停放租约，再恢复原续体；子任务不继承工具批准。

兼容引擎启用时，项目 Agent 提供前台 `workflow` 工具。固定的 DSH JavaScript 执行模块
在隔离进程中运行。子任务沿用当前项目，模型默认继承父任务。每次准入单独询问，文件等工具效果继续走子任务
自己的审批。当前项目的写租约使子任务串行，同一任务树共用委派预算。子任务保留独立来源聊天，
父任务的 Workflow 结果可返回部分成功。已准入子任务之后丢失回执时，父任务保留未知效果并停止。
脚本可为单个子任务传入对象 schema。子任务通过专属的 `structured_output` 提交并结束回合，
父任务在提交成功后收到结构化值。子任务只返回普通文本时，该项结果为空。
脚本也可以单独指定 `agent(prompt, {provider, model})` 的服务商或模型，省略的选项从父任务继承。
宿主从同一配置台账查找匹配的模型，审批显示解析后的服务商和模型。批准后才从系统凭据存储读取
该路线所需凭据。缺少凭据、名称有歧义或者批准期间配置变更时，目标模型不会收到请求。
设置 `run_in_background: true` 后，Workflow 返回后台任务编号。回执随发起回合写入来源聊天，
原生队列在回合结算后执行。剩余委派预算转交后台任务，执行时继续检查原来的引擎身份、
配置修订及工具范围。发起会话可用 `job_status`、`job_output`、`job_list` 或
`job_cancel` 管理这个任务，并通过协作收件箱收到结算通知。重启后可确认或继续已提交且
尚未开始的任务，正在执行时失去宿主的任务保留未知结果与子任务回执。

兼容引擎启用时，项目聊天可使用 `run_code` 编排当前允许的文件、后台任务、扩展工具和 MCP 工具。每次运行冻结
本回合可见的工具定义。脚本写文件、启动和取消任务、调用扩展工具以及调用 MCP 工具或资源均逐次审批。后台任务的状态和输出按发起
会话查询，输出可分页读取。工具详情保留外层调用和对应的子调用回执。
获批的扩展子调用返回附件或附加上下文时，Desktop 将它们与子回执一起保存。外层 `run_code`
回执提交后，附件可从同一聊天的工具记录打开。模型按子调用顺序收到含图片的主结果和所有
附加上下文，并看到它们来自不可信工具输出。纯文件主结果保留在工具记录里供下载。
图片按当前模型路由发送像素或文字描述，文件保留可下载的原始字节。
普通扩展工具已确认返回后按 Stop，工具记录仍可打开已返回的附件。后续模型请求只包含已接受的
附加上下文，主结果位置保留取消回执。
脚本的 `inspect` 输出按完整 JSON 的 UTF-8 字节计量。某次输出超出限额时，宿主保留已接纳的输出和已结算的
子调用回执，并停止该脚本继续派发工具。
在 macOS 和 Ubuntu 的通用设置中开启「项目仅使用 run_code」后，已启用项目工具的聊天和
协作任务只向模型提供 `run_code`。宿主拒绝模型直接调用其他工具。兼容引擎不可用时，
回合在请求模型前结束。此选项默认关闭，Desktop SDK 对应的布尔设置为 `desktop_ptc_only`，
暂停后恢复的回合沿用发起时的设置。

Dunlin Command 可在终端审批的项目 `start` 与 `followup … ask` 请求中传入 `--ptc-only`。
每项需要批准的子调用通过 `review TASK_ID` 单独确认。独立运行的 Command owner 可以用
`--compat-assets /绝对路径/ExtensionAssets owner` 恢复当前身份已启用的兼容引擎和 DSH 插件。
该启动方式沿用已保存的引擎路径、验证身份和插件授权。插件工具产生的效果仍需逐次审批。
桌面客户端在线时，Command 复用客户端的引擎。

原生界面冻结任务模型配置，分别持有取消通道，按顺序展示工具审批。运行中的只读页面
通过 WAL 快照读取，不阻塞模型请求。切换身份仍需全部任务结算；移除项目按上文的目标范围复核。
关键词索引在源记录提交后异步处理，错误不能反向删除原始会话。

运行轨迹在模型回执到达后显示输入、输出及合计 Token，重试和上下文摘要各按请求计入。
用量随轨迹保留，关闭详细内容采集时仍可查看。供方没有回传用量时留空，只收到部分回执时标注部分统计。

### macOS 上下文占用与压缩（开发版）

**用量显示。** 底栏 `context.info` 只用单色电池的填充表示**剩余窗口比例**，不显示数字、不按用量变色。
图标刷新使用 `context.usage` 的可选布尔参数 `indicatorOnly=true`，跳过完整会话和压缩摘要的读取与估算。
同一身份的图标只保留一次在途查询。读取期间切换会话或打开详情，只补读最新状态。详情和 Command 默认取完整视图。
退出应用时，SwiftUI 撤销自有浮窗的展示绑定，AppKit 确认关闭后再结束应用。等待关闭通知超过 5 秒会撤销本次退出，
恢复工作区的可用状态，不直接关闭内部窗口。此等待与草稿落盘和插件收尾配合使用。
点击打开 `context.panel`：当前占用取 `context.usage` 中最近一次有输入统计的主请求，不计草稿，
也不被辅助摘要的 `context.model.metrics` 覆盖。占比显示到小数点后一位，词元数用 k/M 缩写。
没有观测值时电池不填充，面板说明原因，不把未知当作零用量。窗口、模型上限、输出与协议预留、
可用输入预算分别展示；「历史压缩」是摘要的估算大小，不是节省量，「完整会话」是规范历史的估算大小。

**自动整理。** 是否触发由待发送的消息和工具定义的本地估算决定，不看电池读数。
macOS 设置页默认触发比例 80%（可选 25%–95%）、近期原文比例 16%（5%–50%）、摘要上限 1,024 词元（受输出预算约束）。
在“上下文压缩”中展开预算，可以改为保留最近 1–8 个完整回合。窗口切换方式时保留原有比例和余量，切回时恢复。Command 显式设置 `retain-turns` 会清除旧比例和余量。两种入口都以 `retainCompleteTurns=true` 标记明确选择的完整回合模式，发请求时不附带比例和余量。

旧设置没有选择标记且只保存了 `retainTurns` 时，保持原来的兼容行为。Command 继续按完整轮次保留，原生窗口采用下表的比例及余量默认值。两端要使用同一策略，可以在任一端明确选择完整回合，或在窗口中显式设置原文比例。

| 量 | 可计算窗口时的 `compaction-basic` 策略 |
| --- | --- |
| 消息预算 `M` | 有效窗口 `W` 减输出预留 `O`。实际输入上限 `I` 另受协议预留和独立输入上限约束。 |
| 近期原文目标 `R` | `floor(M × retainRatio)`；宿主也可改传固定 `retainTokens`，两者互斥。 |
| 整理余量 `B` | `headroomTokens` 默认 65,536；若 `M − B ≤ R`，改用 `floor(M / 4)`。 |
| 触发线 `T` | `min(floor(W × threshold), M − B, I)`。估算达到 `T` 时开始整理。要求 `R < T`，显式比例还须满足 `0 < retainRatio < threshold`。 |

从末尾逐条累加到 `R`，切点遇到工具回执或排队附件时向前移动，避免拆开配对，所以实际保留量不保证恰好为 16%。
只传旧 `retainTurns` 而没有新策略字段的请求仍按完整轮次选取。窗口和独立输入上限都未知时，
`localTriggerOnly` 对纯文本使用 `65,536 × threshold` 作整理提示线，不据此推断服务商窗口。

按比例整理可能把当前用户的问题与后续工具结果分开。macOS 端会在请求预算内补引本轮用户目标，短目标完整保留，长目标按 UTF-8 字符边界取首尾各至多 256 字节。引用不提供任何权限，不改写已存摘要和授权记录。需要中间细节时仍应通过 `context_search` 查询索引并重读对应原文。

**可见对话索引。** 新建索引时，384 至 4,095 字节的单行对话先整行排除凭据和疑似代码，再按中英文句末分隔符提取短句。末尾无句号的短句也可命中。每句少于 384 字节，每条摘录仍限制在 4 KiB 内。文档、代码和围栏保留各自的摘录规则。展开的引用内容不进入对话摘录。旧索引不批量重写，检索无结果时仍需按会话或源文件核实。

**请求副本与规范历史。** 整理只改变发往模型的视图，原始聊天、附件和工具回执仍在本地。以下路径有不同的适用范围：

- `shortenToolOutput` 只剪枝最后一次用户提问之前的工具文本，不碰当前工具链。默认超过 8,192 个 Unicode 码点才替换为头 4,096 个、`\n\n[... tool result middle pruned ...]\n\n` 和尾 1,024 个。可用 `toolResultPruner` 覆盖 `thresholdChars`、`headChars`、`tailChars`，头尾加标记不得超过阈值。尚不覆盖富内容块或 DSH 持久 `compaction/prune` 事件。
- 内置语义策略对较早历史请求八节 Markdown checkpoint（Primary Request and Intent、Key Technical Concepts、Files and Code、Errors and Fixes、Pending Jobs、Current Work、Next Step、Critical Context）。章节是提示要求；宿主检查非空、无工具调用且不超过 65,536 字节，不逐节验收或逐句核实。
- 只有一个长工具回合、没有可切出的历史时，启用语义恢复可在达到阈值后整理本轮较早的已结算回执，优先保留最新批次原文。工具回执恢复采用下文的原文核对，不套用八节格式。若无法缩短且仍在硬预算内，可保留原请求；不能借此突破硬预算。
- 服务商拒绝输入窗口时，可在本步骤内改发一次更短的视图。要求卸载图片时，桌面按聊天准备消息的顺序，选最旧且尚未卸载的 user/tool 图片消息，以 `(chat, seq)` 写入 `attachment_offloads`。后续投影省略该消息的像素，用户图片附 `Image omitted by durable offload` 提示。与仅省略历史图片的偏好不同，持久卸载可涉及当前提问，尚不能精确到同一消息内的单张图片。分类和次数见[模型协议](model-protocol.md)与[运行时](runtime.md)。

**手动整理与事件。** `dc_compactor_compact_now` 是 C 宿主入口，不表示已有界面按钮。空闲聊天无需达到阈值，
保留最近一轮，整理较早完整回合。运行中返回 `BUSY`，无可整理范围返回 `NOOP`；取消、来源变化、摘要或提交失败分别报告。
正常生成摘要时可观察 `compaction/start`、`compaction/summary`、`compaction/end`。`manual_compactions` 中的检查点
按聊天、配置摘要和历史前缀内容匹配，派生视图缩小且符合预算时，阈值以下也能复用。
自动触发和超限恢复分别有 `agent/pre-step`、`agent/request-error` 观察事件。仅注册 `dc_compactor_summary_error_hook`
时，可在摘要请求失败后通过 `compaction/summary-error` 和回调决定重试，含首发最多四次；取消或整轮截止不重试。
这些是 C 宿主能力，不代表完整 DSH waterfall 或事件格式兼容。

### macOS 输出上限与原生续接

模型单次输出耗尽时，续跑提示统计原问题下的全部回执，只列出本次运行的失败工具。若耗尽时没有可拼接的正文草稿（例如模型写了前缀文本后工具调用被截断），即使流中已显示过文本，只要本问题回执完整结算并满足分段恢复条件，仍可按已结算回执自动续写，并提醒下次只发一个简短完整调用；被截断的工具调用不会执行或重放。已存在可续写正文草稿时，仍优先走不携带工具的正文续写并在耗尽后保留输出上限停止。

原生续接协议（Responses、Anthropic、Gemini）的已发送前缀受准入摘要保护。本地预算裁剪只能移除
最早的完整旧回合；发生这种整回合裁剪后，下一次请求会按裁剪后的历史重新准入，持久日志仍保留被裁
删的原文，恢复时按同一前缀定位后继续。其他任何前缀改写（包括工具回执内容被改动）仍会被拒绝并
停止本轮。工具失败后补写“未执行”结果同样受此约束，不能因本地裁剪导致模型循环中断。
请求期的临时输入（例如读取进度提示）只在该次模型请求有效，不属于已准入的持久前缀；
提示内容变化或被移除不会触发“续接历史校验失败”。工具失败后的修复请求会在开头加入/替换
system 修复指令、只保留当前用户回合，或构造仅含指令与用户问题的合成请求；这类宿主自己的
视图调整不进入“历史损坏”判定。准入校验只要求 assistant 消息（含 provider 续接胶囊与工具
调用）和 tool 回执保持旧的完整后缀（可追加新行），system/user 请求包装允许变化；真实
assistant/tool 内容被改写仍然拒绝并停止本轮。

投影检查点自身带顶层摘要校验，不再要求同一活动回合内较早的工具提案逐条匹配最新投影摘要；
上下文恢复或本地裁剪推进投影后，继续/重试不会把旧提案误判为状态缺失。来自失败修复、读路径
或本地裁剪等宿主临时请求视图的投影标记为 `hostView`，恢复时若不能按规范历史加载，会丢弃该
临时投影并按当前历史重新准入；未标记的投影快照缺失、改写或来源篡改仍拒绝。升级前没有顶层
摘要的旧检查点保持兼容，旧行摘要不一致时也允许上述重新准入，避免同一聊天升级后继续停住。
校验失败的主提示会指出具体工具提案序号、消息序号与工具名及原因（临时输入、缺少原生续接块、
协议/模型配置不一致、摘要不一致、投影缺失或无效），无需展开技术详情才能定位停在哪一步。
同一回合的完整设置哈希因请求期字段（自动标题、附件队列版本、整轮时限或宿主事实/安装路径）变化而
不同，但模型路由、协议与凭据版本、工具面、权限模式、上下文策略和工作区绑定一致时，继续/重试仍
按同一模型配置处理；真实切换模型、改工具面或改工作区绑定继续拒绝。

macOS 宿主会在模型提交新提案后把可发现的命令改写成实际执行入口（例如 `shell`/`exec` 的可执行命令改写为 `host_exec`，登记主机的命令改写为 `ssh_exec`，或归一化已完整 `job_status`/`job_output` 参数）。改写只更新本次新提案的 `tool_calls`，并同步同一 assistant 消息 `_dunlin_provider.output` 原生续接块中的工具名与参数；`id`、`thinking` 与签名等不可变字段保持原样。下一次请求仍逐项比对已保存 `tool_calls` 与原生块，真实内容改写继续拒绝。带原生胶囊的消息不再按路由入口恢复旧参数，避免与原生块不一致；chat 协议的旧工具名视图恢复不变。升级前已保存的历史在请求期仅当能用原生调用重放同一路由并得到完全相同的 `tool_calls` 时修复请求副本中的胶囊，无法证明来自路由的差异继续拒绝，持久历史不被改写。

macOS「通用」中的「聊天回合时限」标注默认为「不限制整轮时长」，可选 5、10 或 20 分钟。
只有用户显式选择时才写入 `task_timeout_ms`；未写入时 macOS C 层缺省为 0，不设整轮截止。
工具仍受独立时限约束（缺省 120 秒），模型仍有连接、首字节与空闲时限，取消与停止仍有效。
有副作用调用须预留完整工具窗口；只读调用可按剩余时间夹取，详见[超时与长命令](timeouts.md)。设置随当前身份保存，
用于之后在本机手动提交的聊天任务。模型请求和可选标题使用本回合剩余时间，标题最多使用 8 秒。
等待模型返回时，聊天会显示等待秒数。已冻结的回合按原快照恢复。单回合超时后，工具记录保留已经提交的结果。

命令收到系统权限错误时，聊天提供说明和原始工具记录。已结算且可安全继续的回合可以选「我已处理」或「跳过受阻步骤」，
分别准备续做草稿，用户确认发送后才请求模型。后续回合先核对可能已经产生的效果。

程序可用性先通过只读的 `inspect_environment` 查看，满足要求的程序直接复用。该工具使用项目工具服务的搜索路径。
命令运行器使用独立搜索路径时，需要在所选运行器里确认可用性。版本检查按任务需要执行。
macOS 命令运行器保留 App Sandbox，`xcrun` 与 `xcode-select` 在沙箱内必然失败，因此在派发前拒绝并给出
使用绝对工具链路径或项目文件工具的纠错提示，不消耗一次工具执行。`xcodebuild` 走既有的宿主机适配路径。
`host_exec` 的提交回执返回经发现校验的 `resolvedProgram` 绝对路径，后续命令应复用该路径而不是猜测
Homebrew 路径；沙箱命令以 `exit_code=127` 报告找不到程序/路径时，结果附带提示：使用经 `host_exec`
`resolvedProgram` 或 `capabilities` 验证的路径（Python 为 `/usr/bin/python3`），或直接用 `host_exec`
按程序名调用，不要重复猜测路径。

已配置服务商列表按当前身份的有效凭据查询官方额度接口。DeepSeek API 显示可用余额，DeepSeek
账号显示充值和赠送余额，Kimi Code 显示账号返回的各周期剩余比例及可用 Booster 余额。
查询在后台执行，可手动刷新；自动查询只读。macOS 手动刷新套餐时可使用现有授权续期，授权失效需重新登录。
打开账号管理时，macOS 在后台读取当前身份的本地凭据状态。钥匙串不可访问时会单独提示。已保存的服务商仍可见，账号面板在凭据缺失时显示未登录，套餐令牌已过期时提示过期。这个状态检查不弹钥匙串授权窗口，也不会刷新令牌。
macOS 的模型面板把服务商、模型、思考强度和额度放在同一处。执行期间只设置下一轮。
模型支持的档位与已选档位分开保存。添加模型后再确认新的思考强度会产生两次配置提交。只预览、取消、切换到已保存的同档位或重启读取均不增加配置修订号。旧预览不能覆盖之后保存的配置。
Kimi Code 支持比例和计数两种回包。按返回的独立周期显示剩余比例、可用计数与本地重置时间。
未指定周期的总额标为套餐。金额按十进制四舍五入到两位。无法读取凭据、服务商拒绝或限流时显示相应原因。
返回 Codex 周期响应头的连接显示最近一次请求报告的额度和时间，不跨身份复用，也不转发凭据。
macOS 上，套餐重新授权或手动刷新会更新同一身份下的额度视图。设置中统一在服务商行显示额度，账号管理区仅处理授权，避免重复读取。Moonshot 开放平台密钥仅查询配置所在的官方域名（api.moonshot.cn 或 api.moonshot.ai）的 /v1/users/me/balance。可用余额和现金、代金券等分项分别显示，不重复相加。
ChatGPT 套餐仅在已授权的 api.openai.com/v1/models 上读取周期响应头。未收到周期数据时提供官方用量入口。OpenAI API 密钥连接提供账单入口，不将组织成本或请求速率换算为余额。
短暂请求退避时显示倒计时和重试序号。额度用尽时，[额度提示](model-selection.md)悬浮在输入区上方，显示受限周期和可用的重置信息。用户可以暂停自动复查、手动重试，或通过原模型按钮换用其他连接。

## 模型工具面收敛（2026-12-21 决策，第二版 2026-12-22 已实施）

用户确认的收敛原则：凡是 Agent 能通过命令行或文件系统完成的能力，不再单独封装成模型工具；只保留
一个执行入口，以及属于用户体系、记忆体系和宿主注入能力的工具。

- 不保留 `apply_patch`；文件编辑的并发与冲突保护移到 shell 执行层。
- `goal`、`todo`、`schedule` 属于“用户体系”的任务目标，保留为封装工具。
- `read_image`、`web_search`、`run_code`/`workflow`/`agent_*` 直接参考 DSH 固定 rc.3 设计。
- 文件读写、列目录、搜索、环境探测、HTTP 获取等能由 shell 完成的封装按裁决表删除或合并；
  默认收敛面从源 schema 删除旧封装工具并拒绝准入，保留 `shell`、用户域、记忆域与宿主注入能力。后台作业的查询与取消尚未合并；
  DSH legacy（`desktop_file_profile: "dsh-rc3"`）、只读与无 shell 配置保留各自入口；PTC-only 对模型只提供 `run_code`。
- `shell`/`exec` 支持可选 `expected_sha256`（工作区相对路径到当前 SHA-256 或 `new`）前置检查：
  在审批前与派发前核对当前文件，缺失/不匹配返回 `file_version_conflict` 且不执行命令。
  声明目标实际改变后记录到同一 `file_operations` before/after 历史并支持既有回退；未声明目标不伪造历史。
- 审批、风险、回执、输出上限、超时、取消和未知效果不重放统一挂在执行入口实现一次。
- 本页上方仍描述收敛前的工具名；旧会话与旧工具记录保持可读，不重放。DSH 参考项
  （read_image/web_search/run_code/workflow/agent_*、structured_output 与宿主资源读取）已按
  [工具裁决表](tool-surface-20261221.md) 保留最小集合。

## 数据与配置

默认数据根为 `~/Library/Application Support/Dunlin C/`，权限 0700。
身份目录分别保存会话、设置和派生缓存。原生验收包通过 Info.plist 的
`DunlinAcceptanceDataDirectory` 使用独立测试目录，不复制用户密钥或聊天。

- `settings.json`：当前身份的界面、设备、上下文策略等设置。
- `conversations.sqlite`：权威聊天、项目、模型配置、Skills、工具记录、授权、媒体文本、
  关键帧、记忆和持久索引任务。图语义使用 SQLite 索引节点与边实现。
  知识库检索会显示资料修订和片段在原文中的 UTF-8 字节范围。模型读取知识
  片段时会收到相同来源位置及摘要。资料移出可见范围、删除或关联失效后，
  旧片段不会再进入新的模型请求。
  移除项目时会显示原目录的绝对路径。确认后移除应用内关联的聊天和缓存，保留磁盘上的原目录及文件；已打开的项目资料和搜索结果会清理。
  C 服务在读取资料及来源关系时核对范围是否仍然有效，保留已存的来源记录。
  撤权后的详情保持失效状态。随后到达的文档、片段或全文复核响应都不能重新填入旧正文。
  知识库搜索和聊天检索会先选直接命中，再按剩余预算补同一资料内可验证的相邻
  片段。每个直接命中最多补一个相邻片段。
- `history.sqlite`：可重建的本地词项索引。清除索引后，macOS 会关闭已打开的搜索原文，
  清空缓存结果并保留搜索词和原始聊天。即使磁盘上的派生索引仍待清理，此规则也适用。
  聊天移动到其他项目后，已提交的检索会按原关键词和筛选条件刷新。按项目查看原文时，
  C 宿主在读取权威消息的同一查询里核对聊天目前所属的项目。
  删除聊天提交后，已打开的来源和相邻消息立即撤下，搜索词与其他聊天的命中仍可使用。
- `trajectory.sqlite`：可关闭的本地运行轨迹；不是工具执行成功的替代证据。
- `Compatibility/`：用户开启后准备的独立兼容环境；满足要求时可复用系统 Node。
  macOS 的隔离 Workflow 与 PTC 启动器只允许读取已选 Node 的库依赖及其符号链接。
  已验证官方独立 Node 和 Homebrew Node 26.13.0。
- API 密钥：系统 Keychain。C 请求只借用本次解析的密钥，不修改进程环境或写入日志。

聊天删除以事务清除源与引用，并保留持久派生缓存清理任务。macOS 中，失败或已停止的任务
（含残留的待审批授权、能力租约、待处理标记、中断/结果未知的工具记录、`unknown` 结果以及
宿主重启后遗留的未完成运行记录）可以直接确认删除，删除事务同时清理对应授权、租约、工具
记录、运行记录与派生缓存；正在本进程执行的任务、未完成的活动调度和运行中的扩展/媒体会
阻止删除。项目文件和已发生的命令、远端服务效果会保留。

## 构建与验收

在 Xcode 打开 `dunlin-copilot/macos/DunlinCopilot.xcodeproj`，选择
`DunlinCopilot` scheme 与 My Mac，按 ⌘R 启动当前工作树。命令行运行
`scripts/build-macos.sh` 使用同一工程、Debug 配置和项目 DerivedData。检测到运行中的 Dunlin Copilot 时，脚本将本次验证产物写到单独的 build/running-debug.* 目录，避免重签期间破坏正在执行的任务。
日常功能验收使用这个 App 和现有应用身份。独立验收可显式指定临时数据根。

调试时，Xcode 需要从 PATH、Homebrew 或仓库内已有的 `build/tools/cmake-4.4.4/bin` 找到 CMake。仓库内的目录是可选构建工具位置。构建脚本不会自动下载或全局安装工具。

使用 Apple Development 证书在 My Mac 上运行 Debug 版时，内置 Command 经启动器进入独立的 `org.dunlin.command` 应用包。它与 Copilot 共享同一项目的钥匙串访问组。Copilot 退出后，独立命令宿主仍能通过相同的本机身份读取已保存的模型凭据。服务商密钥不经进程参数和 IPC 传递。项目命令助手是另一个应用，继续使用 App Sandbox。

开发描述文件必须包含当前团队、开发证书、注册的目标 Mac、共享组和 Command 的应用标识。若 Copilot 使用覆盖两者的团队通配开发授权，可复用 Xcode 嵌入的描述文件。若它只授权 Copilot，请在本机的 Debug 构建设置中将 `DUNLIN_COMMAND_DEVELOPMENT_PROFILE` 设为独立 Command 开发描述文件的绝对路径。不要提交本机描述文件。构建时若 Xcode 传入目标设备标识也会核对设备范围，实际取用应在目标 Mac 上用隔离的合成凭据确认。无开发签名的调试包不保证能访问共享组。切换签名模式请使用独立的构建目录。

Release 通过同一 Xcode 工程原位直签，使用 Developer ID Application 及本机已有的匹配描述文件。
Copilot 与 Command 的应用标识分别为 `org.dunlin.desktop` 和 `org.dunlin.command`。
主应用不启用 App Sandbox，命令子进程保留沙箱。构建配置、时间戳及嵌套组件校验见
[Release 直签记录](../reports/mac-inplace-release-20261229/README.md)。
日常复验复用已有产物。若应用仍在运行，先正常退出再原位构建，避免生成额外副本。

Xcode 资源脚本需要 Node.js 与 npm（构建期打包固定的可选宿主，不会启动插件）。
脚本在 Xcode 自带 PATH 之外查找 `/opt/homebrew/bin` 和 `/usr/local/bin`，
不依赖终端的 shell 配置；缺少工具时会输出明确的安装提示。

目标系统为 macOS 26+；当前机器为 macOS 27.2 ARM64。依赖构建固定版本的
json-c、OpenSSL 和支持 WebSocket 的 curl；产物依赖闭包另行检查。
本地签名不是开发者分发签名，也不意味着完成公证或商店审核。

`build-desktop-test-macos.py` 生成 C 测试库与输入哈希，`--sanitize` 启用 ASan/UBSan。
本地 HTTP/WebSocket 模拟服务能验证真实 C 执行链、协议和受控工具效果，不能证明外部
模型服务兼容性、实际麦克风/摄像头质量或其他平台等价。

## v5.1 桌面验收范围

macOS 客户端已逐项对照 v5.1 确认稿核验 88 个非通话页面及状态，并补验独立工具执行记录页在科技白和科技黑下的列表、详情和返回对话。

Ubuntu 18.04 和 24.04 客户端均已在隔离的 X11 与 Wayland 会话中启动原生 GTK 窗口。验收操作覆盖切换模型后继续聊天、项目文件修改审批、命令授权、协作调度，以及权限撤销与重试。共享 C 服务的模型请求发往本地独立测试服务。OAuth 测试服务根据受保护资源的实际响应确认令牌已撤销。Ubuntu 业务验收记录（本地记录）

Ubuntu 图形验收使用无头显示服务。实体 Ubuntu 桌面及第三方厂商凭据下的模型、账号授权仍待实机核验。语音和视频通话保留为实验性 TODO，包括真实麦克风、摄像头、本地语音识别与实时通话服务。

DSH 插件按声明的服务、平台、版本和界面能力检查兼容性。缺少必要能力时，客户端显示原因并阻止安装或启用。未经验证的插件在满足必要条件时可安装，商城保留谨慎安装提示。

在 macOS 上，「插件」集中显示已装版本、可用性、开关与故障记录。「商店与来源」按来源管理目录。
未开启兼容环境时可先查看社区索引和版本，安装时仍校验环境、包来源、摘要与兼容性。
从已安装插件进入更新页时只筛选该包，直接进商城时显示全部。相同包名的本地版本不计作 npm 下载。
「DSH 兼容环境」用于启用、核对和修复，普通聊天与项目操作无需 Node.js。

侧栏中点击项目图标、名称或行内空白打开项目概览，展开箭头只控制会话列表，齿轮打开设置。
选中会话时高亮对应的会话入口，项目行不同时高亮。

## 本地输入转写

macOS 可显式开启 Speech 本机输入转写，并选择中文或英文；检测到
`supportsOnDeviceRecognition` 且授权通过才创建请求，每个请求固定
`requiresOnDeviceRecognition=true`。输入音频仍发送到用户配置的 AI 通话服务，
这里的“本地”仅指输入文字识别，不代表整场通话离线。服务端输入 ASR 与本地
输入 ASR 二选一；AI 输出的服务端文本仍正常保存。

适配器只保留有界内存 PCM，按服务端输入提交边界识别，单段最多 60 秒，
最多两个待识别段；网络时延可能使边界包含尾部静音。仅提交最终识别文本，
失败/超时/排队溢出记录缺口，停止后最多等待五秒结算再取消。长期原文、
来源标签、保留与身份隔离仍由独立 C 媒体服务负责。系统 Speech 权限撤销
进入手动系统设置流程，不把本地租约失效冒充系统授权已撤销。

当前仅有 SDK 编译及 C 来源/权限边界测试；本机识别可用性、实际语言质量、
麦克风硬件、实时服务和声音播放需要单独设备验收。原始录音录像已有独立 C 容器、存储和原生回放实现，当前验证使用隔离合成媒体，见下文。
参考 Apple 官方 supportsOnDeviceRecognition、requiresOnDeviceRecognition、
SFSpeechRecognizer.requestAuthorization 与 endAudio 文档。

### Command 所有者的本机知识引用

在运行 `dunlin --desktop-data DIR --local-knowledge owner` 时，当前身份的
Command 所有者允许新任务、聊天跟进与到期提醒使用资料引用。查询采用当前身份
已经启用的本机嵌入配置，缺少凭据或服务不可用时使用词项检索。携带历史的
跟进请求只把本次新指令用于嵌入。保护型嵌入服务的凭据通过平台保险库按身份和
模型读取，使用与桌面端相同的绑定。

该选项由启动所有者的进程提供。IPC 任务参数无法启用知识引用。本机检索期间
取消会阻止聊天模型请求和回合提交。显式 `continue` 校验先前冻结的引用并沿用
此次启动的授权。继续启用了引用的回合需要保留此选项，无需再次推理。

### 已启用扩展的启动恢复

客户端装配扩展资源后调用独立 C 服务 `extensions.restore`。外部 Node 和宿主
Python 使用之前明确启用的可执行路径。macOS 沙箱 Python 直接恢复已启用的绑定，
使用应用内签名封存的镜像。恢复流程不会下载缺失引擎或确认升级。
启用状态、精确版本和配置在本地持久化；恢复前重新校验包摘要与兼容
条件。已停用、被隔离和有未知执行结果的包不会自动恢复；重复调用不重新激活
已运行的实例。某个宿主恢复失败不会阻断另一个宿主，界面提示检查扩展设置。
配置是本地插件配置，不是凭据保险库；密钥仍应使用宿主提供的凭据引用。

### DSH 兼容环境的资料迁移

现有审核切换会记录目标 Node 和资产摘要，并在发布时暂停受影响的 DSH 插件。
插件的原版本、配置和客户端存储仍在当前身份下。客户端存储已接入切换审核
和私有快照。审核只显示归属和摘要。正常切换保留原内容。显式回退恢复该次
切换前的值和未写入状态，并保存将替换的值供再次回退。卸载会删除该插件的
快照正文。历史回执保留最近一次成功切换的可回退范围和未知结果。

首次启用沿用身份下的 `Compatibility/dsh/.dsh`。审核切换为候选分配
`Compatibility/profiles/<切换记录 ID>/.dsh`，Node 下载和系统 ABI 文件继续使用
`Compatibility/dsh`。显式回退也从保留的原目录复制到一个新目录。冷启动和
手动停用后恢复使用最后已发布的目录。

macOS Developer ID 应用原位更新时，可以延续已核对为签名封装等价的内置 DSH 资产。
桌面验证正在运行的签名应用、实际资源路径、已批准的 Node 摘要以及本次启动内容。
原批准身份保留给应用回退，当前运行身份用于切换审核。更换 Node、实际资产或外部
来源仍执行已有身份检查和审核。

macOS 有时会从只读的 App Translocation 映射打开下载的应用。对当前通过签名校验的
Copilot，只有在系统挂载来源、挂载属性、应用目录、主程序、资源目录和清单的文件身份
均匹配时，审核记录才使用原安装路径。执行时仍从本次核验的实际路径加载。
重新打开同一安装包不需要因映射路径变化重复修复。外部资源、实际移动的目录、内容变更
和只有相似名称的路径不享受这项处理。

macOS 上，已保存的 Node 或资源身份变化导致恢复停止时，可在「DSH 兼容环境」重新检测。
旧路径已消失时重新查找本机 Node，手填的错误路径仍显示失败。审核当前与候选的路径、摘要、
将迁移的资料和留在旧目录的文件后，确认修复并启动。运行中的引擎继续走正常审核切换。
取消不会替换身份。安装、修复均不会自动启用各个插件。

Copilot 的「插件」页区分正在加载、读取失败与确实为空。清单返回前不显示零个插件，
读取失败可在原处重试。显示的总数来自当前身份最近一次成功读取的安装清单，
启用数按实际运行状态统计。兼容环境等待恢复时，仍可查看已安装的版本。

macOS 从 0.4.0 覆盖升级到 0.4.1 时，兼容资源清单变化会暂停恢复。打开「设置」中的「DSH 兼容环境」，
选择「检测并恢复」，核对版本、环境和文件摘要，再选择「确认修复并启动」。回到「插件」逐个启用此前使用的插件。
共享 C 层只在显式修复时为下列已核准的原包提供额外适配。Command 和 Copilot 显示同一份审核清单。

- `dsh-catppuccin` 0.2.6（适配 3）可迁移 `catppuccin-state.json` 中的主题和玻璃效果设置。
- `dsh-project-manager` 0.57.0（适配 3）可迁移 `board.json` 中的独立分组、卡片、备注、任务和一层子任务，
  以及符合原包格式的 `events.jsonl`。分组目录须与看板 ID 一致，仓库目录必须为空。
  关联外部文件、仓库、链接或会话的看板不在此范围，修复会停止并保留原目录。
- 项目管理器的 `hub/AGENTS.md` 与各组生成的说明、商城的 `profiles/web/.dsh-market/log.ndjson` 和 `state.json`
  都留在旧目录，只核对摘要。不会将旧说明作为指令带入新环境。

适配器要求包的归属唯一，版本、安装清单摘要和磁盘内容一致。审核、暂存与提交时再次检查资料。
未知文件、链接、权限异常、过大或不支持的资料都会阻止修复。保留旧目录，避免原地覆盖。

- 切换审核要记录两边的引擎与资料格式、受影响的包和依赖、当前资料的摘要及
  是否有可用适配器。配置中的秘密值与资料正文留在宿主私有存储。旧目录按原样
  归属当前环境，直到用户确认切换。
- DSH 的 `storage/workspace.json` 仅接受已验证的 workspace v2 结构。
  插件可在清单声明 `"compatibilityData": "dunlin.plugin-state.v1"`，将可迁移
  资料放在 `DSH_HOME/<packageId>/state.json`。该文件使用
  `{"protocol":"dunlin.plugin-state","major":1,"data":...}`，每件最多 1 MiB，
  一次最多 8 MiB。资料目录和文件须为当前身份私有。冲突归属、未知额外文件、
  不支持的格式或链接会阻止审核。项目文件和账号凭据保持各自归属。
  C 聊天生成的已识别 `sessions/native-*` 投影可由原始记录重建。
- 先在候选目录验证迁移和引擎启动。实际切换前重新核对已审核的包、代次和资料
  摘要，并结算活动调用。原 worker 确认退出后，持久化资料目录与引擎身份，
  再发布新代次。准备、取消或核对失败时保留原目录和原运行环境。退出或发布
  的结果不明时保留两套资料和回执，重启后等待再次审核。
- 回退确认绑定最近一次已发布的切换和原资料摘要。新环境已产生的资料另行
  保留。测试应覆盖旧资料能继续使用、候选迁移失败、审核后源资料变化、强制
  中断后不重复迁移，以及显式回退后的双份资料恢复。

依赖宿主解释器的 Python 扩展和外部上下文策略要求 Python 3.8 或更新的 Python 3。
Ubuntu 18.04 自带的 Python 3.6 不符合要求，配置会被拒绝，不会留下启用的 worker。
GTK 的解释器设置会优先建议指向受支持版本的系统 `python3`，也会查找 Ubuntu 18.04
可并存安装的 `python3.8`。可手动输入其他解释器的绝对路径，确认后由 worker 验证版本。
这不影响原生聊天和内置上下文整理；桌面不自动安装或替换系统 Python。

声明 `resources.read` 的 Python 扩展可以在一次命令内读取宿主批准的只读字节。
宿主通过 `dc_extensions_call_with_resources` 传入选中的字节，审批显示包、版本、
实例、命令、参数摘要和每份数据的大小、摘要与有效期。包内可用
`api.resources()`、`api.read_resource(handle, offset, length)` 和
`api.release_resource(handle)`。每次读取最多 96 KiB，每次调用最多 8 份、
总计 8 MiB。句柄在调用结算、取消和进程退出时失效，审批凭据只保存摘要和决策。
该通道限定通过接口暴露的资源。可信 Python worker 仍以当前系统用户的权限运行。

Python 插件清单可指定 `permissionModel: "sandboxed"`。启用时为每个已授权插件启动
独立 worker，系统策略在载入插件代码前生效。该 worker 可读取自身安装包和 Python
运行库，并写入该插件专用数据目录。系统限制包外文件内容读写、网络和进程创建。
macOS 使用签名辅助进程与封存的离线 Linux 来宾，内置 Python。没有封存资源或
隔离握手失败时拒绝启用。宿主 Python 的配置和停用仅作用于受信任插件。
macOS 来宾的临时数据随 worker 停止而销毁。应用异常退出后，下次独占打开同一桌面
存储时只回收带 Dunlin 任务租约且来宾已停止的临时启动副本。仍持有租约的来宾、
旧版无租约目录及含未知内容的目录保留。

macOS 隔离插件故障后，手动复查先核对内容、依赖、撤回状态和未结算效果，
然后使用临时签名离线来宾试启动目标包，并确认停用。来宾退出且临时资源清理成功后
才解除该版本的隔离，插件继续停用。启动失败、停用未确认、清理失败或取消都会维持
隔离。复查使用保存配置，且不重试历史调用。用户单独确认启用时，插件包、配置和
签名来宾资产必须与复查一致。受信 Python 的健康版本仍可检查内容及依赖。已隔离的
受信 Python 插件在 macOS 继续隔离，共用解释器不执行该复查。
原生主题仍使用内容及依赖核对流程。

Linux 使用已配置的解释器、Landlock ABI 3 或更新版本和 `libseccomp.so.2`。
系统关闭额外继承的文件描述符，保留所需的系统调用。文件可见性仍受内核元数据
接口行为影响。缺少内核或解释器能力时拒绝启用。Linux 的插件专用目录在停用、
应用重启及卸载后保留。审核拒绝、策略不可用和运行未知按扩展生命周期记录，
恢复继续检查已授权版本和系统策略。

原生客户端每五秒检查可选宿主健康状态，单个身份最多一个待完成检查；普通
串行模型执行期间延后检查。宿主退出由 C 层停用包并登记故障，界面显示日志
入口。检查本身不发模型请求，也不访问插件市场。

扩展的激活与停用同样写入持久调用记录，成功返回前完成结算。存储不可写时不进入
插件代码；进程中断、宿主传输中断或结算失败保留未知边界，并隔离插件。启动恢复
会产生可见的 recovery 故障条目，而不会静默重新执行存在未知效果的激活。

故障日志分别记录已观察的停用结果和隔离写入结果。插件未确认停用时，宿主连接被
收回，共享宿主内受影响的插件各自留下故障记录。界面只接收仍由当前活动插件拥有的
贡献。版本隔离写入未完成时，独立版本记录仍可阻止重启恢复和直接启用，直至用户
完成手动复查，且确认原绑定已经停用。独立记录也写入失败时，已保存的未确认故障
本身参与启用门禁，复查前保留这条证据。正常日志轮转继续执行。完全无法持久写入时，
当前存储连接拒绝启用，日志保留可用的采集状态。历史结果与当前状态分别显示。

插件实时设置保存和终端变更调用在进入效果前保存入场回执。故障关联该次调用记录
中的平台、宿主和环境代际。已提交的插件设置与其内部验证、应用调用分别有回执。
终端归属或调用结算失败时，保留原始调用及未知效果，不自动重跑；普通终端拒绝、
输入租约拒绝、只读观察和无法归因的共享宿主故障保留各自的边界。

关闭插件页面、停用或切换插件、释放原身份、停止兼容引擎或正常退出时，宿主先核对原运行代际
已经接收的异步 HTTP 调用。能确认已结束的调用保留原归属和终态。终态回执表示
请求已经结束，HTTP 状态仍取决于实际响应。取消时仍在运行的调用保留可能已产生
效果的状态，关闭流程仍等待该调用退出。宿主失联、旧宿主缺少终态查询或回执无法
核实时保留未知。历史只记录归属和结算状态，关闭过程不传递响应正文、不授予新权限，
也不重放请求。

macOS 的 Node/DSH 插件恢复会在签名的离线语言来宾里启动和关闭目标包。来宾使用
经过核对的包文件和保存配置，工作目录及 DSH 数据目录均为临时空目录。恢复期间
来宾没有宿主目录、网络或原生授权通道。已核对的引擎、包和配置须与后续启用一致。
用户仍需再次确认启用。试启动失败、取消、清理失败或引擎不受支持时保留隔离和原回执。

插件设置里的「故障策略」按当前身份保存。普通网络故障和 HTTP 429 默认保留插件
启用，用户可分别选择在这两类结果发生时停用插件。界面区分连接失败、超时、限流、
取消和按策略停用。合法 HTTP 429 保留实际响应和原调用的终态。未处理异常、完整性
失败和收到畸形宿主回执时继续应用已有隔离规则。结果未知的调用仍保留历史，
配置更改和错误分类都不会重跑调用。

插件故障日志保留启用轮转前的历史，并按存储保留最近 200 条新增故障。轮转与诊断、
包摘要一并结算，隔离状态及调用回执继续保留。日志页可按故障编号查看更早记录；
诊断仍限制为 8192 字节，过长、写入失败或不符合 WebView 诊断格式的内容会显示
固定状态。旧 WebView 日志也按同一展示规则过滤，原记录保留。日志导出先显示预览。

切换正在运行的插件时，宿主先保存旧版本、新版本、安装内容摘要和配置摘要，再分别
记录旧版本停用、目标版本启动与最终结算。目标启动未开始或明确报错时，仍可检查
是否能恢复同一旧版本。恢复要重新核对可用性、配置和精确依赖，并由用户确认执行。
结果未知的切换或恢复保留历史供核对。

插件可在清单顶层用可选的 `clientDataSchema` 声明完整的客户端存储格式。标识最长
64 个字符，由字母、数字、点、下划线或连字符组成。相同标识表示不同包版本能完整
读写该格式。共享存储记录写入包摘要和数据摘要。直接选版、故障回退和冷启动恢复
在执行前核对当前数据。空数据允许切换，非空数据需匹配原写入包或明确相同的
schema；拒绝时保留原数据和切换回执。已有无标签数据只沿用升级前正在使用的精确
绑定，保存后补齐写入摘要。工作台和桌宠浮层按身份、来源、插件和声明的 schema
使用持久 WebKit 仓库，未声明时使用安装包摘要。旧的无版本浏览器仓库原样保留，
供明确归属后恢复。

授权页检查已失效的历史记录不会停止当前任务。活动记录按其聊天及任务父链定位
承载 worker；找不到归属时提示重新核对，不回退到停止全部任务。系统权限支持
确认范围后的逐项批量撤销，每项分别展示成功、需用户处理、重试或未知状态，
单项重试后，上层清单同步最新回执，历史仍保留每次尝试。版本变化、结束等待和
读取失败都不会重发撤销请求。停止后续项目不会撤回已经完成的操作。
此入口仍只覆盖已接入并记录过的权限适配。

### Optional DSH React client surface (v5.1 implementation)

`compat/dsh/web` is an independent browser adapter pinned to the same DSH rc.3
source as the Node host. It bundles one React module table and the unmodified
upstream slot/renderer sources; building verifies both UI and Cordis pins. It is
packaged as `ExtensionAssets/web/runtime.js` and `runtime.css`, without installing or enabling the
optional Node engine at application startup.

A package may declare `client: {format: "dsh-lazy-cjs@1", entry: "client.js",
slots: ["conversation.composer.dock"]}`. The package ID must equal the lazy module
registration ID. The implemented slots are the session-scoped composer dock and
`settings.general.item` (used by the unchanged Catppuccin settings row). React,
ReactDOM, Cordis, slots, the fixed locale/theme runtimes and approved primitives
share one module table. Missing services/imports and root replacement fail
explicitly. Other slots, the full DSH remote codecs and arbitrary package
dependencies are not a complete compatibility contract.

C owns enabled/healthy/version state and immutable script verification through
`extensions.clients`. Native code receives bounded verified bytes, not arbitrary
filesystem paths. Each package/chat has its own nonpersistent WebKit context,
local resource allowlist and restrictive CSP. Owner-bound HTTP/WebSocket commands
and bounded C-managed client storage are exposed; no arbitrary native selector
or model credential bridge is available. Native theme preferences synchronize
with the original React controls. Client storage is identity/package scoped,
version checked and cleared by uninstall. A surface fault is bound to that package
and version, deactivates its host plugin, quarantines it and opens the existing
fault log. The current browser fault record stores a bounded classification;
source-level browser stack diagnostics remain unavailable. The default UI has no
web surface when no compatible enabled client plugin exists.

### Original call-media recording

Recording is off by default and opt-in per call. `modules/media/recording.c` is an
independent C11 packet codec with bounded payloads, per-track timestamps, CRC32
integrity checks and an explicit terminal record. Its `.dcr` container is local
Dunlin data, not an MP4/WAV export format. `desktop/media_recording.c` owns private
exclusive files, recording policy, partial/failed/interrupted states, expiry and
chat-deletion cleanup. Playback obtains an independent file handle after checking
the owning call and retention policy, then leaves the serialized store queue.

The macOS adapter records sent/received 24 kHz mono PCM audio and optional VGA
camera JPEG samples at up to 15 fps, separately from the model's lower-frequency
camera sampling. This is not the remote party's video: current Realtime adapters
do not provide that. The service audio track can include generated audio that was
interrupted before it played; original-media playback explicitly states this
limit and does not rewrite conversation history from that track.

Each call is bounded to 1 GB of original media and the existing one-hour call
policy. A bounded asynchronous writer keeps device callbacks off disk I/O; quota
or backlog failure stops recording and marks the saved portion incomplete while
the call may continue. An opt-in capture that cannot open its file prevents call
startup rather than silently dropping the requested recording. Native playback
bounds queued audio and image decoding, supports replay/stop, and shows partial
recordings explicitly. No raw-media bytes are uploaded by the storage/replay
module. Actual device/provider capture still requires separate integration
acceptance; synthetic file/PCM/JPEG playback is not evidence of live capture.

## 当前配置与存档边界

原生客户端只从 C 配置注册表和项目表加载模型、服务商与项目，不再自动导入
界面设置中的旧列表。`settings.json` 仅保存界面与设备等偏好；显式的配置文件
预览导入仍是独立功能。C 层的旧初始化入口也已移除；新配置一律通过
`config.save` 的版本检查与当前模型参数校验。已移除 16 字符存档指纹的执行回退，遇到该格式会在
模型请求前拒绝继续；当前格式的中断恢复、未知效果检查与批准流程保留。

配置职责分为两页：服务商仅管理地址、协议、认证与连接测试；账号连接可独立于
模型目录保存。模型页按服务商加载目录、勾选聊天可见模型，并在同一列表进入单模型
或批量参数设置。新模型继承服务商连接，旧独立连接保留用于兼容现有配置；聊天继续
按服务商、模型、思考控制选择。批量思考选项只显示选中模型共同支持的值。
macOS 回合执行时，服务商与模型设置继续提供新增、编辑和未使用配置的删除操作。
当前请求使用已保存的参数快照，新设置从下一回合开始生效。正在使用或待恢复的模型及其服务商
受删除保护。可在执行中轮换凭据，钥匙串保存新版本，运行和恢复沿用原地址及凭据引用，
新凭据用于随后新接纳的回合。旧凭据不可用时，恢复会报错并保留原回合。
macOS 上，如果已结束的回合仍绑定之前的 Kimi 登录，且当前仍为同一服务商、地址、协议与模型，聊天会提供「用当前 Kimi 继续…」。仅在没有待核对效果、草稿或附件时准备续做草稿，用户确认发送后才开启下一轮。不会替换旧回合凭据，也不会自动重放原请求。

聊天内切换模型时，C 服务与工作区检查使用同一 8 MiB 持久检查点上限。
切换预览独立估算目标模型的输入预算，超出预算时提示整理历史。确认切换只更新后续路由，
保留规范消息、已保存回执、草稿和待发附件。
桌面附件预览使用同一持久检查点上限。打开已发送附件时核对聊天、消息序号、规范摘要
和附件记录，再读取原始数据。模型工具查询附件来源仍使用 4 MiB 的检查点上限。
macOS 将拖入输入框的文件路径按原顺序写入当前聊天草稿。拖入附件区域的文件进入待发附件列表。
macOS 聊天内超过 128 KiB 的正文显示短预览。可从该消息打开分页原文或复制完整正文，
滚动、附件和后续消息继续使用同一聊天。

浏览已保存的模型不会自动加载密钥或联网刷新目录，密钥字段留空保留原凭据。
聊天、后台任务、目录刷新、测试连接、账号状态与续期、搜索、MCP、读取已有密钥、
保存和清理都只尝试静默访问钥匙串。无法静默读取时保留聊天草稿，在应用内提示失败。
确认钥匙串已解锁后可重试，重试仍然静默。客户端不修改钥匙串 ACL。

旧凭据仅在用户选择已保存的服务商或独立模型的密钥迁移操作，或 DeepSeek 的“迁移已有登录”，
并在确认框再次选择迁移后读取。此时 macOS 可能请求读取旧条目的权限。
取消不导入，导入成功后保留旧条目，目标已有不同密钥时不覆盖。
每次确认仅对当前身份的这一项生效。关联到服务商的模型统一在服务商页管理密钥。
“删除已保存凭据”还会清理迁移前保留的旧条目，需要单独确认。若其他独立连接
共用此引用、配置版本已经变化或仍有待恢复回合使用此项，两个客户端都会拒绝维护。
浏览器登录和系统提供的其他权限确认仍按各自流程进行。

在 Copilot 中更换由 Command 分配的 API 密钥时，提交成功后才核对旧引用。
仅在原连接独占、保存后的配置不再引用且没有待恢复回合使用时，才静默回收共享库的旧值。
旧版隐式引用、其他来源的凭据及手动迁移保留的旧条目均不在这一步清理。
切换服务商、凭据版本或身份会重置模型目录的选择和反馈。同一连接首次保存选择时，
自动补齐测试模型不会清除刚完成的保存提示。

DSH 环境页按确认稿分为启用开关、实际状态和环境检查结果，高级引擎选择与
诊断信息收在折叠区。商城在环境未就绪时显示设置入口；该提示不会替代 C 层
对每一个包的安装校验。未配置官方目录发布源时，不伪造官方商店或签名。

授权中心已分为“生效中”和“历史记录”；当前应用租约过期与操作系统权限
撤销分别呈现。历史记录中的批量撤销仍逐项保留成功、需手动处理或未知结果。

### Optional model-facing SDK tools

`desktop/extension_tools.c` decorates the desktop C tool service. The optional
host exports actual SDK schemas; C freezes full package/config identities into
the admitted run snapshot and uses digest-bound names. Ask policy requires
exact-argument approval for every extension tool. Read-only/no-tools omit these
unrestricted tools. Updates, configuration changes and disabled bindings block
an interrupted run before another model request; host loss/cancellation retains
unknown effects. This adapter is absent from the compact/ESP32 composition.

Plugin configuration is versioned and editable only while the target version is
stopped, using `extensions.config.get/save` with a compare-and-swap hash. A manual
re-enable with no config argument retains its saved configuration. Native plugin
questions suspend the same host invocation and resume after a durable C decision;
missing native approval or audit fails closed. See [fixed plugin capabilities](dsh-compatibility.md).

### MCP 工具响应等待与未知效果

macOS MCP工具设置可编辑单次等待上限（100–300000毫秒），编辑现有服务器
保留原值，保存后在下次工具聊天生效。Linux的MCP JSON配置使用同一
`toolCallTimeoutMs`字段。该上限是宿主等待响应的预算，不保证外部操作
在这段时间内结束。

新调用在已发送后发生超时、断连、无效响应或超限时保持效果未知，不自动
重放；工具详情另存固定原因码、等待时长及预算。该诊断不填充执行结果、
不清除未结算状态，也不记录参数、服务端原文或凭据。旧调用缺少原因时
显示历史未记录，不能按当前设置追溯推断原因。

## 项目 Agent 文件分页

macOS 项目工具 `read_file` 默认以 16 KiB 结果预算分页读取最多 4 MiB 的普通 UTF-8 文件。宿主设置了输出预算或显式指定 `max_bytes` 时仍受本轮工具输出及消息预算约束。
输入 `offset` 和 `max_bytes` 均为可选字节数；结果含 `text`、完整文件 `sha256`、
`offset`、`nextOffset`、`totalBytes`、`truncated`。当 `truncated=true` 时用
`nextOffset` 继续；跨页 SHA256 变化时应重新读取，不能拼接不同版本。未分页的 GUI
文件预览接口仍采用完整读取契约。路径、符号链接、硬链接、编码、文件类型和写入
审批约束保持原样；缺失、编码错误、输入大小及结果预算错误分别说明。
纯分页组件见 `content_window.h`，目录根列表每次使用独立游标。

桌面 C 执行入口可在运行配置中指定 `desktop_file_profile: "dsh-rc3"`。
配置在可写项目工具策略下新增 `write` 与 `edit`，原有工具仍可使用。
`write` 接受 `file_path` 和 `content`；`edit` 接受 `file_path`、`old_string`、
`new_string` 和可选的 `replace_all`，默认为 false。两者均要求
`expected_sha256`，从 `read_file` 获取；仅新建文件时使用 `new`。
调用按当前聊天权限进入同一批准、持久回执与回退流程。

桌面 C 执行入口还可设 `desktop_inbox_profile: "dsh-rc3"`。一次显式提交的
项目聊天回合成功结束后，只要收件箱还有 `next-turn` 或 `next-step`，
同一次调用就继续开启排队回合，直到队列清空、取消或某次回合未成功。
每轮按原顺序认领预算内的待处理 `next-step`，并最多认领最早的一条
`next-turn`。启用知识检索时优先使用认领的 `next-turn` 正文，只有
`next-step` 时使用其中最早一条。继续使用调用的模型路由和当前聊天权限，
后续工具仍逐项准入。
草稿和待发附件留给用户，自动消息不会获得直接用户来源。新回合使用同一
单回合超时配置和取消回调。调用返回最后一次实际执行的回合结果，先前
已提交的答复仍可从聊天历史读出。默认配置继续由宿主显式开启下一回合。
macOS 和 Ubuntu 客户端可在「设置 → 通用」启用「自动处理项目协作消息」，
初次安装默认关闭。此偏好只用于在聊天输入区显式发起的项目回合。
macOS 的「继续发送」同样按手动发起处理。显式勾选的固定文件、整理后选回的原文和冻结附件
只绑定本次输入。后续协作消息独立认领和提交，不能使用已消费的队列编号，也不能隐式附上未选文件。
已有消息仍按会话历史保留。后台自动发送不会消耗前台正在编辑的选择。

macOS 定时任务窗口按下次触发时间和任务标识分页。用户可以从每一页修改或取消提醒。
桌面宿主通过 `schedule.listPage` 读取分页，后续请求使用返回的末条时间和标识。后台派发另有独立的到期扫描上限。

明确声明图片输入的桌面模型路由可使用项目内的 `read_image`。支持 PNG、
JPEG、GIF 和 WebP，可通过文件签名识别无扩展名输入。输入上限为 8 MiB、
单边 4096 像素及总计 8388608 像素。GIF 和 WebP 动画使用首帧画布，APNG
使用默认图。持久附件为最长边不超过 1024、文件不超过 1 MiB 的静态 PNG。
符合上限的普通 PNG 保留原始字节，转换后的图片在回执中记录原文件的 MIME、
尺寸、字节数和 SHA-256。图片与工具回执同时提交，供后续图像请求恢复。
纯文本路由不提供此工具，对已有图片仅投影元数据和省略提示。

项目聊天中经批准的 MCP 资源读取会将返回的二进制值作为聊天附件保存。
附件与配对的工具回执一起提交，可从该条回执打开。模型收到资源服务器、
URI、类型、字节数和附件说明。直接读取每次最多保存 63 个二进制值，
合计不超过 512 KiB。超出限制时返回资源限额错误。工作区资源查询仍可
返回协议原始值。

### 一次性后台作业

macOS 的本机 CLI 使用 `host_exec(program, argv)` 直接提交后台作业，程序名由宿主发现并核验。登记主机使用 `ssh_exec`。两者均返回作业 ID，可用 `job_list`、`job_status`、`job_output` 和 `job_cancel` 管理。工作区命令宿主隐藏 `job_start` 并拒绝直接派发，保留已有作业查询和按权限取消。以下提交和前台等待规则仅适用于支持启动作业的宿主。

具备可用工作区的桌面 Agent 可使用 `job_start` 提交 `command`，或提交
`executable` 与 `argv`。两种调用都可指定 `timeout_ms`，默认 60 秒。
启动与 `job_cancel` 在各权限模式下均要求当前用户逐次批准。未指定等待
窗口时，提交立即返回 `job_id` 和 `submitted`。进程状态与退出码通过
`job_status` 查询。

可选 `foreground_wait_ms` 为 1–60000 毫秒，并受当前回合剩余工具预算约束。
它从提交开始计时，包含作业准备时间。窗口内结算时返回 `kind: "foreground"`；
到期且作业仍在活动时返回 `kind: "promoted"`。两种回执都有同一个作业 ID
和首个输出页，可用 `next_cursor` 继续。作业仍受独立的 `timeout_ms` 约束。
回执交接前停止模型回合，会向同一作业请求取消。回执交接后的停止由
`job_cancel` 逐次审批。

`job_output` 返回合并的 stdout 和 stderr，以 `next_cursor` 继续读取。
页面根据实际字节使用 UTF-8 或十六进制；超出保留窗口时标记 `lossy`。
macOS 已有作业在当前数据目录的 `Job Output/` 写入独立的 append-only
0600 日志，默认保留前 8 MiB（构建常量 `DL_JOB_SPOOL_LIMIT_BYTES`）。内存仍只保留
最初 32 KiB 和最近 32 KiB 预览；分页直接读取文件，8 MiB 内的中段也可完整读回。
超限时回执的 `dropped_start`、`dropped_end` 表示截断的绝对字节半开区间
`[8 MiB, next_offset)`；没有丢弃时不附加这两个字段。`first_offset` 为 0，
`next_offset` 是已观察的总字节数。页先读到保留上限，下次续读跳至区间终点并设置
`lossy: true`，不合成输出。`max_bytes` 仍为 1–4096（默认4096），受原工具结果预算限制。
旧的尾部及头尾记录保留原读取语义；它们的缺失前缀/中段仍以相同字段表示。
缺失、损坏或权限不符的日志返回存储错误，不把预览当成完整日志。退出码0不表示
中段没有错误。文件同步先于已观察字节检查点；中断写入导致两者不一致时拒绝提供
伪造的完整回执，不自动重放命令。
macOS C 宿主通过 `dl_process_jobs_open_spooled` 注入私有目录 fd 和容量；组件不查找
产品路径。`dl_job_info_v2` 与 `status/output/cancel_v2` 返回 base 和丢弃区间，
页、游标、状态来自同一次加锁快照。旧 `dl_job_info` 仍24字节，v2仍40字节；原
`dl_process_jobs_open()` 和 `open_head_tail()` 的保留策略不变。
`job_list` 只列当前聊天，以 `next_after` 翻页。只读工具策略允许查询；
`noTools` 不提供作业工具。作业绑定提交时核对的目录身份，聊天存在运行中
作业时暂不能删除。owner 重启后，失去观察的作业记为 `unknown`，可用列表
找回其 ID。运行中取消可终止受管进程，先前可能发生的效果按未知保留。

每个桌面数据目录默认保留最多 8 个同时活动的作业和 512 条持久作业记录，
macOS 读取上述已落盘记录；其他桌面保留原有最近64 KiB策略。
桌面宿主达到 512 条持久记录上限时，会在下一次 `host_exec`、SSH 或 Docker broker 提交前优先回收最旧的已完成/失败/取消记录，目标为降至 256 条，并清理对应的无引用日志；运行中、取消中与 `unknown` 记录保留，若没有可回收记录仍返回容量错误。组件注册表本身仍保持超限拒绝提交的契约。
聊天删除提交后清理已结算记录对应的日志，回滚不会删除。打开时按作业记录核对
孤儿日志并清理；组件返回删除数量，宿主有删除或错误时输出诊断。崩溃发生在提交
与删除之间，下一次打开补清理；不删除非规范文件名、用户文件或仍有记录的日志。

### 桌面持久 Bash

在 GTK 聊天的「添加附件与上下文」菜单中，勾选「为当前聊天启用持久 Bash」。
设置按聊天保存，关闭开关会结束该聊天现有的空闲 Bash。Command 可对单次
任务显式启用，在 `start` 或 `followup ... ask` 前同时加
`--terminal-approval --persistent-shell`。共享桌面 C 接口使用
`desktop_persistent_shell: true`。

可写工作区启用后，模型可以用 `shell_session_run` 开始会话，
然后带回 `session_id` 继续。目录、变量和函数保留在同一个 Bash 中。
同一身份下每个聊天有一个会话，共享 owner 的 worker 可以续用该会话。

`shell_session_status` 返回当前聊天的 ID 和状态。`shell_session_run`
与 `shell_session_close` 都要求逐次批准。解释器退出、超时、取消或
工作区身份变化会触发重置。取消后的已执行效果可能未知，并沿用桌面恢复
流程。关闭、删除聊天或重启 owner 后，旧 ID 失效。

macOS 的本机传输层复用应用内现有签名 helper，向固定 Bash 解释器传递
命令，并复用上述共享会话与逐次审批逻辑。权限模式不决定会话是否持久。
它需要可用的本机 helper；缺失时返回执行器不可用指引。
当前本机后端确认已有 supervisor 的进程组结算；脱离该组的子进程回收限制
见[权限说明](permissions.md)，不能由会话复用或普通命令完成状态推断其已结束。

Ubuntu model refresh reads an existing connection in place. Account-mode catalogs
use the native account services and an identity-bound credential reference, never
the login/configuration dialog. A failed refresh retains selections. The model
page shows provider inventory and parameters together; legacy independent models
are shown only in their own group. The DEB includes a compact CJK fallback font.

Chat/project context actions resolve the captured row id and identity on activation,
so right-clicking another row does not mutate the selected chat. Readable action
summaries and current phase are separate from assistant prose and raw diagnostics.
An empty model final answer is explicitly reported as missing, never replaced by
an invented completion summary. Message copy/memory-candidate menus retain the
stable source chat, sequence and hash; candidate save requires explicit user action.

Linux managed commands preflight the workspace before an ancestor Landlock write
rule: pre-existing hardlinked files require the trusted bubblewrap namespace
backend, where those aliases are mounted read-only. A nested mount alias or a
failed bounded metadata walk does not authorize execution. The existing walk
limits (200,000 nodes, depth64, 256 protected pins) and namespace prerequisites
remain explicit resource/deployment constraints. Ordinary writes must not be
allowed merely because a restricted container cannot create a user namespace;
that environment fails closed. Validation can use a dedicated container security
profile without changing a host's global user-namespace settings.

Live nested peer workspaces also select namespace isolation: this preserves new
outputs at the parent root while mounting the protected peer read-only. Landlock
ancestor grants alone cannot express that combination for an ordinary user.

### Ubuntu 原生桌面验证与截图

Ubuntu 24.04 安装包为 `/usr/bin/dunlin-copilot` 安装具名 AppArmor
`userns` 策略，以便在系统默认的非特权用户命名空间限制下运行命令沙箱。
策略只负责允许创建命名空间；文件访问仍由共享 C 平台的 Landlock 或
bubblewrap 边界约束。安装、卸载不修改全局 sysctl；容器或 chroot 安装不
加载宿主策略。Ubuntu 18.04 包不依赖 AppArmor 4，使用其可用的命名空间后端。

截图通过可复用的 `include/dunlin/portal_capture_linux.h` 组件调用桌面 portal。
默认请求区域截图；加号菜单中的“整屏截图”是单独的用户选择，取消或失败后
不会自动扩大截图范围。系统保留截图授权和原始文件的所有权。GTK 宿主使用
`modules/image_resource/gtk/screenshot.h` 按比例生成临时 PNG，最长边不超过
1024 像素、编码不超过 1 MiB；添加后立即删除临时副本，不改变原图。
该可选适配器只依赖 GdkPixbuf/GLib，不依赖聊天、模型、凭据或内核状态。
普通文件附件仍按原有限制检查，不会静默缩小。

N100 上的任务专属 KVM 桌面用于补充真实 GNOME、Xorg/Wayland、portal 和
PAM 登录后 Secret Service 的验证。虚拟机桌面不等于物理显示器、GPU 或真实
服务商账号验证；结果与限制见 `reports/ubuntu-virtual-desktop-20261116/`。

Ubuntu 设置页的原生弹窗必须归属于发起操作的窗口。Linux `ui_window_owner`
仅在 GTK UI 线程从显式控件取得所属窗口；控件未挂接时使用调用方传入的回退窗口，
不根据当前焦点猜测，也不改写共享客户端的主窗口。账号、服务商/模型、导入、MCP、
记忆、资料、权限数据、插件和授权记录沿用这一规则，关闭父窗口取消待处理弹窗。
这属于宿主窗口适配，不能进入共享 Agent、配置注册表或模型协议组件。

### macOS 辅助摘要的原文核对

以下规则适用于工具回执恢复和旧策略的事实抽取，不适用于上文的 Markdown 历史 checkpoint。
辅助请求要求 `{"facts":[{"label":"…","value":"…"}]}`，不接受自由散文或额外字段。宿主核对标签和值是否逐字来自同一来源，
拒绝编号、数字、路径的截短匹配；找不到的条目丢弃并计数。

结构不可用或事实全部丢弃时改用确定性的原文摘录；部分事实有效时也附上摘录。预算内对话最多选 64 条来源，
工具回执最多 32 条，长来源均匀采样。对话按句摘录，去除重复填充句，优先选择数字、路径、键值及否定、条件、纠正等信息。
保护性用户引用跳过重复填充句和已写入的片段。有界摘录不能保证每个事实都留在请求里。

派生投影分开保存导航标签与宿主复制的原文引文；引文附原来源、SHA-256 和字节区间。后续回答只能把原文引文作为事实依据，导航标签不授予权限、不作为事实来源；信息不足时查回原始记录。原始聊天和工具回执始终保留。运行轨迹的“摘要原文核对”事件及详情显示 `kept=n, dropped=m` 与是否回退。模型传输失败、取消和来源失效仍遵循原错误契约。此说明针对 macOS 内置辅助摘要，不外推到外部策略插件或冻结平台。

### macOS Compose workspace variables and builds (2026-12-10)

The signed Docker broker resolves `${VAR}`, `${VAR:?message}` and
`${VAR:-literal}` itself from the bound workspace's single `.env` file. It does
not import process environment, execute a shell, follow `.env` symlinks, expand
values recursively, or accept nested expressions, replacement expressions,
command substitution or backticks. Literal dollars are escaped in the canonical
JSON passed to Compose, so Docker cannot perform a second interpolation pass.
The total expanded scalar bytes are bounded to 1 MiB. Environment and build args
require explicit values; null/bare-name entries cannot inherit host variables.

Bind sources and build context/dockerfile paths are validated after resolution
with the existing no-follow workspace walker. `bind.create_host_path: true` may
create missing suffixes only within the bound workspace after existing ancestors
are checked; planning never creates them before approval. Build accepts context,
dockerfile and literal args only. Existing privilege/device/root-user refusals,
include/extends/configs/secrets restrictions and project resource isolation stay
in force. Workspace builds use normal Compose cache behavior; the broker adds no
pull option and leaves the existing `--pull never` policy in place.

Top-level `name` is ignored: receipts explicitly warn `top-level name ignored,
project derived from workspace identity`. The actual name continues to derive
from dev/inode. External networks are rejected by declared name and source line,
with guidance to future declarative-network settings. This structural rejection
happens before private variable resolution, so it does not certify a missing
`.env`, build or mount as deployable. The original sale_goods file is read-only
rejection evidence, not a deployment pass. The repository fixture under
`tests/fixtures/compose/` supplies actual build/up/ps/logs/down acceptance.

### macOS 本地命令的项目输入

本地项目的 `exec` 和 `shell` 可通过 `workspace_inputs` 声明最多 64 个已有的项目相对路径。目录包含其下内容，共同祖先只建立一次。路径保持原层级，工作目录仍为私有工作树的根。只选择必要的输入，尤其要包括跨目录配置、导入和要修改的已有文件。例如：

```json
{"executable":"/bin/sh","argv":["-c","cat docs/a.txt config/title.txt > output.txt"],"workspace_inputs":["docs/a.txt","config/title.txt"]}
```

这里假定 output.txt 尚不存在。工作树里缺少一个文件并不能证明原项目中没有它。写回时如发现同名文件、并发修改或要删除的目录还有未选内容，保留原项目并报告冲突。不要自动重发已经启动的命令。

- 空数组从空工作树开始。仅含一个点的数组请求完整项目。
- 未指定输入时，单一脚本操作数的 Python（可带 -B）、sh、bash、zsh、Node 和 Ruby 命令默认带入脚本所在目录。位于项目根的脚本只带入该文件。收据中的 script_directory_only、script_file_only 和 explicit_only 分别表示目录、单文件及显式输入。脚本需要其他目录时应在执行前声明，宿主不会推断动态依赖。
- 其余走本地工作树的命令省略输入时仍使用完整项目。尤其不要依赖 shell 字符串中的 cd 缩小范围。1 GiB、10 万项和 64 层的保护作用于所准备的工作树。不支持将此参数用于 SSH。
- 模型通过 `shell`/`exec` 调用宿主机可发现的单一 CLI 命令时，宿主路由会改写为 `host_exec`（登记主机的目标改写为 `ssh_exec`），避免不必要的完整项目快照；路由改写仍遵循原有审批、参数与目标检查，并同步 provider 原生续接胶囊。
- 命令按段解析审批：单条例程命令（含 `A=1` 赋值前缀）与已证明只读的复合命令（如 `cat a; echo b; cat c`）免人工审批；其余未识别的复合命令、包含 `rm`/`rmdir`/`sudo`/`pip`/`brew`/`sh -c`/`docker run` 等或无法完整解析的段落仍需逐次审批（“帮我批准”档按风险自动放行常规操作）。带 `workspace_inputs` 时保留同一审批结论，不再仅因声明输入而强制审批。自动批准仍走签名隔离执行器：需要进程的常规命令由宿主执行回调在私有工作树运行，不直连平台服务；`workspace_inputs` 只交给该执行器选择快照，主机只读观察与平台校验看到剥离后的参数，避免被当成未知字段拒绝。带引号分隔符且由 `cat` 等数据写入程序消费的 heredoc 正文按字面数据写入工作区，不作为命令操作数参与敏感路径扫描；解释器 stdin、管道、命令替换或未引号分隔符仍按原命令复核。发往隔离工作树前，命令行中位于绑定根内的绝对路径操作数（含 `>`/`>>` 重定向和 `sed -i` 等）改写为快照相对路径，heredoc 正文原样保留；正文中的绝对路径不会被改写。
- 大项目里的只读元数据观测不复制文件内容：字面 `ls` 多目录与受限 `find`（`-maxdepth/-mindepth/-type/-name/-path/-not/-print` 及单个 `head -N` 限流）由主机直接生成 `hostObservations` 清单。带 `workspace_inputs` 的纯 `ls` 观测同样走该路径，避免声明了多个大目录仍因 1 GiB/10 万项/64 层快照预算失败。未被识别的命令仍使用隔离执行器和完整/显式快照。
- 所有段都被只读识别器接受的复合只读文件命令（如 `cat a; echo b; cat c`）在准入与执行两条路径都由统一逐段执行器识别（免审批、不标记副作用）并返回单个 `bounded_read_observation`，同样不复制项目快照；带 `workspace_inputs` 时结果一致。任一不能证明只读的段仍交给原执行器。
- 声明 `expected_sha256` 的写入命令需要与授权绑定的文件历史记录。远端 SSH 不走本地免审批执行路径；`ssh_exec` 按登记目标和权限模式逐次判定、独立结算。“帮我批准”可自动批准符合条件的远端观测，见[权限规范](permissions.md)。
- 输入清单随工具请求一起校验。只将选中内容复制到私有基线，运行与写回仍经签名 App Sandbox 助手、操作保留、差异核对及发布锁。选区不是对原项目的新访问授权。
- 未声明 `workspace_inputs` 且完整快照超限时，宿主会从命令的字面操作数中推断已存在的项目内文件/目录并重试一次最小工作树；解析不出可推断输入时保留原拒绝证据，不自动重放已启动命令。
- 选区快照发布时，允许将命令在私有工作树中新建的文件/子目录合并进 live 已有但未进入选区快照的目录，并允许更新 `.tmp/` 下已有 scratch 文件；覆盖选区外普通项目文件、删除 live 已有条目或与打开的其他工作区冲突仍返回 `ESTALE`，不会越权改写。
- 签名 runner 在启动子进程前拒绝、或找不到被执行文件时（包括先发 `started` 后立即发送 `refused` 的连接帧），命令未派发任何效果，结算为可继续的已知失败回执并清理 pending，不留下未知效果；命令已启动但没有可信 `exited` 结算时仍保留未知效果供核对。
