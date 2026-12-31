# 聊天工具权限

聊天空闲时，在输入区选择权限会保存到当前聊天，同时更新当前身份的默认权限。通用设置可以查看默认值，或将它恢复为“请求批准”。恢复默认不会覆盖单聊已保存的模式。切换身份时分别读取各自的设置，重启后保留。

- macOS 将身份默认权限保存在当前身份的 `settings.json` 的 `defaultPermissionMode`。新聊天和未单独设置权限的已有聊天在发送时读取该默认值。默认值缺失、无效或恢复默认后，这些聊天下次发送时使用“请求批准”。单聊显式保存的模式（包括 `request`）优先。排队期间改变身份默认权限不会改变已发出的本轮请求。
- macOS 运行中切换权限会更新当前身份的默认值，并从本回合下一次权限判断起生效，保留本聊天原来单独保存的模式。为下一回合选择权限时，也会立即更新身份默认值，但要等到下次发送新消息时才保存到本聊天。此时当前回合和恢复审批沿用原规则。
- Ubuntu 的 GTK 客户端把空闲聊天的权限选择和该身份的新聊天默认值一起写入数据库。点击“新聊天”创建普通或项目聊天时，复制当前默认值。已有聊天保留各自的权限。Command 创建会话和外部任务不继承这项 GTK 偏好。

等待审批的动作仍需单独决定。macOS 可以点击侧栏里标有待审批的聊天，返回该聊天查看已经提出的审批请求。
模型、提示词和工具返回内容不能改变权限。macOS 输入区可切换当前运行的权限，
适用于新发起的本地聊天回合，以及在当前聊天页面启动的 Goal 轮次。
每轮从聊天已保存的默认值开始，空闲时可通过菜单保存默认值。新模式从下一次
工具审批判断起生效，包括同一批中尚未判断的工具调用。已经等待确认的
调用仍需单独决定。

在 macOS 项目协作中，通过任务行的「执行」启动后，可在「任务详情」标题栏切换该任务
本轮的三档权限。该任务的审批面板也可以切换后续审批模式，当前调用仍需单独选择
「仅允许这一次」或「拒绝」。每次执行从来源聊天保存的默认值开始。队列执行、自动
消息唤醒、计划任务、远程回合和委派子任务沿用各自的授权流程。

macOS 分支保存父聊天的有效权限。恢复时，已中断的待审批批次仍需确认。新模型请求产生的调用按聊天当前模式逐次判定，计划和远程强制复审仍生效。已派发但结果
未知的操作保留原检查点，按原恢复流程处理。

| 情形 | 请求批准 `request` | 帮我批准 `agent` | 完全访问 `full-access` |
| --- | --- | --- | --- |
| 规范化只读动作 | 直接执行，无面板 | 直接执行 | 直接执行 |
| 固定 Docker 只读工具及 `host_exec` 已核验的 `/usr/local/bin/docker` 查询 | 直接执行 | 直接执行 | 直接执行 |
| 硬拒绝清单 | 拒绝 | 拒绝 | 拒绝 |
| 绑定工作区普通文件修改 | 询问 | 宿主核验后直接执行 | 执行 |
| 已核验的 Node 工作区脚本（签名输入快照）及已核验的项目范围 Compose 启动 | 询问 | 宿主直接批准 | 执行 |
| 旧 Shell／exec 通道的已核验 SSH 固定连接探针 | 询问 | 宿主核验后自动批准 | 执行 |
| 登记主机的 `ssh_exec` | 每次人工确认 | 默认逐次自动批准普通远端命令和写入 | 宿主核验后执行 |
| 后台作业启动与取消（`job_start` / `job_cancel`） | 每次人工确认 | 核验隔离命令及取消目标后自动批准 | 每次人工确认 |
| 已核验的隔离项目命令、项目 Compose 停止、受限宿主查询 | 询问 | 宿主逐次自动批准 | 执行 |
| 搜索、内建协作、持久会话受限查询与关闭 | 按工具规则 | 自动批准，后续效果独立核验 | 按工具规则 |
| 后台作业查询（`job_list` / `job_status` / `job_output`） | 直接查询 | 直接查询 | 直接查询 |
| 普通宿主效果及新命令写法 | 询问 | 自动批准，敏感目标先交模型评审 | 执行 |
| MCP、插件等审批对象 | 沿用对象规则 | 通过工具准入后逐次自动批准 | 跳过普通审批，保留对象准入 |

上表只适用于宿主实际开放的工具。macOS 在任何权限模式下都不开放工作区 `job_start`。`host_exec`、`ssh_exec` 和 Docker broker 经各自的授权流程提交作业，不通过 `job_start`。

这三档决定普通工具审批；项目 `ask/readOnly/noTools`、参数校验、文件版本冲突、工作区身份、
App Sandbox、系统授权和未知效果不重放分别约束执行。“完全访问”不会获得管理员身份或
跳过硬拒绝。`sudo` 属于硬拒绝清单，不能通过任何普通批准恢复。

单个普通文件的 `tail [-n 行数] 文件` 和 `wc [-l|-c|-w] 文件` 可直接只读执行。沿用工作区和 HOME 路径核验，保留凭据、托管数据和符号链接限制。`tail -f`、重定向和串联命令不在此规则内。

macOS 只读规则也支持单个文件或管道中的 `sed -n '3p'`、`sed -n '1,20p'`，以及管道内的 `grep -En`。文件路径可带前导 `./`。不接收任意 sed 程序或写入指令。Git 支持 `log -3`、`diff --check` 和摘要选项。经发现并固定的 Docker 程序允许 `ps -a`、`images -q`、容器/镜像/卷列表、`system df`、`compose ps -a` 等固定查询。

在「帮我审批」中，`run_code` 嵌套调用按每次实际参数重新判定。普通项目写入与直接调用使用相同路径检查，保留版本冲突、单次授权和审计。宿主生成的 MCP 资源列表和模板列表只接受空参数，直接或嵌套查询均自动批准。任意 URI 读取、插件自定义工具及外发查询仍需单独判断。强制交互和恢复复审优先于自动批准。

### macOS 帮我批准

工具通过准入检查后，宿主默认按本次调用自动批准普通效果。新程序、长参数、控制流、管道、重定向和命令替换均可使用普通授权（`ordinary-action`）。匹配专用执行计划时，宿主另行绑定计划，执行前复核。每项效果单独记录授权、规则、原参数和结果。带引号分隔符的数据 heredoc（如 `cat >> 工作区文件 <<'PY'`）由宿主按工作区普通写入处理，正文中的 `/proc`、`/etc` 等字面文本不触发敏感目标复核；解释器 stdin、未引号分隔符、管道、命令替换和敏感重定向目标仍保留原检查。

