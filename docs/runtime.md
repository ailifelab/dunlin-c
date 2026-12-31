# DUNLIN 0.2 · C ABI v1

Linux 交付包含两个静态归档和公共头文件。在同一发行版的开发工具链上，链接顺序为调用代码、桌面运行库、内核、json-c、curl 和 libm。启用线程并发的宿主应在进入其他线程前完成所用 libcurl 版本要求的全局初始化。运行库实例按线程串行使用。

```sh
cc -std=c11 -Iinclude my_host.c \
  dist/0.2.12/bionic-arm64/libdunlin.a dist/0.2.12/bionic-arm64/libdunlin-kernel.a \
  $(pkg-config --libs json-c libcurl) -lm -o my_host
```

## 一轮任务

```c
#include <dunlin/compact/runtime.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 3) return 64;
    char error[192];
    dunlin_runtime *r = dunlin_open(argv[1], NULL, error, sizeof(error));
    if (!r) { fprintf(stderr, "%s\n", error); return 64; }
    ah_result answer = dunlin_turn(dunlin_scope(r), dunlin_limits(r),
                                 NULL, "my-session", argv[2]);
    printf("%s\n", answer.text ? answer.text : "");
    free(answer.text);
    dunlin_close(r);
    return answer.status;
}
```

`dunlin_open` 在启动时读取配置并解析相对路径。工具根、会话目录、配置文件需要在彼此允许的独立位置。使用受信任、其他用户无法改名或替换的配置目录与父目录。私有会话目录要求有效用户持有，权限 0700。相同会话 ID 可以由后续进程继续使用，NULL 输入请求恢复。一次调用会阻塞直到得到终态，包括模型请求或工具执行。GUI 将运行实例放在工作线程，在宿主回调中复制投递信息，取消回调可读取宿主维护的原子标记。

空闲宿主可调用 `dunlin_session_events`，按公开 conversation ID 从最后一次原子提交
的快照生成只读事件投影。投影包含顺序号、事件类型和筛选后的消息/终态数据，
不包含 `_dunlin_provider` 私有延续状态，不创建写租约或修改恢复格式。它是派生视图，
不是 append-only 事件真源、跨进程订阅接口或 DSH wire 兼容声明。

### 请求投影与恢复

以下是当前源码中 macOS 桌面使用的可选接口，不是对上述旧版归档的接口承诺。宿主在实例空闲时设置回调，
持有回调表及 `user` 至解除绑定或关闭，在本轮线程同步处理。设置时运行实例或模型正忙则返回 0；传 `NULL` 可禁用对应回调。

- `dunlin_set_context_projector` 从规范历史生成本次请求视图。摘要、剪枝和图片省略不改写已提交的工具调用与回执。
- `DUNLIN_MODEL_IMAGE_OFFLOAD`：若安装了 `dunlin_set_image_offload`，运行时调用 `offload(user, 1)`。桌面宿主成功标记一条图片消息才返回非零。运行时在回调前后检查取消，重新调用已安装的投影器，重发当前模型请求，**首发之外最多四次**。回调返回零、投影失败或取消时不再重发。
- `DUNLIN_MODEL_CONTEXT_LIMIT`：包括图片重试后改报窗口超限的情况。`dunlin_set_context_recovery` 注册的恢复器收到被拒绝的视图，辅助请求不向用户流发送增量。仅当结果是消息数组、条数未超限且紧凑 JSON 字节数严格缩小时，才在同一模型步骤内再发**一次**。不会循环回到图片卸载，也不通过工具提议纠错重建已被拒绝的原请求。

以上重发是模型请求，不是重新执行工具或重新授予权限。服务商拒绝的判定见[模型协议](model-protocol.md)，
持久图片标记和本地整理策略由[桌面宿主](desktop.md)负责。

### 工具执行管线

