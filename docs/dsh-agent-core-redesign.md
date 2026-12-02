# Dunlin C Agent 核心对照与重写设计

固定对照使用 DSH `dsh-v0.2.1-rc.3`，提交 `1f81c047fc48fa190a683e469daa699857e9afe8`。本工作从保存的官方源码归档读取，已重算归档 SHA-256 为 `fc671f856222bef95c7f6bd65b5adfb6c09770ffd5b1f3f61b7b1e1cbe582c60`。当前 Dunlin 参照源码为 `9f9731d`。本表把核心行为和测试入口对齐，双边运行结果按 [DSH 行为验收标准](dsh-behavior-standard.md) 单独登记。

目前先完成源码对照与复现。**源代码说明某条路径如何实现，不能代替双边行为试验。** “待跑”表示还需在隔离环境以相同受控模型、输入、策略和故障重放原版与候选。

## 核心对照

| 核心行为 | 固定 DSH 源码 | Dunlin C 当前入口与需要证明的差异 |
| --- | --- | --- |
| 接纳、驱动与终止 | `packages/core/agent-loop/src/agent.ts` 的 `preStep`、`step`、`agent/turn-stopping` 和 wakeup | `dunlin-compact/plugins/agent/loop.c`、`desktop/desktop.c`。核对无输入唤醒、同轮多个模型步骤、正常结束、停止和继续的持久边界。待跑。 |
| 流和模型提议 | 原版 `assistant-stream.ts` 的 `AssistantStreamAttempt`，及 `agent.ts` 的 `step` | `dunlin-compact/plugins/model/protocol*.c`、`desktop/turn_feedback.c`。逐个核对临时增量与已提交 assistant、连接中断、截断和非法工具参数。部分 macOS 单边回环已有证据，双边待跑。 |
| Provider 重试、输出与上下文预算 | `packages/llm/llm-retry/src/index.ts` 的 provider 路由及持久重试等待，Agent 的模型 attempt 终止和恢复请求 | `dunlin-compact/plugins/agent/loop.c`、`desktop/desktop.c`、`modules/context/`。首次 C 候选与固定 DSH 的限流、重试耗尽、过长等待、认证错误、空回复和等待取消六组轨迹一致。输出、上下文、轮次和截止时间仍分别验收。 |
| 参数校验、调度及结果次序 | 原版 `tool-calls.ts` 的 `executeToolCalls`、`runGroup` 与 `appendSkippedToolCall`，按照执行模式及有序提交确定后续派发 | `ah_tool_admit`、`invoke`、`terminal_result`、`modules/tool_records/records.c`。滚动并行与取消的调度轨迹一致。混合有效和无效参数的双边实测存在差异，见下文。 |
| 命令、文件和明确审批 | `packages/shell/tool-bash/src/index.ts` 的字符串 `command` 入口、预执行与审批，`packages/interaction/permission-presets/src/index.ts` 的独立 sandbox/approval 组合 | `dunlin-compact/platform/tools.c` 的绝对路径 `exec`、`desktop/project_files.c`、`desktop/workspace_guest.h`。命令字符串和字面 argv 是两种入口。保留 Mac 来宾隔离、版本摘要与逐效应准入。核对程序名、参数、路径、缺少后端和运行中切换策略。固定 DSH 的 Auto 语义待双边验证。 |
| 会话、恢复与来源 | `packages/core/session/src/repair.ts` 的 `ToolCallRecovery`、`openTurnClosers`；`preparation.ts` 与 `fork.ts` | `desktop/desktop.c` 的 `session_open/save`、`desktop/recovery.c`、`desktop/session_outcomes.h`。模型派发后杀死进程的双边结果见下文。分支、旧档和其他未知效果继续按同一提交边界对照。 |
| 输入队列、运行时上下文 | 原版 `inbox.ts` 的持久 splice 与恢复折叠，`runtime-context.ts` 的配置投影 | `desktop/desktop.c`、`modules/agent_mailbox`、`modules/context`。工具结果和纯文本路径已对照。启用项目收件箱自动轮次时，C 宿主也在旧回合结束后启动新回合。默认模式、冷开与用户聊天后续消息的所有权见下文。 |
| Goal、协作与进度 | `packages/goal/goal-round-driver/src/index.ts` 的同会话轮次，`packages/subagent/subagent/src/continuation-messages.ts` 的来源标记，`packages/todo/tool-todo/src/index.ts` | `modules/agent_goal`、`modules/agent_scheduler`、`modules/agent_progress` 和桌面 owner。分别核对预算、停止／续跑、子任务消息、租约、稳定进度及冷恢复。进度事件不具备执行授权。 |
| 原生控制与发布 | `packages/api/session-controller/src/agent.ts`、`client/sessions/assistant-stream.ts` 和 `projection-store.ts` | 共享 C 配置、事件、收据与 macOS 原生 Store。验证运行中输入与权限、历史滚动、动态步骤、原位续跑和最近消息编辑。保留人工确认的原生界面。 |