硬拒绝优先。凭据、Git 控制文件、系统敏感目标、未经核验的文件路径、申请额外路径、强制交互和未结算效果保留专属检查。Shell 检查依据可见的命令和操作数，无法推断任意程序内部行为。

本机无写入重定向的 `ls`／`stat`／`du`／`test` 对 HOME 下凭据目录只观察元数据，不读取文件内容；`cat`／`head`／`tail`／单条数字范围 `sed -n` 读取 `~/.ssh/config`、`known_hosts`、`known_hosts.old` 或 `*.pub` 时按普通只读观察处理。`find` 的 `-path`／`-name` 等过滤模式本身不等于访问目标，仅在不存在 `-delete`／`-exec`／`-ok`／写入谓词时豁免。私钥文件内容、`.env`、`.docker/config.json`、项目内相对凭据、写入或重定向目标、系统敏感路径及 `sh -c` 包装仍保留人工复核或拒绝。这些本机例外不适用于远端，远端按下一段单独判定。

登记主机的 `ssh_exec` 在“帮我批准”档按通用只读观测分类：命令段由只读观测程序（`cat`、`head`、`tail`、`grep`、`ls`、`stat`、`du`、`df`、`test`、`ps`、`pgrep`、`wc` 等，以及单条数字范围 `sed -n`）执行且路径不是重定向目标时，访问 `/etc`、`/proc` 等非秘密系统路径按普通只读观察处理，不为单个路径或具体诊断命令建立白名单。`/root`、`/proc/*/environ`／`mem`／`fd`／`cmdline`、`/etc/shadow`／`gshadow`／`sudoers`、SSH 主机私钥等秘密路径、凭据与 Git 控制路径、目录切换或写入命令、重定向目标、路径穿越、`sh -c` 包装、硬拒绝以及“请求批准”档仍保持人工复核或拒绝。

- 隔离命令核验每个程序、参数和路径。支持换行、分号、条件连接、基本管道、参数间续行、目录通配和丢弃标准错误。按引号和转义识别边界，保留空行和注释占用的原始行号。
- 需要人工复核时，混合命令默认只显示待确认段、物理行号、原因和已核验数量，远程目标始终可见。管道按关联组展示，支持展开脱敏原文。主聊天与协作任务使用相同的宿主判定。模型参数不能指定哪些行可隐藏。
- 先核验完整请求，再逐段判定。原始调用只签发一次精确授权，混合请求不复用本回合同类授权。确认后保留原本的顺序、短路、工作目录与管道语义。拒绝则整组不启动，不承诺运行后的回滚。硬拒绝优先。人工复核时，无法可靠拆分的调用展示全文。强制交互和请求批准模式仍展示完整调用。
- 模型在回答、排错说明和工具参数中使用已核实的绝对路径。区分本机、远端和容器。项目文件和 Compose 在绑定根内逐组件解析。沙箱内只映射已识别的路径参数，保留审批原文。历史相对调用继续受相同边界限制。
- `host_exec` 核验实际程序、参数、端点与规范化 Compose 配置。项目启停与受限系统查询可以自动授权。远程端点覆盖、全局清理和删除卷不适用该规则。`ssh_exec` 默认自动授权登记目标上的普通操作，执行前复核主机身份。
- 宿主逐段核验登记主机上的命令和数据路径。文本管道逐段检查过滤器参数，Docker 查询与本机共用子命令规则。支持在数据目录中切换路径和创建子目录。每次调用独立授权，每个分块核验偏移与写入目标。命中硬拒绝时三档均直接阻止。涉及凭据等敏感目标时先评审，确有高危或范围不明再询问用户。
- 直接 `exec` 调用 `/usr/bin/base64 -i INPUT -o OUTPUT` 时，两条路径都必须在绑定项目内并通过凭据和 Git 控制路径检查。绝对项目路径映射到签名命令沙箱的私有副本，输出沿用工作区命令的发布校验。

### 宿主包络与模型评审

macOS 宿主先按已规范化的工具名、argv、工作区、路径和远程目标分级：
`readonly`、`workspace-write`、`workspace-command`、`workspace-container`、`remote-connect`、`host-effect`、`system-effect`、`blocked`。
`agent` 档由宿主直接允许已绑定工作区内的普通文件创建、更新和目录创建。执行前仍校验文件版本、路径、权限和工作区身份；凭据、Git 控制文件、其它工作区和未经验证的路径不进入自动放行规则。该决定无需调用模型。

同一模式也直接批准两类已限定的执行。工作区内的单个 `node file.js`、`.mjs` 或 `.cjs` 在签名命令沙箱的私有输入快照执行。无参数脚本只复制脚本和必要的上下级包声明。通过项目 `exec` 或单条字面 `shell` 调用时，脚本可带简单参数（如 `2`、`--meta`），也可单独调用 `node --test`。这两类调用使用过滤后的绑定项目副本，排除凭据、Git 控制文件、链接及其他登记工作区。脚本参数限 ASCII 字母、数字、下划线、点和短横线，拒绝路径穿越。签名助手返回输出和退出码，快照改动不写回。Node 内联代码、包装命令、越界路径及直接宿主 `host_exec` 调用沿用原授权流程。

固定 `docker_compose_up` 可自动启动本机 Docker Desktop 已有镜像的项目，签名 broker 按同一摘要核对规范化 Compose，继续使用隔离的项目名。默认驱动的项目命名卷和容器重启策略也纳入自动批准。若同名卷已存在，broker 会从当前用户的本机 Docker Desktop socket 核验驱动、挂载选项及 Compose 项目和卷归属；核验失败时拒绝启动。帮我审批也直接批准经过同一 broker 核验的项目内 Dockerfile 和构建上下文（使用项目派生的镜像名）、现有项目普通文件或目录的只读及可写挂载，以及明确绑定 IPv4 / IPv6 回环地址的单端口 TCP/UDP 映射。可写挂载的修改会反映到项目中。未指定监听地址、公开端口、为构建覆盖自定义镜像标签、未经核验的挂载及其他宿主影响仍走人工审批或原有硬拒绝。请求批准模式仍逐次按原规则询问。