宿主可选安装 `tool.pipeline` version 1，并与 `loop` version 2 配合使用。旧 `ah_agent`、
`ah_hooks` 和 loop version 1 布局不变；缺少任一 v2 服务时保持旧路径。pre hook 的替换
参数会再次通过工具 check，审批和 effect 分类只可保持或增强，effect 调用前保存最终
参数。unknown 不进入 post/finalized；post 失败只产生观察错误，不能回滚已经发生的效果；
finalized 只在结果持久提交后调用。此 C 服务是兼容接缝，不使用 DSH 的 wire/schema。
普通串行调用和 Desktop 脚本子调用通过 `ah_tool_admit` 复用参数准入。
宿主拿到最终参数后，仍负责审批和持久化。普通 Loop 可传入已有的 pre hook。
Desktop 原生宿主可用 `dc_run_with_ptc_pipeline` 为本回合显式提供子调用重写。
重写后的参数必须再次通过冻结工具检查，逐次审批绑定最终参数。续跑要求相同的宿主策略标识。

需要改写工具结果的宿主可另装 `tool.pipeline` version 2，或通过空闲运行实例的
`dunlin_set_tool_result_pipeline` 安装。默认 Loop 在已知工具返回后依次执行 project、
旧审计回调、post 和内容终结器。旧审计接收原始状态与输出。最终内容和附加上下文与
配对回执一起保存，提交成功后才调用只读 committed 观察者。转换失败产生诊断，
不会改变原始执行状态。未知效果不进入结果转换。
普通 Loop 和 Desktop 脚本子调用复用 `ah_tool_project_result` 及字节与 UTF-8 校验。
普通 Loop 负责把投影后的结果与附加上下文提交到会话。Desktop 的显式宿主接口可为脚本子调用提供
结果阶段，执行回执分别保存原文、投影和附加上下文，脚本收到投影值。子回执提交后才通知观察者。

post 可以返回有界 UTF-8 文本数组。Loop 把它存在各自的工具回执中，在请求视图中
以模型调用顺序排在整批工具结果之后。每条消息包含工具调用 ID 和不可信来源标记，
不增加持久用户回合。恢复会从已配对的回执重建上下文。全部内容受现有输出、消息和
请求预算约束。

macOS／Linux 的 Compact 和 Command 支持 `tools.parallel@1`，宿主也可在空闲时
用 `dunlin_set_parallel_tools` 安装能力。内置默认允许两个 `echo`／`calc`
调用并行。其他工具须显式声明执行体可并行和可重试，并通过协调线程的只读、无审批
复核。worker 只收到取消和单调时钟。它不能发审批或 UI 事件，必须按期限结束。
使用旧版单调用审计的宿主可提供独立的调用级只读审计。未安装独立审计时走独占路径。

执行前保存调用对应的尝试编号。只有读取尝试尚未结算时，快照使用 v4。恢复时再次
核对只读能力，再尝试未提交的读取。能力已撤销时结束该批次，保留已提交回执。
实际写入、进程和其他独占操作继续使用原单次审批及 pending guard。结果、附加上下文
和回调在协调线程按模型顺序提交。

桌面的项目工具对字节读取、行读取、目录列表、glob、grep 开放有界并行。
协调线程为整组持有原有工作区租约，并按调用记录原始执行时长和配对结果。独占
写入和进程操作在整组结果提交、租约释放后才进入原审批流程。指向存储或浮动
UI 状态的回调只在协调线程执行。显式结束中断回合会区分未提交的只读尝试和
未开始的调用。

### 可选工具结果预留接口

`dunlin/compact/agent_reservation.h` 提供独立的版本化包装接口
`ah_agent_run_reserved` 和 `ah_async_start_reserved`；旧结构布局和入口保持兼容。
NULL 服务走原有路径。Runtime 可在空闲时通过 `dunlin_set_tool_reservation`
显式绑定借用服务；自定义 Loop 须提供兼容的 `loop.reservation@1` 能力。
每次运行重新解析能力；能力缺失、服务表地址或入口发生变化时拒绝运行，宿主须
重新绑定。此检查不是插件代际证明；不回退到无预留执行。