## 当前复现的决策

相同模型提议依次提供数字路径、缺失路径和有效路径。固定 DSH 将前两条分别结算为 `INVALID_ARGS`，只派发合法项，三条有序结果进入下一模型请求。冻结 Dunlin 在第二条参数错误时结束，合法项未派发，模型只收到首次请求。比较使用 [DSH 工具管线夹具](../tests/dsh_tool_pipeline_trace.mjs) 和当前 macOS C 宿主。DSH 端注入受控的 `read_file` 工具，所以此结果证明的是注册验参、调度和结果回填，不推导文件沙箱行为。

候选验收要求每条不合法的提议在派发前保存自己的校验结果，每个独立且合法的兄弟项按原有审批与执行策略处理。重用原批次 ID 和顺序，在下一模型步骤携带完整的成对结果。中止、未知效果、审批失败、回执保存失败仍分别走安全终止路径。后续的纠正提议是新调用，仍须验证参数、绑定批准和保存执行结果。已有的滚动并行和取消轨迹作为回归使用。

DSH 的 `bash` 接受命令字符串。Dunlin 的 `exec` 接受绝对可执行文件路径和字面参数，命令环境是 macOS Workspace Guest。两种调用在冻结 Compact 中都已有明确的边界。用户报告中的三个 Node 检查在同一个模型工具批次中。每条都提供了裸程序名。首条被校验器拒绝，随后冻结循环的单回合纠正预算耗尽，没有任何命令被派发。该路径应独立记录工具参数错误、批次结算与后端是否可用。后续模型应收到真实的未执行回执和原任务。命令环境不可用时，最终结果应明确哪些验证仍待完成。

同轮恢复先核对前序回执和原输入，再决定如何继续。可执行路径必须来自真实命令环境。要使用程序名搜索时，走现有批准的命令字符串入口；副作用与审批绑定到最终工具和实际参数。任何新的命令入口都需要拒绝通用宿主路径推断，覆盖命令注入、跨工作区和权限升级负例。

首次隔离 C 候选位于 `codex/macos-agent-batch-validation`。普通多调用批次逐条提交参数错误，再由现有调度和审批继续。原有单项纠正及已经建立的纠正边界仍沿用冻结行为。候选还接续了一类确认为派发前失败的旧 `exec` 检查点，明确点击续跑且精确匹配全部已结算回执后，在新运行的私有副本中清理尚未发出的纠正标记。旧结果、原问题和轮次计数均保留。macOS C 宿主已验证混合批次、新旧 25+3、错配回执、拒绝审批及未知效果。真实模型和实际来宾命令验证仍待完成。证据在开发清单的 `p0-macos-exec-path-continuation`。

[批次边界测试](../tests/macos_agent_batch_boundaries.py) 验证连续两批参数错误耗尽显式两轮额度，仍保存成对的六条结果且零派发。对第一条已提交校验回执后杀死进程，以及首条回执事务回滚两种故障，新进程各自从原提交点继续，只派发一次合法读取。

使用正常 Xcode scheme 在候选源码的独立目录构建实际 macOS 窗口，已通过新会话的 25+3、旧失败卡「重试」和回执错配的原生核对入口。新会话和旧轮续跑均只保留原问题。已完成写入、旧回执及批准记录可在退出后读回。错配时没有新增模型请求。验收范围为无认证回环和合成工作区。未配置轮次上限时的长期无进展、真实 Kimi 和 Workspace Guest 仍需各自验收。

常规 macOS Xcode 入口支持旧失败回合的显式重试。宿主只识别裸程序名批次触发的确切终止状态，并要求没有待处理工具、检查点关闭、首次纠正请求仍未发出。检查当前回合的每条规范工具结果与审计回执后，从原消息点击「重试」才会在恢复副本里移除这一次未使用的纠正限制。失败卡可显示绝对路径要求，损坏回执会改为核对入口。

对于新的普通项目多工具批次，macOS C 宿主继续使用真实执行器的参数检查。只有执行器报告缺少绝对程序路径时，宿主才通过 Compact 的未执行资源回执接口结算该提议，无审批或派发。同批合法兄弟调用逐项经过原校验和审批，模型看到按原 ID 配对的结果。此规则只覆盖裸程序名所致的 `exec` 拒绝，单条调用、既有纠错和其他错误类别继续使用原处理流程。隔离候选对多种无效参数逐条结算的差异仍由独立矩阵跟踪。

## 已派发模型请求的中断