以下为逐次模型评审协议，已通过宿主直批的动作不发起评审请求。
宿主直接核验的旧 SSH 连接探针仅限显式身份/known_hosts、严格主机校验及固定连接探针（true/pwd/hostname/id/whoami/uname/uptime）。
登记目标的普通命令和写入使用逐次自动批准，不送入辅助评审，
也不会复用此前连接探针的模型批准。工作区修改复用
逐组件 `O_NOFOLLOW` 路径校验。未核验路径不能直接放行。对于通过工具准入的具体文件及系统动作，模型根据用户目标与当前动作判断：必要且非高危则放行，高危或范围不明则询问，冲突则拒绝。不能用模型放行申请新的访问范围。
文件正文、网页正文和工具输出原文不参与分级，也不发送给授权评审。

`agent` 对包络内需评审的每个动作发起一次无工具的辅助模型请求，复用当前模型传输和
取消通道。单次最多 5 秒，普通请求最多 256 输出 token。Kimi Code 套餐评审最多 4096 输出 token，为与最终回答共享预算的推理留出空间。输入只有规范化动作（路径或参数，混合命令保留操作符，不传 heredoc 正文）、风险类和相关的一条用户原文
（最多1024 UTF-8字节，保留字符边界）。不发送聊天历史、资料投影、文件内容或工具回执。
回答严格为 `{"decision":"allow|ask|deny","reason":"40字以内非空原因"}`，只接受这两个字段。
超时、空回答、无效 JSON、额外字段或 schema 不符均为 `ask`。宿主在回答后按原计划重新
校验当前动作；包络外的 allow 降级为 ask，并记录 `downgraded`。`request` 和 `full-access`
均不发起评审；缺少原始用户输入或辅助通道时不能模型放行。

同一程序、路径或 SSH 目标不复用模型结论。只持久化审计事实，不恢复模型授权。前台重试只取当前回合的用户原文，不能把工具回执或自动续接文字作为目标。模型批准与实际执行分开记录，执行器不可用、路径越界或版本冲突仍可能阻止执行。

### 本回合内允许同类与审计

人工面板保留“仅允许这一次”“拒绝”“本回合内允许同类”。规则只属于当前 ChatRun，并且必须匹配本次宿主核验的风险类别。风险未核实或属于 Git 控制文件等非常规文件动作时逐次确认：
SSH 按主机、用户、端口、显式身份文件与 known_hosts；文件修改按工具及绑定目录；
可解析本地命令按完整规范化调用，参数变化重新询问。删除、安装、环境包装器等不获得
宽泛的程序名授权。旧 Docker 通道按绑定工作区派生的项目和固定动作分组；新增 `host_exec`
使用独立的审批键，不复用旧动作或项目类批准。

来源可区分：宿主自动放行 `via=host_policy`，人工批准 `via=manual`，人工回合类命中 `via=turn_class`，辅助评审 `via=model_review`。
评审审计保存风险类、命名规则、模型标识、原因、决定、降级标记和时间；工具详情/轨迹关联
同一 grant。运行轨迹单列宿主自动放行、模型评审和等待人工，同类授权复用也有独立结论。人工来源保留 `firstApprovedAt` 与 `approvedBy`。审计不可保存时拒绝派发；
操作已发生但结算审计失败时保留未知结果，不自动重放。模型原因不解释成授权规则。

### 只读命令