`prepare` 得到最终参数、审批和效果分类、规范日志、当前请求视图、schema 及
配对消息的空信封。串行调用在审批和 pending 保存之前准备；并行读取在最后一次
参数复核后、启动 worker 之前准备，并在准备后复核取消。返回非 NULL ticket 的
准备调用总会在正常返回路径收到一次 `finish`，包括否决和未派发的调用。
ticket 不构成审批。`evaluate` 只核对当前 Loop 的检查点字节预算，不测目标模型
token，也不保证未来输出或投影的上界。

`returned` 在执行体返回后、状态归一化之前观察原始状态与输出，包含 UNKNOWN。
并行批次提前结束时，协调线程仍会观察已返回但尚未结算的结果。
`finish` 区分未派发、已派发但未配对、确切结果对已进入成功持久保存三种情况。
其它消息的成功保存不能充当此调用的执行回执。异步入口的这些回调运行在异步
协调线程；借用值和服务生命周期以公共头文件为准。进程死亡不会执行清理回调。

这是供受信任宿主接入的机制；默认桌面尚未安装持久预留适配器。宿主仍须实现并
验证有界输出契约、实际磁盘空间预分配、原始回执落盘、调用级保存失败关联及冷恢复。
不能用此接口的组件测试代替完整结果存储、下一次模型请求或原生客户端的预算验收。

`dunlin_open` 的 hooks.approve 决定运行实例的审批服务。向 `dunlin_turn` 传入的 observer 提供本次取消与事件回调。审批获得工具名和原始完整 JSON 参数，返回非零仅允许本次调用。无审批提供者时拒绝需要审批的能力。所有回调、服务表和 JSON 借用值的使用都必须遵守对应头文件的生命周期。插件与宿主是同地址空间的受信任 C 代码。

macOS 独立 Command 可在进程内核对工作区身份并返回字面 `pwd`，也可在系统目录中查询单个名称的 `command -v` 或 `which`。独立入口缺少认证执行器时拒绝进程请求，即使已经审批也不会运行或伪造进度。
项目命令由完整 Copilot 宿主按聊天权限派发给签名的本机 App Sandbox 子进程。结果未知时保留操作记录，恢复时不重放。

在 macOS ARM64 上从仓库根目录构建独立应用包，并通过包内入口运行。

```sh
python3 -B scripts/build-macos-command-app.py "build/Dunlin Command.app"
"build/Dunlin Command.app/Contents/MacOS/dunlin" \
  --config /absolute/path/dunlin.json chat
```

构建入口默认使用本机临时签名，可用 `--identity` 指定签名身份。输出路径必须是新的
`.app`，父目录须已存在。独立 Command 如需接入共享钥匙串，从当前源码构建静态桌面 SDK，
并同时提供独立 Command 的 Developer ID provisioning profile 和证书 SHA-1。

```sh
DUNLIN_CORE_BUILD_DIR=build/desktop/command-vault-sdk sh scripts/build-macos-core.sh
python3 -B scripts/build-macos-command-app.py "build/Dunlin Command.app" \
  --desktop-sdk build/desktop/command-vault-sdk \
  --vault-profile /absolute/path/command.provisionprofile \
  --identity "$COMMAND_DEVELOPER_ID_SHA1"
```

该 profile 的应用标识须为 `org.dunlin.command`。上述参数用于独立 Command 包。

内置 Command 的正式钥匙串接入采用单独的嵌套应用包。Apple TN3125 要求
`keychain-access-groups` 由 provisioning profile 授权，命令行可执行文件须有自己的
应用包结构才能嵌入对应 profile。规划使用 `Contents/Helpers/Dunlin Command.app`
承载 `org.dunlin.command`，由同一 Developer ID 团队签名。现有
`Contents/MacOS/dunlin` 保留为入口，用 `exec` 转交参数、标准流和进程退出状态。
正式签名入口 `scripts/sign-macos-preview.py` 同时接受 `--vault-profile` 和
`--command-vault-profile`。两个 profile 分别绑定 Copilot 和 Command 的应用标识。
正式 profile 的本机授权仍待验收。

正式授权验收使用两个分别绑定应用标识的 profile，在两个进程之间验证同一
私有钥匙串条目的写入、读取、轮换和撤销，并检查无授权时的拒绝。