[DSH 中断日志夹具](../tests/dsh_interrupted_model_boundary.mjs) 在先前工具已结算、第二个模型步骤仍开放的前缀上调用原版恢复器。它只追加 `step/end` 和 `turn/end`（`interrupted`），关闭后再次恢复为空。对于工具记录，原版区分 `TOOL_NOT_STARTED` 与 `TOOL_OUTCOME_UNKNOWN`。

[macOS 回环夹具](../tests/macos_dispatched_model_boundary.py) 实际执行一次写入并提交回执，确认第二个 SSE 请求产生临时增量后杀死进程。冻结宿主与隔离 C 候选冷开时保留活动检查点和旧 `running` 行，未自动发包，原会话下也没有传输中断的内联恢复记录。明确续跑后，只重发一次相同模型请求，已有写入没有重跑，增量不进入规范历史。剩余轮次为零时，明确续跑也不发包。

macOS 共享 C 桌面宿主在普通前台 `model.request` 边界记录会话、原运行、实际轮次、规范消息位置和剩余轮次。记录覆盖从请求开始到宿主完成处理的窗口。重新取得桌面写租约时，宿主把上次留下的请求标记为中断。只有位置与活动检查点一致时，原消息下才显示相应结果。冷开和只读查询不会派发。点击「继续本轮」前沿用原生路由检查，C 入口再次核对该轮工具回执，原运行继续使用冻结的模型路由和预算。

轮次用尽时只显示中断说明。回执不一致时要求先核对。工具效果未知、工具纠错、模型重试、Goal 和后台运行分别沿用既有恢复路径。旧版已经中断且没有这条宿主记录的会话沿用原恢复入口。Compact 检查点和旧 `run_records` 的终结规则保持原样。

## 项目收件箱与下一轮归属

固定 DSH 的活动 driver 在回合结束后认领队列中的下一条输入。Dunlin 的 macOS 项目收件箱需要用户开启自动轮次。开启后，现有 C 宿主的两条回环轨迹都在前一轮结束后开启新轮，先提交认领与规范输入，再发模型请求。默认配置仍由显式提交接手。每条工具提议沿用新审批，未发送的草稿附件留在原草稿。

冷开不会唤醒模型。进程在认领后、提交规范输入前终止，新的桌面写租约会释放该认领。提交后，原消息和认领结果一起保留，显式继续可使用原模型路由，队列后面的输入仍待处理。DSH 对照运行验证了活跃 driver 的认领顺序，三处进程终止由 macOS C 宿主夹具单独验证。

用户在聊天中追加的消息走 `chat.followups`，由原生聊天 owner 交接，并受当时的会话、模型与附件检查约束。项目协作消息走 `agent_mailbox`。回归须保留各自的持久化与授权入口。

在 macOS，前台运行开启项目自动轮次时，权限控制由外层会话运行持有，直到该次运行返回。每个合资格的新轮读取该控制的当前值，已经打开的审批沿用原决定路径。计划模式、交互强制的工具及冷开后权限恢复继续经过各自的检查。聊天中另外提交的后续消息仍保留在原生会话队列。

## C 重写边界与验收顺序

1. 固定可执行对照。对上表逐项编写或复用独立输入，先记录 DSH 的事件和持久状态，再录 Dunlin 当前同输入的轨迹。比较结果、调度顺序、审批对象和磁盘效果。记录原版与产品约束有意不同的决策。
2. 先重写工具批次和终止判定。给候选 C 循环分别表示参数无效、未派发、审批拒绝、已派发、已结算与结果未知。校验失败依据工具和批次规则生成独立结果，取消或安全边界按原策略停止派发。保留已结算的回执，让剩余逻辑根据实际结果推进。以 25+3、文件版本冲突和未知效果等故障测试验收。
3. 完成模型步骤与恢复。区分临时流、已提交模型提议、已结算工具和四类预算。持久提交与下一请求之间有明确的恢复点。压缩只改变已授权的请求投影，同轮私有续传、规范正文和回执保持可核对；提交失败时不得提前宣告成功。
4. 接入同轮输入、计划、Goal 和子任务服务。复用现有 C 模型、配置、审批、持久存储与事件契约；候选运行时通过显式宿主接口接收传输、时钟、审批、取消和存储。用独立 C 宿主和 macOS 正常入口分别验证同一实现。Swift 只负责呈现与用户交互。
5. 候选先在隔离数据根运行。现行工作区、公开 Compact ABI 与已确认的入口作为回归基准。同一会话始终只有一个写入者。候选完成双边矩阵、原生回归与可回滚迁移验收后，再安排接管现行入口。发布和其他平台验证按用户另行安排执行。

完成以受控原版与 C 候选的双边记录、原生运行证据和存储恢复证明为准。每次提交与停顿更新本设计、验收台账和 AI Memory，写明未验证范围和下一次可运行命令。