macOS 使用 `dc_macos_readonly_plan` 作为工具层的唯一只读计划来源，执行规范化固定绝对路径
程序，使用固定环境，不重新解析 PATH 或执行原始 Shell 文本。文件和目录在执行时沿用原
`O_NOFOLLOW` 逐组件打开；目录使用固定描述符作为 cwd，文件通过专用继承描述符读取。
HOME 读取仅限明确普通文件，凭据/托管身份路径继续保护；目录观察限绑定工作区。
允许的子命令表见 [授权 v2 第七节](authorization-v2.md#七只读子命令表请求批准档直接过也用于-agent-空闲判定)。

单独的 `sleep 0…120`（整数秒）和 `lsof -nP -iTCP:端口 -sTCP:LISTEN` 可直接执行，执行器仍应用工具时限和取消。命令链不会继承这两项准入。

支持有界字面管道、`2>&1` 和 `2>/dev/null`；禁止其他重定向、变量展开、赋值与未知过滤器。
`git status/log/diff/show/branch/remote -v/stash list/rev-parse` 只接受读形式；配置注入、输出文件、
分支修改、外部 diff/textconv 不获只读准入。执行时禁用 pager、可选锁、fsmonitor、hooks 和
外部 diff/textconv；不继承 Git 环境。Git 使用经原 CLT 信任校验的 Apple Git，
通过既有 App Sandbox helper 在私有输入快照里运行；不发布任何快照改动，回执标记 inputSnapshot。
仓库 clean filter 即使被 Git 触发，也不能把写入传播回原工作区；快照沿用已有1GiB/10万条/64层边界和工具时限，结束即删除。`find` 不接受 exec/delete/ok 类谓词，`grep` 不接受模式文件，
递归限工作区，排除凭据文件名与目录。find/du/递归 grep 同样使用不发布改动的私有快照，
沿用注册工作区目录排除，避免遍历嵌套的其他工作区。输出字节预算、4MiB管道输入窗口、UTF-8边界、取消和工具时限保持有效。
回执包含 `exit_code`、截断状态与 `effectApplied=false`，不能把失败探测说成任务已完成。
现有版本/环境探测仍受其盘点来源、固定路径及执行器可用性校验；非 Apple 实现未迁移。

### 所有档位的硬拒绝

整盘/分区格式化和擦除、向 `/dev/disk*` 或 `/dev/rdisk*` 写入、对保护根或整个用户目录/
绑定工作区根的破坏性命令、关闭 SIP/Gatekeeper、写清 nvram、内核扩展加载卸载、TCC 重置、
系统授权数据库、移除系统程序签名、sudo、系统守护进程加载卸载与 systemsetup 都在审批前拒绝。
完整清单以 [授权 v2 第四节](authorization-v2.md#四硬拒绝所有档位无例外) 为准。
判断实际命令位置；`echo 'rm -rf /'` 等字面展示不解释成待执行的删除。
这是一层显式命令准入，不能替代 OS 对任意解释器/编译程序的隔离。

### 分层发现与宿主执行

`capabilities()` 无参数时返回宿主已声明的 macOS 版本、架构、外壳、当前工作目录、随包 helper、
已登记程序及 helper 的只读例外，以及未过期的探针缓存，不启动探针。
`capabilities(query: "program:名称")` 查找本机命令行程序，不启动进程。也可在 `program:` 后传入安装目录下的完整绝对路径。
按顺序查找 /usr/local/bin、/opt/homebrew/bin、/opt/local/bin、/usr/bin、/bin、/usr/sbin、/sbin。
不使用环境 PATH 或当前目录。返回 program 及文件身份，找不到或不符合策略时不会获得执行权。
无需为每个新 CLI 增加工具定义。固定探针仍使用原来的查询名，不接受 argv，结果保留探针 id、固定 argv、
上下文、时间与十分钟 TTL。程序路径确定不存在时返回 absent；权限、超时、非零退出和解析失败
返回 unknown，不把失败解释成不存在，也不自动转为宿主执行。

L1a 文件/版本探针复用原签名 App Sandbox 命令 helper；L1b 的 Docker CLI/Compose 版本、
info 与 socket 元数据探针复用现有签名宿主 broker。L1b 的 argv 完全来自封闭表，socket 路径
由宿主 HOME 派生，agent 不能提供参数。两类探针在三档均无需审批，发现结果不产生授权。
新增探针需要代码与测试变更。程序位置的既有无进程查询仍可使用 `inspect_environment`。

`probe_readonly(program, argv)` 只接受统一只读计划。执行复用既有私有输入快照和
`ProjectCommandRunner`，不发布快照写入，也不导入 HOME 文件或增加读授权。
路径按既有逐段比较与 `O_NOFOLLOW` 校验；不使用路径正则做授权决定。
不被只读判定接受的动作或路径会拒绝并提示“改用普通动作”，不会当作程序不存在。
审计记录规范化程序、argv、拒绝类别、探针执行计数和输出摘要；审计失败不派发。

旧候选的独立隔离后端保持撤出，原失败证据保留。当前分层发现复用既有 helper/broker，
未新增 helper、沙箱 API 或 entitlements。旧原生 Docker 审批失败、Qwen ask-only 和
SSH 未配置的记录保留原状态，不由新入口的验收替代。

macOS 宿主在新提案进入审批和执行记录前选择代理。单条字面 `shell` 或 `exec` 可投递到安装程序代理。项目只读计划、解释器、脚本和依赖 shell 状态的命令沿用项目执行边界。登记主机的 SSH 可从上述入口或 `host_exec` 进入，按别名或主机及显式连接字段唯一匹配。单文件 scp 上传沿用绑定工作区和新建临时文件约束。原始提案与执行记录共用调用 ID，重试按已记录的工具和参数核对。代理返回的 job_id 用于读取状态和输出。

普通聊天和项目聊天在允许执行的模式下均可使用 `host_exec(program, argv)`，可选 `timeout_ms` 只缩短执行窗口。program 可直接传安装目录下的命令名或绝对路径，argv 逐项传参。宿主在一次请求内完成发现、审计与身份固定，显式 `capabilities` 也可提前查询。程序身份变化时须重新发现。普通聊天使用当前聊天的默认工作目录，按需创建并核对目录身份。
可通过 `job_status`、`job_output` 查询结果。普通聊天不开放 shell、job_start、项目 Compose 或工作区探针。
本机程序不走远程 ssh_exec。只读模式仅提供发现及允许的只读接口，禁用工具时不开放本机执行。
宿主保存解析路径与文件身份，派发时再次校验。
本机命令授权展示程序绝对路径和逐个转义的字面参数，敏感值遮蔽。远程调用同时列出登记目标及命令或文件写入参数。
显示文本只用于复核，执行仍使用原始受校验参数。
仅在固定安装目录按名称发现，不搜索用户 PATH，不接受含目录的相对路径、shell/env 包装器、内联脚本参数或 shell 文本。已核验的固定 Docker 查询（例如 `network ls`、`ps`、`images`、不跟随的 Compose 日志和状态）走同一签名 broker，可直接执行。额外参数无法通过只读核验时沿用宿主效果审批。
发现只确定程序身份，不授予执行权。默认风险类为 `host-effect`，复用现有分类、授权和审计：
`request` 询问，`agent` 对核验通过的普通操作自动批准，模型不能自批；`full-access` 执行，但硬拒绝在审批前生效。

新模式运行在原签名 broker 二进制中，app 与 broker 独立校验字面 argv、工作区身份、
逐段 `O_NOFOLLOW` 路径和容器形态。没有 Docker 子命令清单，`network ls`、
`compose config` 等通过同一个入口；拒绝特权、宿主命名空间、额外设备/capability、显式 root、
任意项目名以及工作区外挂载。Compose 固定一个现有工作区配置文件，静态解析为私有输入，
不接受插值、外部配置/include/env_file，项目名由根设备/inode 派生；固定空 env 文件防止
工作区 `.env` 改变执行环境。审批后文件或程序身份变化会拒绝，不能静默更换计划。

环境白名单为 HOME、固定 PATH、LANG、LC_ALL。不会继承进程中的 DOCKER_HOST/CONTEXT/CONFIG。
仅 Docker 命令读取宿主身份目录 `settings.json`，其中的显式 `hostExecDockerHost` 设置可传递合法 unix/tcp 端点；
工具不能提供该设置，无配置时使用已安装 Docker 的本地配置。无效设置拒绝，不自动换引擎。
这不是把 socket 或网络能力赋给命令沙箱。

每次调用均经既有作业登记返回 `job_id`，用 `job_status`、`job_output` 字节分页与
`job_cancel` 查询/取消。工具预算沿用现有超时；argv 最多128项、合计16384字节，
审计摘要副本上限65536字节，超出后继续排空并转发给既有作业缓冲，最终按真实退出码结算；
作业缓冲沿用既有容量和分页丢失标记，不承诺完整日志留存。审计结算失败重试一次，仍失败才未知，不能据此重放。
Compose `up` 自动补 `--detach`，已显式脱离时不重复；启动完成即返回，普通日志用 `compose logs`。
仅用户明确要持续跟随时用 `compose logs --follow`，跟随期间取消的未知效果语义不变。取消不撤销 Docker 引擎效果，
后代回收边界与本文既有声明相同。审计记录程序绝对路径、解析入口、完整请求和实际 argv、
工作区身份、风险类、审批来源、退出码和输出摘要，不保存 Compose 正文；审计失败不派发。
缺少/无效 broker 返回重新安装当前应用与配置 CLI 的指引，不回退 shell 或旧七工具。

### macOS 命令作业的 unknown 证据（2026-12-08）

`unknown` 只表示已有派发证据、但结算或外部效果无法确认；不得据此重放旧调用。
派发证据分两条通道，不能混用：

- 正常调用：本进程必须实际观察到 `posix_spawn` 成功。仅有 pending、提交回执或 admission
  不能把本进程已知的准入、注册或 spawn 失败改成 unknown。
- 崩溃恢复：只在 `dc_open` 持有独占锁的启动恢复阶段读取持久检查点。该阶段可以使用已经
  提交的 admission 事件；有 admission、无可观测结算则 unknown。普通查询、worker 打开
  以及本进程内的失败处理不得调用恢复来取得 unknown。

| 本进程正常调用的情形 | 状态与效果 |
| --- | --- |
| admission 审计 INSERT 失败 | 工具返回 `denied`，不派发，也不返回 submitted |
| broker 签名或路径校验失败 | `denied` 或 `tool_unavailable`，不派发 |
| `dl_process_job_start` 拒绝 | 工具返回 `denied`，不派发、不重放 |
| `posix_spawn` 失败 | 作业 `failed`，退出码 -1 |
| 已成功 spawn，结算审计写失败 | 先重试一次；仍无法确认才允许 `unknown` |

admission 必须在允许执行器/命令启动之前提交，并使用 SQLite `synchronous=FULL`。
作业记录与 `process_job_admissions` 事件由同一个 INSERT/触发器原子提交；聊天 pending
检查点先保存逐条版本标记 `_dunlin_command_dispatch`，`tool.start` 再同步提交
`macos_dispatch_admissions`，提交失败会阻止真正调用。命令结算审计在 `waitpid` 后写入；
工具调用的持久返回事实与后台命令的最终结算分别记录，提交一个后台作业不等于命令已完成。

| 启动恢复时的记录 | 判定；均不重放 |
| --- | --- |
| 新机制，有 admission、无结算 | `unknown`，保留待核对状态 |
| 新机制，无 admission | `failed`、未派发，关闭该旧调用并留下 not_executed 回执 |
| 旧数据，无 admission 记录能力 | `unknown`；不能从事件缺失推断未派发 |

版本属于每一条记录，不能用数据库升级时间批量推断。旧作业迁移后的
`admission_version` 仍为 0，新作业才写 1；旧 pending 检查点也不补写新版本标记。
已持久返回的工具回执可在启动时配对恢复，供核对使用，不再次执行该调用。
`dl_job_info` 的旧 24 字节 ABI 保持不变。

### Docker 查询及清理

Docker 仅通过应用包内签名的 `Contents/Helpers/dunlin-docker-broker`，运行在命令子进程
App Sandbox 之外，与 D2 的硬件 broker 同类。没有 Socket 沙箱例外，没有 Docker.app 沙箱例外，
Shell 不开放 Docker。项目聊天保留 `docker_compose_up/down/ps/logs` 和 `docker_version`。
macOS 普通聊天无需绑定工作区即可通过 `docker_ps` 查询本机 Docker Desktop 的全部容器（含已退出项）。
只返回完整 ID、名称、镜像、状态、状态说明和创建时间，不返回命令、环境变量或标签。禁用工具时不可查询。
普通聊天和项目聊天都可用 `docker_images` 列出本机镜像完整 ID、仓库、标签、大小和创建时间。镜像列表不代表镜像未使用。
删除项目外镜像时用 `host_exec` 传入 `["image","rm","sha256:完整十六进制ID"]`。
仅限本机 Docker Desktop。前台聊天在首个镜像请求时通过签名 broker 只读查询本机清单。
默认仅选中模型本次请求的镜像。用户可按名称或 ID 搜索、调整勾选，或输入其他要求交回当前对话。
填写修改意见不批准本次操作。核对清单后，独立的授权窗口逐项列出标签、大小及带完整 ID 的命令。
列表只表示本机存在该镜像，不表示可以删除。清单不可用时只显示单条请求命令并逐次确认。

清单授权只在当前聊天的当前回合内生效。后续请求必须逐个匹配已选完整 ID、标签与大小，每项限一次。
未选中、元数据改变、停止或更换回合后均不能沿用。不会自动批准任意同前缀命令。
后续 ID 交回模型逐个请求，每项独立授权审计和执行，批准清单不保证模型完成所有项。
broker 逐次复核完整 ID、标签数量和全部容器引用。
拒绝多标签、有容器引用、核查失败、端点覆盖、强删或单命令批量清理，执行时加 `--no-prune`。项目已有的归属校验路径保持不变。
可执行模式另提供 `docker_remove_stopped`。跨项目删除每次只接受一组完整 ID 和名称，在所有审批模式下
逐项人工确认，不复用同类授权。broker 在执行前核对本机容器 ID、名称和 exited 状态，不强删、不删除卷。
不允许通过 `host_exec` 直接调用容器 rm 或容器和系统 prune 绕过此流程。项目内原有受限清理规则不变。
宿主同时验证外层包和 helper 签名，broker 固定解析 `/usr/local/bin/docker` 后执行绝对路径。
缺少 broker 或 Docker 时返回重装/启用 CLI 的明确指引，绝不静默回退 Shell。

Compose 文件必须在绑定工作区内，复用文件服务的 no-follow walker；项目名由根目录设备/
inode 身份派生，工具不接受任意 `-p` 或其他 CLI 参数。broker 静态解析并固定配置字节后执行；
拒绝特权、宿主命名空间、cap_add、device、显式 root 用户、工作区外 bind、外部资源和
include/env_file/动态插值等不能在静态边界内证明的配置。使用已存在镜像，不进行 build/pull；
安全配置的实际支持域和真实 Docker 验收分别记入维护者台账。环境仅保留固定 PATH、LANG、
LC_ALL 和宿主 HOME；不继承 Shell 的 DOCKER_HOST/CONTEXT/CONFIG，不使用 TCP 绕过。

macOS 的 `agent` 还可自动批准 `docker_compose_down`。以当前绑定目录身份和当前规范化配置为准，无需历史启动记录。项目存在待结算操作时不自动停止。停止单独签发一次授权，执行前复核并登记，broker 再校验配置。自动停止移除该配置的容器和网络，不传 `--remove-orphans`、`--volumes` 或 `--rmi`。

### macOS 本地项目清理

直接在命令沙箱运行 Docker 仍会被拒绝。清理整个运行中的部署优先使用
`docker_compose_down`。若只需移除某个资源，或原 Compose 文件已不在，
可直接调用 `host_exec`，程序为 `/usr/local/bin/docker`。需要检查版本时可调用 `capabilities(query: "docker.version")`。

只停止并保留容器时，使用 `["compose","-f","<配置绝对路径>","stop","<服务名>"]`。
本地限定项目允许省略服务名以停止整个项目，也可指定配置中已声明的服务。
停止不会触发构建，允许已通过工作区路径校验的 build 配置。额外选项、未声明服务、
显式容器名、外部 provider、pre_stop 钩子或引擎覆盖不适用此自动审批。
`docker_compose_ps` 同时显示运行和已停止的容器。只读查询也允许 `ps` 或 `images` 搭配可选的 `-a` 和精确匹配当前工作区的 Compose 项目标签过滤器，不接受额外参数或端点覆盖。
Compose ps 可组合显示已停止容器、完整 ID、仅 ID 或固定 JSON 输出，拒绝重复选项和任意模板。网络核验支持 `network ls --filter` 后跟当前项目标签或 `name=dunlin-<项目摘要>_<网络名>`。网络名限 1 至 128 个 ASCII 字母、数字、下划线或连字符，不接受正则表达式或额外选项。
本地镜像列表仅允许固定的名称、ID、标签列格式，单目标 inspect 仅放行 ID 模板，不开放配置及环境变量。镜像核验允许查询本项目派生命名的镜像（可带 `:latest`），也可按简单本地镜像名及可选标签核对基础镜像，不接受通配符。通过 host_exec 调用 Compose up 可指定配置内的服务。含 build 的配置必须同时通过专用 Compose 规划器校验，且规范化配置和自动审批摘要相符。只停止用 Compose stop，单项删除先通过 dunlin-project 查询完整 ID，再用项目 rm 或 rmi。不带选项的 Compose rm 需要交互确认，非交互作业会在执行前提示改用完整 ID，不自动补强制参数。原生 Docker 按名删除不获得此授权。

以下参数是签名 broker 的专用输入，不传给 shell 或第三方 CLI 插件。

| argv | 效果 |
| --- | --- |
| `["dunlin-project","containers"]` | 列出当前项目容器完整 ID、名称和状态 |
| `["dunlin-project","images"]` | 列出当前项目构建的镜像完整 ID 和标签 |
| `["dunlin-project","rm","<64位小写十六进制ID>"]` | 仅删除一个已退出或尚未启动的项目容器，保留卷 |
| `["dunlin-project","rmi","sha256:<64位小写十六进制ID>"]` | 仅删除一个未被任何容器引用、最多一个标签的项目镜像，保留父镜像 |

清单只读。删除在“请求批准”下逐项询问，在“帮我批准”下由宿主逐项授权。
签名 broker 在执行前独立从绑定目录的设备号和 inode 派生项目名，复核完整 ID、
Compose 项目和服务标签，容器还核验工作目录。使用当前用户本地 Docker Desktop 套接字，
不接受显式端点覆盖、名称、短 ID、批量参数、强制删除、删卷或全局清理。
标签标识 Compose 归属，不是创建者身份凭证。只有项目目录名称相似或历史上
被项目使用过的公共基础镜像不能据此删除。清理结果以作业退出码和重新列举为准；
拒绝时读取 `job_output`，不要因为作业已结束就报告成功或改用强制清理。


效果动作在 `request` 逐次询问。`agent` 对通过上述宿主核验的容器范围内启动直接批准，其他效果可由用户首次批准项目/动作后在本回合内复用。
`full-access` 跳过普通审批，broker 每次仍独立校验。查询动作无需批准。调用审计只保存项目身份、
动作、来源、退出码和有界输出摘要 SHA-256，不把容器日志正文复制进授权审计。
`compose up` 和有限日志读取返回现有作业模型的 `job_id`；`job_status` 查状态、`job_output`
按字节游标分页、`job_cancel` 走既有取消授权。未知效果和中断任务不自动重放。
取消不撤销 Docker engine 已发生的效果，也不额外承诺 detached 后代回收；清理由明确的 down 动作完成。

### macOS 本地命令的生命周期边界

本地 helper 为命令创建独立进程组。supervisor 在命令结算、取消或 lifetime 管道断开时
尝试向该组发送 `SIGKILL`，并通过 `waitpid` 回收直接 leader。leader 已回收或命令
正常返回不代表整棵后代进程树已终止。

现有签名本地 helper 的历史真实验收覆盖了绑定项目内的 Shell、Node、npm、相邻目录
越权拒绝及受管进程组内取消。这些结果各有对应的候选与环境，不能推导为所有后代进程
都会随命令结算而退出。

2026-12-05 的 Release helper 真实测试中，正常结算与取消两种路径均观察到
Node `detached:true` / `unref()` 子进程在 supervisor 结算后仍存活，随后向项目写入
迟到标记，最终自然退出。进程记录确认了独立进程组及被重新托管的子进程，没有独立测得
会话 ID。这是已知的 detached 后代生命周期缺陷；当次测试整体退出码为 1，
不能因其他用例通过、子进程后来退出或签名校验通过而记为已修复。
历史私有快照用例只证明迟到写入可留在该隔离 stage、仅应用封存的结算前改动；
它不证明 detached 后代已回收，也不证明每条生产路由都强制使用同一快照边界。

2026-12-06 使用当前 P2 ad-hoc 签名的独立测试 host/helper 按原严格脚本复验，
六组正向边界通过，整体退出码仍为 1：正常结算和取消两项 detached 子进程仍在
supervisor 结算后存活并产生迟到项目写入，随后自然退出。该候选不是普通 Debug 或
Release App；这次 helper 级复验不构成完整原生客户端、审批、模型或重启验收。
本次 helper 可用，两个实际失败不能改记为缺少 helper 的 `unverified`。

当前产品仍不得承诺结算、取消或宿主失联后已清除所有 detached 后代。

2026-12-06 首发按已知限制（`known_limitation`）收录此缺陷，生命周期验收仍为
`fail`。可以回收的范围是直接 leader（`waitpid`）和仍留在受管进程组内、
能接收该组终止信号的后代；通过 `setsid`、Node `detached:true` 等脱离该组的
后代不在完整回收保证内。取消、任务结束或宿主失联不是这类后代已停止的证明。
用户可见后果包括后台进程继续占用资源，以及在仍持有可写项目授权时出现迟到文件
写入；界面的完成或取消回执不能解释为这些后续副作用已被阻止。应用不承诺完整
回收命令后代，也不承诺取消能撤销已经发生的效果。此结论不归因于缺少 helper
或环境不可用，命令子进程 App Sandbox 继续保留。
复验须使用当前候选实际打包的 helper，记录产物身份、批准与执行结果，在正常结算、
取消及宿主失联路径检查后代存活和迟到项目写入，同时保留进程组内取消、相邻目录
拒绝等控制用例。维护者可用 `tests/macos_w1_executor.py` 核对已有正常/取消路径；
完整当前原生客户端、宿主失联及模型流程仍需各自的真实证据，文档补充不构成验收通过。
缺少 helper 时相关运行验收标为 `unverified`，条件为
“需要Xcode Release构建含workspace_local_bundle”；不得以替代夹具改记为通过。
历史 Release 结果使用开发签名，不代表分发签名或公证验收。
当时默认 Developer ID Release provisioning 首次构建退出 65 的失败证据也继续保留。

## 运行中回合的交互可用性

聊天输入、滚动、选择复制、窗口切换及停止按钮在运行中保持可用。发送动作进入当前聊天的队列，
界面显示排队数量并允许逐条撤回。停止保留队列，后续执行遵循用户停止决定。
当前聊天使用单一执行租约，队列中的消息在前一轮结算后按序进入执行。

权限菜单使用当前回合的 live 控制，切档影响后续尚未判断的工具。已经等待审批的操作仍需单独决定。
附件可以在运行中整理，发送时绑定到对应排队消息。模型切换、定时任务及计划草稿可以浏览和编辑，
需要更改执行配置的请求在回合结算后按各自归属应用。

自动续跑必须从持久检查点继续，保留已完成工具回执和原运行归属，并发布
`turn.auto_continue` 进度。连续两次停在同一位置时，请用户核对。
失败、预算耗尽和停止后的队列必须保留，结果未知的效果先走核对流程。

上述运行中附件、配置等待队列、终态消费及自动续跑属于本轮补齐和真实验收范围，
当前完成状态见维护者验收账本。纯文本排队、live 权限和已有的引导接口沿用其持久队列契约。

## macOS 模型凭据

模型调用以无交互方式尝试读取凭据。具备 Apple 配置描述文件授权的 macOS 安装使用
Data Protection Keychain。Copilot 可使用签名中的精确应用标识作为私有访问组。
只有签名同时授权共享访问组时，Command 才能读取同一个共享条目。

旧条目可在「服务商」设置中显式迁移。迁移验证新条目字节并保留旧条目；已有不同的
目标条目时停止。迁移后的普通聊天直接从受保护的存储读取。
模型请求、启动和后台状态查询的凭据读取均禁止交互。
交互只允许发生在设置页的明确授权保存、读取或迁移操作中。
普通读取失败时报告具体凭据状态，由用户在设置中处理。

新凭据写入 Data Protection Keychain，并设置本机存储和首次解锁后的可访问性。
睡眠或切换登录会话不会删除已保存条目，实际可读取状态由系统保护策略决定。
运行所需的精确应用身份和访问组由 Apple 描述文件授权，并由签名承载。
凭据授权与工具权限分别决定。

## 公共接口

- `permissions.get`：`{"op":"permissions.get","chat":"<id>"}`。
- `permissions.set`：`{"op":"permissions.set","chat":"<id>","mode":"request|agent|full-access"}`。
- 默认值通过 `dc_workspace_request` 读写。保存默认值仍要求回合已结束。
- macOS 的本地聊天执行器通过 `dc_run_message_with_live_permissions` 绑定一次性控制。
  控制只在该执行期间接受设置，并由宿主校验身份、聊天和运行标识。已启动的审批
  继续使用原决定路径。前台 Goal 轮次通过 `dc_goal_continue_with_live_permissions`
  在原 Goal owner 上绑定控制。自动续到下一轮时会重新读取聊天默认值。
- macOS 手动协作任务通过 `dc_agent_execute_manual_with_live_permissions` 提交队列
  条目的任务、聊天、项目、序号和认领前代数。认领事务核对对应条目，事件返回实际
  认领代数。控制作用于该执行器上对应代数的任务。委派、协作消息发送、定向中断
  和工作流仍需单独同意。
- 通用模式解析和授权仍使用 `dunlin_permission_mode_parse`、`dunlin_permission_authorize`；
  Command 的独立 Compact 模式通过 `--permissions` 和 `/permissions mode` 使用同一三档定义。
- 共享桌面命令使用 `--desktop-data DIR`。混用 `--permissions`、`--approval-default` 或 `--config` 会在提交前返回用法错误（退出码 64），即使传入的是默认值。查看单聊权限用 `permissions CHAT_ID`。修改时先关闭桌面写入宿主，再在交互终端使用 `--desktop-data DIR --identity ID permissions CHAT_ID MODE`。未绑定或工作区不可用时仅能设为 `request`。
- 在线任务需要逐次终端审批时，在指定项目的 `start` 或 `followup … ask` 前加 `--terminal-approval`，再用同一身份的 `review TASK_ID` 处理待审批调用。该选项保留单聊已保存的权限。
- POSIX 命令分类在 `dunlin-compact/platform/readonly_command.c`，公开头文件为
  `include/dunlin/compact/readonly_command.h`。它只依赖 json-c 和 POSIX，不依赖桌面窗口、
  应用目录、账户、凭据或 libedit；宿主可直接使用此接口。

三档审批模式与项目的 `ask/readOnly/noTools` 工具可用范围是两个独立约束，审批模式不会
重新启用已关闭的工具。桌面自动批准仍记录授权及工具效果；只读免审批不会产生虚假的
“用户已点击允许”记录。此接口接入不代表尚在开发的共享 Command 前端联调已经完成。

## 受控系统安装边界

系统级安装不是聊天工具权限的一部分。Ubuntu 18.04/24.04 的独立宿主适配器
`/usr/sbin/dunlin-admin-install`（C11 源码位于 `dunlin-copilot/linux/admin/install.c`）只接受本地 `dunlin-copilot` DEB，不安装任意软件
或自动获取依赖。操作人应从可信、独立验证的交付清单取得该目标版本及架构的完整 SHA-256；
包自身或聊天内容给出的摘要不能充当信任来源。

操作人调用已安装且受信的入口，传入包路径及
`--ubuntu RELEASE --approve-sha256 SHA256`，默认仅验证。
只有管理员在系统终端显式加 `--apply` 才调用固定系统 `dpkg`；入口不获取或传递提权
凭据，也未向 GUI 或 Agent 注册成工具。执行前把已校验字节固定在私有目录，以主机范围
互斥并先记持久收据。重复包、降级和未结算收据均拒绝；安装后由 dpkg 状态确认结果。
非零或中断由管理员核查实际系统与 `/var/lib/dunlin-admin-install` 收据，不自动重放、
不删收据来绕过检查。不要与其他系统安装操作并行。已有发布包、公证和实机验收仍单列。

macOS 的 HOME 只读扩展不自动放行宿主注入的数据目录及其身份目录；从非本机身份的数据根可识别的 `Identities/<id>` 反推整个身份目录根。已由用户明确绑定的项目仍沿用原项目范围；托管状态路径回到既有审批路径，不因位于 HOME 而自动可读。

### Registered SSH host channel (macOS, 2026-12-10)

Settings → 远程主机 stores `name`, `host`, `port`, `user`, `identity` and
`known_hosts` in the current identity database. Only absolute literal path
references are stored; registration does not read key/known-hosts contents. These
rows are not provider/model configuration and are never exported to model
requests. Registration uses optimistic revisions; a removed/recreated name gets
a new revision. A turn pins its target snapshot, and the broker checks the
current revision again before connecting.

`ssh_exec(target, command, timeout_ms)` accepts only an already registered alias.
There are no model-supplied host/user/port/options, implicit identities, local
shell fallback or SSH-config/agent/keychain fallback. A signed, unsandboxed
`Contents/Helpers/dunlin-ssh-broker` runs as the current user, with no entitlement
or daemon installation. ProjectCommandRunner retains its existing App Sandbox
and receives no network entitlement. Both bound and ordinary tool-enabled chats
can use SSH. An ordinary chat gets existing job list/status/output/cancel only;
it does not acquire local job_start or access to the identity data directory.

macOS 绑定项目的聊天可以直接要求上传文件。宿主仅在当前用户原文中确认完整点名的已登记别名，不提供其他登记信息。模型提出单文件上传后，宿主可以为缺少目标的请求补入唯一匹配的别名，多个匹配或未匹配时不补入。主机提示不代表授权。模型可用 ssh_exec 的 target、source 和 timeout_ms 提交单个已有文件，source 是项目相对路径。未指定目的地时宿主用运行标识和源路径生成稳定的临时文件名，在 /tmp 独占新建。重试时按规范化参数查找本轮已提交的任务。

macOS 项目聊天可一次调用 ssh_exec，传入 target、timeout_ms 和 `upload: {source: "dist/app.tar.gz", path: "/tmp/unique.tar.gz"}`。也可把 source 换成 files 相对路径数组，由宿主生成 tar.gz（普通文件，权限 0644，最多 256 项，成员名最多 100 UTF-8 字节）。单文件、含填充的归档及传输各限 64 MiB。签名代理经标准输入发送原始字节，远端 /usr/bin/python3 独占创建新文件，写入前后校验 SHA-256。整包上传在工具预算允许时等待至多 3 秒。completed 时核对 exit_code 和 output 中的字节数、摘要与路径。submitted 时用原 job_id 查询 job_status 和 job_output，禁止直接重新提交。结果未明时先查回执。帮我批准模式按整次上传授权。

分块上传使用 `ssh_exec(target, write: {path, offset, text}, timeout_ms)`。目标需有 `/usr/bin/python3`。在 `/tmp/` 或 `/var/tmp/` 下选唯一普通文件名，避开隐藏文件、凭据和控制文件。首块以偏移 0 独占创建，后续等待作业成功后取输出首个整数作为下一块字节偏移。每块建议最多 4000 个 UTF-8 字节或 12000 个 Base64 字符，总量最多 64 MiB。连续相同内容须显式指定偏移。

“帮我批准”也会将单条字面重定向和形如 `cat > 路径 <<'标记'`、`cat >> 路径 <<'标记'` 的多行文本转换成同一写入计划。临时根下的各级子目录须已存在、属于 SSH 用户、禁止组和其他用户写入且不含符号链接。首块独占创建，遇到已有文件会停止。结束行后可附同一文件的 `wc -c`、`sha256sum` 或依次执行这两项校验。宿主在锁定的文件描述符上计算结果，回执首行为续写版本，随后是所请求的校验结果。

每块独立授权，自动批准时宿主生成固定写入程序。续写绑定聊天、登记版本、路径、文件身份、变更时间、长度和上一块摘要。回执未决、失败或文件发生变化时停止，先核对现场。已有文件覆盖、混合命令及部署操作另行判定。

The transport reuses remote_ssh.c validation and fixed `/usr/bin/ssh` setup. The
new channel uses `... -i identity -o IdentitiesOnly=yes -o BatchMode=yes
-o StrictHostKeyChecking=yes -o UserKnownHostsFile=known -p port user@host --
command` (plus the existing disabled-config/forwarding/agent hooks). Command is
one argv element and is interpreted by the REMOTE shell. Actual macOS OpenSSH
tests against Docker sshd confirm both separator positions work; the prior
Dunlin parser rejected the after-host marker, and now recognizes that exact
separator without permitting arbitrary local SSH options. Existing transport
argument/UTF-8/byte bounds remain in force.

Request mode requires a fresh manual per-call decision. Agent mode automatically approves ordinary operations on registered targets, including new command forms and remote writes. Specialized upload plans retain their offset and receipt checks. No model
review or turn-class reuse substitutes for it. Full-access uses existing host
policy, while target/path/signature/exact-grant and project-policy checks remain
mandatory. SSH approval UI identifies remote-shell semantics and cancellation
limits. Every effect needs the exact persisted issued-once grant.

For a registered alias, use `ssh_exec` and read `job_status` and `job_output`.
For literal SSH through project `exec`, supply both explicit SSH file references
before the destination and pass the entire remote command as one argv item.
Missing references are rejected before the approval prompt or process dispatch.

For local Node syntax checking, first discover Node with `inspect_environment`.
Pass the observed absolute executable and `["--check", "/absolute/project/file.js"]`
to project `exec`. The host checks the path against the bound workspace and runs
the check on the sandboxed input snapshot without an approval prompt.

Admission is FULL-sync before helper spawn; the helper durably claims an
operation once before SSH execution. Audit includes alias, host/port, user,
identity/known_hosts paths, command digest+byte summary, grant, state, remote
exit code and SHA-256 of raw delivered output. It never copies key contents or
known_hosts lines. Settlement follows the actual SSH wait; persistence is
retried once. Unobserved inner SSH spawn is SQL NULL, not guessed success.
Output streams to the existing per-chat job spool; existing byte cap, paging
and cleanup apply. Timeout is bounded by the admitted tool window.

Cancellation terminates the owned local helper/SSH process group; it does not
guarantee remote descendants/effects stopped. Cancellation, exit255 or lost
settlement after dispatch remains unknown/no-replay. Pre-dispatch rejection is
deterministic. Startup recovery uses durable admission/settlement, never
replays SSH, and does not turn a locally known pre-spawn failure into unknown.

Actual local Docker sshd login, signed broker, three modes, repeated calls,
registration isolation, raw output hashes, cancellation/deadline and controlled
audit failures are recorded under `reports/ssh-compose-boundary-20261209/`.
The remote host and Docker checks remain unverified because the
recorded TCP probe timed out, and the real account/path references must be
registered before authenticated testing. Docker is a real local test peer, not
a substitute for that separate required remote check.