图片回合调用 `dunlin_turn_png(scope, limits, observer, session, prompt, &image)`。`ah_png image` 包含借用的 PNG 字节指针和字节数，调用方保存到函数返回。传入图片时需要新的文本提示。恢复已有图像会话直接使用文本 API。具体文件和预算限制见[模型接入指南](model-protocol.md)。

## 组合或替换

| 键 v1 | 服务表、行为 |
|---|---|
| loop | `dunlin_loop_v1` 的 run 接收已绑定的服务和预算，返回调用者负责 free 的结果文本 |
| loop.png | 可选的 `dunlin_png_loop_v1`，与同一默认 Loop 一起装配。替代插件可以只提供文本入口，图片调用会返回失败 |
| loop.result_pipeline | 注册 version 2 结果钩子时使用。默认实现支持文本、图像、模型步骤重试和轮次暂停 |
| loop.scheduled | 装配 `tools.parallel@1` 时使用。与 version 2 结果钩子共享配对和持久边界 |
| model | `dunlin_model_v1` 提供 complete 和配置，成功时返回拥有引用的 assistant 消息 |
| transport | `dunlin_http_v1` 提供取消、超时和分块回调，Linux 使用 libcurl |
| transport.v2 | 可选 `dunlin_http_v2` 为原生协议提供独立 header/Accept；不扩展或重解释原 v1 struct |
| tools | `ah_tool_service` 返回启用工具 schema，再执行 check/call。标准工具的开关各自由插件 Scope 持有 |
| sessions | `dunlin_sessions_v1` 提供 open/save/close 和列表，保存成功代表相应检查点已经写入 |
| permission | `dunlin_permission_v1` 接收单次工具审批 |
| clock | `dunlin_clock_v1` 提供单调毫秒时间，预算计算使用此时间源 |

Linux 预设接受 JSON 配置中的 `plugins` 列表和 `enabled_tools`。省略 enabled_tools 时沿用原有五项；命令字符串工具 shell 必须显式启用。未知项、重复项、依赖不足或启动失败都使装配失败。上层可在配置中省略默认 loop，向 `dunlin_kernel(r)` 安装提供 `loop@1` 的自己的插件，再调用相同的 `dunlin_turn`。其他宿主也可以直接创建 `ak_context` 并注册表，无需使用预设或 CLI。安装新实现之前卸载自己持有的旧实现。预设持有的内建 Scope 由预设统一释放。调用期间不可卸载服务或销毁实例。可运行示例见 [tests/embed.c](../tests/embed.c)。

C 微内核使用宿主的 alloc/free/pump/now_ms 函数表。JSON、HTTP、文件系统和进程都在内核以外。当前桌面模型和 Loop 使用 json-c；替换网络传输不需要更改内核。历史业务没有写进 CLI，未来 Python / Node 绑定可以包装同一 C ABI。

公共组件、厂商插件与原生宿主的依赖边界、宿主接入方式及独立 C++ 宿主检查见
[可复用组件](reusable-components.md)。组件独立运行通过，不等于完整应用集成或桌面发布验收通过。

## Shell 和事件

`--json` 每条运行命令在 stdout 返回单个对象，含 status/session/text。chat 每轮产生一条。列表命令返回数组，doctor 返回诊断对象。用法错误写 stderr 并退出 64。日志、会话提示和审批提示走 stderr。`--events` 在终态对象之前输出换行分隔的 JSON 事件，每条包含 event 与 data。若消费者提前断开，完整状态以持久检查点为准。

同样的事件可通过 C observer.event 或内核的 `agent/event` 订阅，负载类型为 `dunlin_event_v1`。调用内借用 UTF-8 数据及精确字节数，异步消费者须在返回前复制。事件是同步观察通知，顺序由当前任务的实际执行顺序决定。

默认交互壳显示自然语言结果；C API 与事件仍保留结构化信息。新增模型配置与切换接口
见 `include/dunlin/compact/runtime.h` 和 [shell-models.md](shell-models.md)。配置 `models` 时，宿主应
调用 `dunlin_turn_for_model`，传入公开会话 ID；它统一处理当前模型的内部存储命名空间、
公开事件 ID 与原子检查点元数据。`dunlin_conversations` 返回当前模型可直接恢复的公开 ID。
同一个公开 ID 在不同配置模型下拥有独立历史；切回原模型恢复原历史，切换不复制不兼容
的厂商状态。旧单模型配置继续沿用原会话文件和 v1 调用。运行实例仍须按线程串行使用，
活动回合的回调中不能切模型、更改显示/强度或销毁实例。

| 事件 | data |
|---|---|
| turn.start | input 或 resume |
| delta | 当前模型流的临时文本分片 |
| reasoning.delta / reasoning.summary | 厂商公开返回的推理文本或摘要，默认允许显示；关闭显示不删除协议继续请求所需的 opaque 状态。不是完整内部思维链保证 |
| model.metrics | JSON 字符串：请求正文、2xx 响应交给解析器的实际字节、该请求耗时毫秒及厂商实际返回的 usage 字段。`response_bytes_known=false` 表示错误正文等未测量，数值不能当作零流量。缺失 token 字段保持未知，不能用字节代替 token |
| tool.required_retry | 已丢弃的首个提议未满足明确的工具要求。data 为工具名，本回合最多一次，受剩余轮数和时间预算约束 |
| tool.invalid_arguments | 被拒绝的原调用 ID，具体字段错误已存为同 ID 的 tool 消息。每个用户回合最多发出一次此事件 |
| tool.start | 已通过检查、即将执行的调用 ID |
| exec.result | 已完成的 exec 或 shell 命令，首行为 exit_code=N，余下是实际 stdout 与 stderr 的合并输出 |
| tool.result | 已处理的工具调用 ID |
| turn.end | 本轮返回的状态名，任务最终输出另由 result 提供 |

工作区参数纠错仍只消耗一次纠错机会。若本轮已提交可用观测，模型可以修正原调用、发起一项可由宿主确认的只读工作区查询，或依据已保存结果说明完成范围。替代调用使用新的 ID，执行前按当前路由复核参数和权限，出现审批要求或副作用时拒绝。原不合法提案保留为未执行。

| 退出码 | 状态 | 含义 |
|---:|---|---|
| 0 | completed | 模型给出最终回复或已保存终态 |
| 1 | failed | 模型、协议、参数、文件或存储等错误，原因见 text |
| 2 | cancelled | 已观察到取消且无需标记未知外部结果 |
| 3 | denied | 审批拒绝或无法审批 |
| 4 | budget | 输入、输出、轮数、工具批次、消息或上下文超限 |
| 5 | unknown | 工具可能已发生外部副作用，检查点阻止重放 |
| 6 | busy | 会话正被持有，或未完成的回合收到新输入 |
| 7 | timeout | 可明确判定的超时；已执行进程的结果可能进入 unknown |
| 64 | error / usage | 配置、装配、命令行输入错误 |

`max_context_bytes` 限制序列化消息和工具定义的字节规模，属于本地资源预算。模型 token 的精确计数依赖模型分词器，本阶段没有实现。任务的墙钟期限针对一次运行或恢复调用，轮数及待处理工具状态随检查点保存。


终端的独立行 /q、/quit、/exit 是本地退出指令，允许前后空白。裸写 quit、exit 或 help 作为普通模型输入；交互本地指令必须以 / 开头，未知斜杠指令本地报错。退出指令不产生模型请求、工具事件或会话消息。管道 chat 和 run 中的相同文本属于普通输入。交互终端在每一轮输出 status 后返回输入提示。一次性任务和管道 chat 用非零退出码报告问题。可选的 `system_prompt` 与工具回填后的 `tool_result_prompt` 计入模型请求预算。两者均不写入持久会话。后者是工具结果之后的临时 system 角色提示，没有独立的用户回合，也不会重新触发首步的命名工具约束。可选 `tool_result_for` 只将该提示用于整批调用均属于指定工具的结果。`dunlin_require_tool(r, name)` 在空闲实例上选择已注册工具，对每个新用户回合的首次模型请求发送指定的 `tool_choice`。CLI 对应 `--require-tool NAME`。交互指令 `/tool NAME REQUEST` 只对当前输入生效。宿主可在回合间以 `dunlin_require_tool(r, NULL)` 恢复自由选择。首请求如果只返回文字或选错工具，预设丢弃这些文字（包括流式展示），Loop 将工具名和纠正额度写入检查点，然后仅向模型提供指定工具的定义并再请求一次。这两次提议都计入轮数。再次不匹配会终止。纠正请求已经发出后发生崩溃，恢复时报告额度已消耗。通过检查的提议仍交给 Loop 校验参数和审批。工具回填后恢复普通模型选择。新进程恢复任务时使用相同模式。自定义模型服务可实现自己的工具选择政策。

Shell 返回的 `exit_code` 和正文合计受 `max_output_bytes` 限制。已退出的命令输出略超限时保留 UTF-8 首尾，中间标记 `[output truncated]`。额外捕获上限为 64 KiB，只在初始缓冲区用尽时分配。超过捕获上限、取消或超时导致强制终止，外部效果仍为 unknown，禁止自动重放。


## 0.2.6 的回合边界

磁盘 messages 保留全部回合及已执行工具的配对结果。模型上下文由已完成的历史回合和当前回合组成。v1 格式中，每回合以 user 开始，成功结束时原子保存不带 tool_calls 的文本 assistant 消息。旧格式中的裸 user、以工具结果结束的失败回合仍保留在磁盘，后续新输入不会把这些回合交给模型继续执行。因此失败回合里的事实需要查看检查点，当前模型视图不提供这部分回忆。已成功完成的工具回合仍支持多轮引用。

后续普通请求保留已结束失败回合的实际请求及工具观察，支持安装失败后的引用；恢复 active 回合时包含该回合全部已保存消息，按结果 ID 从下一步继续。pending 外部结果未知及 sealed 检查在上下文重建之前执行。NULL 输入对已终止回合只读取已保存终态。模型预算计算针对请求视图，桌面存储仍有 32 MiB 快照限制。原始日志增长的自动压缩尚未实现。这是 DUNLIN 本阶段的历史提交策略，DSH 的事件 surface 投影语义仍按基线单独跟踪。


## 0.2.7 执行失败与纠正

工具 call() 新增 AH_EXEC_FAILED=9，表示已确认非零进程退出，可能产生部分外部效果。该状态用于插件与 Loop 间，循环最终返回 failed、denied、unknown 或实际成功等既有终态。日志包含 exit_code 和实际输出。一次同回合纠正重走参数检查与审批，额度持久保存并与参数修复共用。仅有文字结论不能替代纠正执行。纠正成功后下一模型请求不提供工具，并拒绝额外调用。

tool.execution_failed 事件携带失败调用 ID，对应的具体错误保存在同 ID 工具结果中。未执行的原批次调用有配对的跳过记录。没有成功保存观测时继续返回 unknown，不能自动重放。桌面工具进程继承创建服务时捕获的 PATH（Mac）及非空 HOME，LANG 固定 C，其他变量不继承。调用方应提供适合目标用户的 HOME，Linux 的 PATH 仍为 /usr/bin:/bin。


## 0.2.8 纠正请求视图与终端恢复

已获得具体失败调用时，参数错误的模型纠正请求只带当前用户回合；执行错误额外保留紧邻前一回合的用户请求和文字总结以解析安装追问，排除旧工具提议和结果。当前回合包含该回合的调用、参数、配对结果及已执行步骤。纠正后的答复也采用该回合视图。已有具体数值仍在失败实参中，先前回合的工具示例不会进入这一局部纠正。普通模型请求使用已结束的成功/失败历史与当前回合，磁盘 messages 仍保留完整记录。漏调纠正尚未有具体参数，需要解析用户引用，因此保留会话历史。所有请求视图继续计入模型消息和字节上限。

连接 stdin 与 stderr 终端的独立 resume 允许发起精确参数审批。保存了纠正提议但尚未执行时，可重启并再次审批，只执行尚未配对的 ID。非交互恢复需要审批时仍为 denied。完成回合的重复 resume 只返回已保存结果，不调用模型。pending 与 sent 的保守保护继续适用。模型错误帧 invalid_tool_call 与 incomplete_tool_call 使用独立的安全错误文本，均返回协议失败，原始服务错误详情不会输出。


## 0.2.9 真实用户请求与启动会话

tool_result_prompt 作为临时 system 指令发送，并带有只针对最后真实 user 请求的范围约束。它不增加 user 消息，也不写入会话。历史保留用于引用，临时提示仍计入消息和字节预算。

qwen-chat.sh 不传 ID 时直接使用 C CLI 的随机新会话机制。显式 --session ID 或旧的位置参数 ID 才传递会话选择，Shell 进程之间默认独立。底层 C API 的会话参数契约保持，首次用户输入时保存新会话，退出且无输入时不产生会话快照。


## CLI 0.2.10

终端编辑、帮助、真实目录/文件显示与 CLI 专属审批政策见 [CLI 使用说明](cli.md)。运行库新增 dunlin_workspace 数据查询和 dunlin_turn_with_tools 通用宿主适配入口；现有 dunlin_turn / dunlin_turn_png 传入 NULL 适配器，保持注册服务与审批契约。libedit 仅为 CLI 链接依赖。

## 0.2.12 模型提议恢复与执行修复

模型接口新增非零状态 DUNLIN_MODEL_TOOL_FORMAT：仅表示 HTTP 成功响应明确报告 invalid_tool_call/incomplete_tool_call，且本响应没有被接纳的调用。直接模型 API 仍返回错误，不隐式重试。默认 Loop 插件可每用户回合重新提议一次，计入原轮数、上下文与墙钟限制；任意坏 JSON、网络错误、HTTP 错误、429、输出上限和取消不因此重试。model.proposal_retry 事件不包含原服务错误正文。

Messages 正常终止并明确返回 `max_tokens` 时，如果已收到可用的纯文本草稿，运行时会带着草稿和已结算的工具回执发起最多两次纯文本续写。续写沿用模型输出配置和原请求的剩余时限，禁用工具，完成后只保存一条合成答复。无正文、重复草稿、超出续写预算、未收到流终态或截断内容中带有工具调用时，仍显示未完成状态。此行为不改变直接模型 API 的错误契约。

proposal_retry 使用 ready/sent/used 检查点。sent 中断后恢复明确失败，不再申请一次机会；ready 可以恢复，已有配对工具结果不重放。使用该机制或执行修复准备阶段时，会话格式写为 version=2；新版兼容读 v1/v2，旧版拒绝 v2，以免绕过新恢复约束。不要用旧 CLI 恢复 v2 文件。

桌面服务商的 `retryPolicy` 支持旧有的 `"normal"` 和 `"off"`，也支持通过配置注册表保存参数化的
`{"mode":"normal","maxRetries":2,"retryableCodes":["SERVER"],"backoff":{"initialDelayMs":500,"maxDelayMs":3000,"jitterRatio":0.1}}`。
省略字段沿用 normal 默认值。最多允许 64 次，0 禁用模型步骤重试。错误类别可从
`EMPTY_RESPONSE`、`RATE_LIMIT`、`SERVER`、`TIMEOUT`、`TRANSPORT` 中选择，空列表禁用全部类别。
延迟使用 1 到 2147483647 的整数毫秒，抖动比例为 0 到 1。normal 优先使用有效的 Retry-After，
超出上限或回合剩余时间时结束本步骤。normal 遇到认证、证书和永久错误直接结算。
选择「重试至回合期限」会保存 `{"mode":"always"}`，可通过同一个 `backoff` 配置等待时间。
此模式会对已发送请求的 HTTP 错误、空回复、响应协议错误和传输失败重试，超出退避上限的
Retry-After 回退到本地退避。回合预算和取消始终生效。证书校验、已过期的原生登录、
本地准入、已可见的部分回复和工具修复继续沿用各自的处理路径。
已开始的桌面回合从原快照恢复服务商策略。macOS 和 GTK 设置保存服务商的其他字段时保留
已配置的策略。

首次通过原生编辑器导入新的 Our Free Model 本地转发配置时，建议对限流最多重试一次。
默认等待一秒，可采用服务端的 Retry-After，上限十秒并受回合剩余时间约束。可直接在
服务商编辑器关闭。已有服务商和同一编辑会话中再次导入保留用户的重试选择。

0.2.12 取代 0.2.7 的“执行纠正只能单个同名工具、成功立即收尾”限制。执行错误现在允许一个必要的已注册修复工具批次，然后只重试一次原执行工具；可在一个批次中以原执行调用结尾，也可先修文件再重试。修复、重试、后续用户事项均正常校验审批。原执行再失败没有第二轮修复；额外未完成的用户事项仍能继续，受全部预算限制。preparing 检查点恢复不重写已配对的修复。参数纠正的同工具/一次限制不变。UI 不参与这些 Loop 状态，微内核不包含任务业务。

桌面模型预设新增可选 omlx_chat_template（1..8192 字节字符串），仅向该预设 HTTP 请求注入 chat_template_kwargs.chat_template；不是通用 OpenAI 协议能力。缺省完全不发送。配置总大小仍限制 16 KiB。模板是受信任模型配置，不是工具参数，不能通过普通工作区文件工具修改模型配置。C 客户端不执行模板；模型服务渲染它。Qwen 本地配置带有一行字符串序列编码修正，原模型文件与服务均不更改。

Public headers live under `include/dunlin/compact/`. `kernel.h` is the freestanding host
boundary; `embedded.h` adds the bounded serial frontend/typed IO service without
JSON or POSIX. `png.h` exposes the existing desktop PNG message helper (owned
json-c result, non-NULL inputs); its private implementation include now forwards
to this public header. `dunlin-compact/runtime/internal.h` and `dunlin_config_read` remain private:
external applications open the desktop preset via `dunlin_open` or assemble services
via `ak_install`/`dunlin_turn`. Public functions carry C++ linkage guards.
`tests/public_headers.py` compiles every public header independently in C11 and
C++11 and links/runs an external C host. Component builds reject missing prior
function declarations; vendor ESP-IDF sources are outside that warning policy.

Under context pressure the Loop may remove the oldest **closed completed turn**
from its model request view and emit `context.trimmed`. It never prunes the durable
session journal or the current turn's paired effects. Current-turn-only overflow
still returns budget exhaustion without dispatching an unexecuted proposal.

The optional `esp32.h` header exposes the ESP-IDF/FreeRTOS preset startup and
platform adapters plus a bounded asynchronous task submission API. It has no SDK
includes; only its implementation links FreeRTOS. A successful MCU startup
transfers kernel/IO ownership to one task. Desktop callers never need this host.

## 结构化状态的内存分配失败

默认桌面 Loop 对会话 JSON 的构造和挂接检查分配结果。临时模型请求与本回合共享失败标志；
失败时不保存部分状态、不派发后续模型或工具请求，并关闭会话租约，返回 failed。
如果真实效果已经执行而结果无法保留，仍返回 unknown 并保留已持久化的 pending，禁止自动重放。
会话列表在条目构造/挂接失败时释放新值及部分列表、返回 NULL，不把缺项清单当成功结果。
微内核、公共C API与S3独立agent不因此改变。故障注入、Linux LSan与实际错误恢复验证见
复杂任务与内存记录（本地记录）。

### Explicit failed read observations

`AH_READ_FAILED` is an opt-in `call()` result for a known, side-effect-free read
observation failure. It does not mean policy denial, timeout, cancellation, budget
exhaustion or an unknown outcome. A host must supply clear failure content. The
Loop durably pairs that failed observation before continuing other calls/model
steps within the original budgets. Tool audit outcome remains `failed`; the turn
may subsequently complete with an explanation. `AH_FAILED` keeps its stopping
contract. A service declaring effects and returning `AH_READ_FAILED` is treated as
unknown; its pending effect cannot replay. ABI1 struct layouts remain unchanged.
The project adapter opts in only for an observed missing final file; unsafe paths,
nonregular files, encoding and size failures retain the prior stopping behavior.
