# 本地模型接入与验收

模型协议由配置中的 `protocol` 显式选择，缺省为 `chat`。桌面附件仓库为五种协议提供相同的源校验和 PNG 请求投影。发送时要求模型配置明确声明 `image` 输入。协议模拟与实际厂商模型分别验收。

`base_url` 是 API 根地址，适配器只追加表中后缀，不按模型名猜协议。Chat/Responses/Messages 通常填含 `/v1` 的根地址；Ollama 原生通常填 `http://127.0.0.1:11434/api`。端口、前缀、模型 ID 和支持的功能由实际服务决定。

| `protocol` | 追加路径 | 已实现的协议范围 | 明确边界 |
|---|---|---|---|
| `chat`（默认） | `/chat/completions` | 单 choice；文本/现有单 PNG；函数工具；JSON/SSE；`reasoning_content` 原文回放与可选展示；usage | 不是全部 OpenAI 或全部兼容服务能力。输出多模态、custom tools、旧 function_call、任意厂商 reasoning 扩展未实现。配置的输出上限发送为 `max_tokens`，需要 `max_completion_tokens` 的模型应使用合适的 Responses 配置或另行适配。 |
| `responses` | `/responses` | 文本、PNG `input_image`、function_call、公开 reasoning summary、原始 output items 回放、JSON/类型化 SSE | 云端会话和服务端内置工具未接入。续轮保留不透明 reasoning items。 |
| `anthropic` | `/messages` | 文本、PNG base64 image block、客户端 tool_use/tool_result、thinking/signature/redacted_thinking 回放、JSON/内容块 SSE | 默认固定 `anthropic-version: 2026-10-21`。服务端工具、pause_turn 和 temperature 未接入。 |
| `ollama` | `/chat` | 文本、`images` base64 数组、对象参数工具、thinking、JSON/NDJSON、原生用量 | 文本和图片分别保序。工具 wire ID 可缺失，适配器生成并持久保存本地随机 ID，原生回填使用 tool_name 和调用顺序。 |
| `gemini` | `/models/{model}:generateContent` 或 `:streamGenerateContent?alt=sse` | 文本、PNG `inlineData`、客户端函数工具、函数结果续轮、SSE、usageMetadata 与不透明 thoughtSignature 持久续接 | 真实 Google 服务、音视频/文件、Cloud partialArgs/jsonPath/willContinue 和 Interactions 未验证。 |

多附件队列保留每项来源及所属提问。仅启用历史图片省略时，本轮队列的 PNG 仍随其提问发送；下文的服务商要求持久卸载是另一条路径。摘要请求仅使用文本及来源引用，正式请求在压缩后为保留的源恢复图片。切模型预览校验草稿与队列版本，显式选用仅文字时保留原图和待发资料。工作区附件验证（本地记录）

公共新增入口是 `dunlin_protocol_proposal()`，定义于 `include/dunlin/compact/protocol.h`。既有 `dunlin_model_config`、`dunlin_model_events`、`dunlin_http_request`、两个 Chat 函数与 service v1 布局保持。原生协议使用独立的 `dunlin_http_v2` 请求结构，提供受限附加 header 和明确 Accept；不会将 v1 指针强转后读取尾部字段。自定义原生网络宿主必须实现 v2 传输。

| 模型所在位置 | Agent 容器中的地址示例 |
|---|---|
| Mac 宿主机，服务已经允许 Docker Desktop 访问 | `http://host.docker.internal:8080/v1`。容器里的 `localhost` 指向容器自己的网络命名空间。 [Docker Desktop 宿主机访问](https://docs.docker.com/desktop/features/networking/networking-how-tos/#connect-a-container-to-a-service-on-the-host) |
| 与 Agent 位于同一自定义 Docker 网络的模型容器，服务名为 `model` | `http://model:8000/v1`。使用容器的监听端口及该网络内的名称或别名。两个容器间传输无需发布宿主机端口。 [Docker bridge 网络 DNS](https://docs.docker.com/engine/network/drivers/bridge/#differences-between-user-defined-bridges-and-the-default-bridge) |
| 模拟服务与 Agent 位于同一容器 | `http://127.0.0.1:8089/v1`，模型名 `mock-local`，省略 `key_env`。只对本地验收 fixture 有意义。 |

模型须已经在你期望的私有访问范围内可达。如果服务尚不可达，先核对监听地址、服务端口、API 前缀和容器网络。全程无需将模型端口映射到公网。

## 配置

已有单模型配置可增加 `protocol`，也可由模型清单为每个 profile 指定。`show_reasoning` 缺省为 true；false 只关闭显示，不删除工具续轮所需的签名、思考文本或加密内容。只有供应商实际返回的公开文本会触发 `reasoning.delta` / `reasoning.summary`；不会解密、不生成或猜测隐藏推理。Responses 的 summary 分片按顺序拼接，不同 summary 项以显示用换行分开。

macOS 的 Responses 流把 `response.output_item.added` 中的 `encrypted_content` 当作生成中状态，而非不可变化的结果。允许空占位或临时值更新；`output_item.done` 已给出非空值后，`response.completed` 必须保持一致。只提交最终响应中的原生状态，仍校验项目身份、公开摘要、文本与工具参数。若完成状态冲突且确认无工具动作，显示一次针对性提示，不建议依据不存在的工具结果继续。

`reasoning_effort` 接受 `default`、`none`、`minimal`、`low`、`medium`、`high`、`xhigh`、`max`、`ultra`。default 不发送强度字段。非 default 需要 profile 显式声明 `reasoning_capabilities`：`none` 允许关闭；`levels` 保留旧含义，授权 low/medium/high 全部档位；也可分别声明 `low`、`medium`、`high`，精确授权模型提供的档位。`minimal`、`xhigh`、`max`、`ultra` 各自独立授权，不从 levels 推导。minimal/xhigh/ultra 仅支持 Chat/Responses。目录读取保留显式能力字段，刷新并保存会更新已有模型能力，移除已不支持的所选强度。Kimi Code 套餐目录缺少字段时，仅对官方文档列出的五个精确模型 ID 使用 low/high/max；K2.7 Highspeed 没有可调强度。其他未知模型不按名称推测能力。服务端仍可能因模型、版本或套餐权限拒绝请求，HTTP 错误不会变成成功。

| 协议 | 非默认强度字段 | 用量与回放要点 |
|---|---|---|
| Chat | `reasoning_effort` | 不等同于 oMLX/Qwen 的 `enable_thinking`。后者仍是显式旧配置扩展。 |
| Responses | `reasoning.effort` | `max_output_tokens` 包含可见输出与 reasoning token；工具结果对应 `call_id`，不能拿 item `id` 代替。 |
| Anthropic | none → `thinking.type=disabled`；三档 → `output_config.effort` | effort 影响整体输出，不意味着自动启用 thinking；部分模型不允许关闭，仍以服务端结果为准。 |
| Ollama | none → `think:false`；三档 → `think` 同名字符串 | 必须先按目标模型 `/api/show` 的 `thinking.values` 核实；不支持的值可能被服务静默回退，不能自动声明 levels。 |
| Gemini | none → `generationConfig.thinkingConfig.thinkingBudget=0`；三档 → `thinkingLevel` 同名字符串 | 必须声明对应能力；不同时发送两种控制。预算关闭只适用于支持的模型，命名等级适用于支持该接口的模型；不把 minimal 当成完全关闭。 |

Gemini 的参数会随模型系列变化：官方建议 Gemini 3 及以后使用 `thinkingLevel`，
Gemini 2.5 使用 `thinkingBudget`，且部分模型不能关闭思考。Dunlin 不根据模型名自动
声明这些能力，配置者应先核对目标服务；默认档不发送任何思考控制字段。

自动上下文整理的辅助请求单独使用摘要预算。Chat 配置显式提供 `enable_thinking` 时，
辅助请求将它设为 false，并保留所配置的聊天模板。主请求和整理后的续发沿用原设置。
选定了推理强度且模型明确声明可关闭推理时，摘要使用 `none`，其余情况沿用供方默认值或模型要求的强度。
[官方 ThinkingConfig 接口](https://ai.google.dev/api/generate-content?hl=en)与
[模型思考能力说明](https://ai.google.dev/gemini-api/docs/generate-content/thinking?hl=en)。

Chat 工具流存在两种不兼容的元数据约定。`chat_tool_metadata` 缺省 `delta`，保留旧 ID/名称分片拼接契约；若已确认服务每次发送完整元数据，设为 `complete`：首个非空 ID/名称保存，一致重复和 null/空元数据忽略，冲突值失败。两种模式都按 index 拼接 arguments。Qwen 官方示例包含后续空 ID 和重复完整 ID，因此这项必须按服务选择，不能自动猜测。旧 oMLX 配置无需为本次新增协议修改模板。

以下命令在可运行 ARM64 CLI 的 Linux 环境中执行。示例假定 `dunlin` 在 PATH 中，`trial` 是新建的私有目录。

```sh
mkdir -m 700 trial
cd trial
dunlin --config local.json init
```

编辑 `local.json`，将 `base_url` 与 `model` 换成实际值。以下样例启用本地只读验收工具。工作目录和会话目录相对于配置文件，启动时会校验两者分离。

```json
{
  "base_url": "http://host.docker.internal:8080/v1",
  "model": "your-served-model-id",
  "workspace": "work",
  "session_dir": "sessions",
  "stream": false,
  "timeout_ms": 30000,
  "task_timeout_ms": 120000,
  "enabled_tools": ["echo", "calc", "read_file"]
}
```

需要 Bearer 鉴权时添加 `"key_env": "LOCAL_MODEL_API_KEY"`，并将该变量提供给运行 CLI 的进程。交互 Bash 可以用 `read -rs LOCAL_MODEL_API_KEY; export LOCAL_MODEL_API_KEY`。使用 `docker exec` 时可用 `-e LOCAL_MODEL_API_KEY` 从当前环境按名继承。省略字段即发送无鉴权请求。HTTPS 使用容器内所信任的 CA，并校验主机名。使用私有 CA 的服务需要在调用方环境中信任相应 CA。HTTP 示例仅用于已受控的本地链路。

## 真实服务验收

1. 运行 `dunlin --config local.json --json validate` 和 `dunlin --config local.json --json doctor`，检查本地配置、模型插件状态和密钥引用是否可用。doctor 的 `network_probed` 为 false。若服务公开兼容的模型列表，可以在 Agent 容器内运行 `curl --connect-timeout 3 --max-time 10 --fail http://host.docker.internal:8080/v1/models` 核对路由和模型 ID。需要认证时使用该服务提供的本地客户端或下一步的带密钥请求。
2. 运行 `dunlin --config local.json --session real-check --json run '请只回复“就绪”'`。观察返回的状态和内容。HTTP 401/403 应核对密钥，404 应核对 API 前缀和模型名。429 保留为速率限制错误，程序不会自动重试。
3. 将 `stream` 改为 true，运行 `dunlin --config local.json --session real-check --events resume '说一句中文问候'`。应收到文本增量和最终结果。Chat 要求结束原因及 `[DONE]`；其他协议按各自终结事件验收，不能沿用 Chat 标记。
4. 运行 `dunlin --config local.json --session real-check --events resume '请调用 calc 计算 961 乘以 47，再告诉我结果'`。核对 `tool.start` 与 `tool.result` 的 ID，对照最后回答 45167。答案正确且无工具事件时，仅说明模型自己给出了答案。工具能力需要单独验收。
5. 用同一会话再次运行 `dunlin --config local.json --session real-check --events resume '把刚才的结果加 8，调用 calc 核对'`。应看到新的工具调用，得到 45175。运行 `dunlin --config local.json --json sessions` 可检查会话列表。`resume` 不传新提示时读取已完成的终态，或继续尚可安全恢复的步骤。遇到未知外部结果，需要先检查实际副作用和私有会话检查点。

通过 oMLX 使用 `Qwen3.5-4B-Uncensored-MLX-4bit` 的原模板时，Chat Completions 可配置为
`http://127.0.0.1:<port>/v1`、`http://localhost:<port>/v1` 或 `http://[::1]:<port>/v1`。
原模板要求参数有字符串类型名。客户端发给该模型的日程创建和更新请求把 `at` 参数表示为字符串，
本地工具仍按注册规则接受字符串和包含日期、时间及时区的对象。该适配器只为缺少说明的读取参数补充路径和分页单位，保留宿主已有说明。绝对路径与相对路径由宿主约定，给文件名加斜杠不能代替已核实的工作目录。调用次数与分页的字节或行数上限分开处理，模型提交的参数仍须按原规则验证。

对同一个本地模型，Chat 适配器仅在单次 `read_file` 或 `read` 与紧邻的工具回执 ID 一致时，附加一条临时的格式及核对提示。计数只表示连续收到的回执数量，不表示读取成功。提示不含文件数据或用户参数。连续两次以上时，请求副本省去这些已配对步骤的历史思考字段，保留可见正文、调用顺序和回执。原始检查点及审计记录不变，不修改采样设置或增加纠错次数。

运行时生成的临时续读提示仍位于消息末尾。只有同时带有步骤标记和临时标记、两个值均为布尔真的用户文本，才可在计算连续配对时跳过。此时不再追加第二条格式提示。真实用户消息和持久步骤输入均中断计数。显式顺序清单从头读取时只提示路径，续页按回执附带非零偏移。清单全部读完后提醒模型核对每个答项及用户所要求的来源，不推断答案或新增派发。

Agent 在模型请求中复用续读路径校正，仅对有对应字节页回执的带多余引号或参数标签的 `read_file` 使用回执路径。执行前仍使用原工具校验。格式纠正不保证模型的标签、计算或最终答案正确。

## 本机 oMLX 复验

Mac 上的 oMLX 已在端口 1234 提供服务。两个正式配置都使用 `http://host.docker.internal:1234/v1`，`key_env` 填环境变量名。Docker 从私有的 `dunlin-trial/model.env` 注入该变量。两个配置共用会话目录，给各模型使用不同会话 ID，以免混入另一模型的历史。

在 Mac 上从仓库根目录启动，默认可以在同一会话中先问好、再请求本机任务。启动时显示命令实际执行的目标。各目标的会话目录分别是 `dunlin-trial/sessions-mac`、`dunlin-trial/sessions` 和 `dunlin-trial/sessions-noble`。同一目标和 ID 延续先前保存的对话。

```sh
# macOS 宿主机
./scripts/qwen-chat.sh --mac
# Ubuntu 18.04 ARM64
./scripts/qwen-chat.sh
# Ubuntu 24.04 ARM64
./scripts/qwen-chat.sh --noble
```

问候直接交给模型。交互中用 `/tool calc 给上次的结果加 8` 或 `/tool shell 查看当前系统信息` 显式指定本回合的工具。下一个普通回合自动恢复自由选择。检查本机状态时看终端显示的命令及 `exec.result`，输入 `yes` 只审批本次参数。工具走同一个 C Agent Loop。若业务要求每一轮必须有实际调用，启动参数加 `--task`，它会设置 `--require-tool shell`；`--auto` 与默认模式相同。交互终端输入单独一行 `quit`、`exit`、`/q`、`/quit`、`/exit` 或按 Ctrl-D 均可退出。退出指令不调用模型。上下文或消息数已达到会话上限时，可换 ID 开新会话。Mac 原生 CLI 连接 `127.0.0.1:1234/v1`，Docker CLI 连接 `host.docker.internal:1234/v1`。本次跨平台验收（本地记录）

在项目根目录的 Mac 终端执行下面的函数。它每次前台启动一个新 CLI，配置和输入图只读，写入范围是该项目的会话目录。Qwen 当前配置启用 shell 和 calc；早期算术和视觉验收采用当时记录的工具集。

```sh
trial="$PWD/dunlin-trial"
fixture="$PWD/reports/live-20261104/input.png"
live_dunlin() {
  profile=$1
  shift
  docker run --rm --init --platform linux/arm64 --cpus=1 --memory=256m \
    --pids-limit=64 --security-opt no-new-privileges --cap-drop=ALL \
    --read-only --user "$(id -u):$(id -g)" --env-file "$trial/model.env" \
    --mount "type=bind,source=$trial/$profile,target=/trial/model.json,readonly" \
    --mount "type=bind,source=$trial/work,target=/trial/work,readonly" \
    --mount "type=bind,source=$trial/sessions,target=/trial/sessions" \
    --mount "type=bind,source=$fixture,target=/input.png,readonly" \
    dunlin-runtime:0.2.9-bionic --config /trial/model.json "$@"
}
live_dunlin qwen-text.json --json doctor
live_dunlin qwen-text.json --session my-text --require-tool calc --events run \
  'Use calc once with op mul, a 37, b 19. After the tool returns reply only with the number.'
live_dunlin qwen-text.json --session my-text --require-tool calc --events resume \
  'Use calc to add 8 to the previous result. Reply only with the number.'
live_dunlin local.json --session my-image --image /input.png --events run \
  'Count the yellow circles. Call calc with op mul, a equal to the count and b equal to 17. Reply with the product.'
live_dunlin local.json --session my-image --events resume \
  'What color is the background of the earlier image? Answer in one English word.'
```

新一组试验用新的会话名。只有同一个 ID 出现在 `tool.start` 和 `tool.result`、工具结果回填后模型作答，才计为一次成功的闭环。上面两次首轮任务分别预期 703、51。复验图片的背景是蓝色，追问不传 `--image`。在 0.2.0 实测中 Qwen 的一次加法直接回答了 711，另一次生成了不合规的枚举参数。会话里保留了这两种情况，以及纠正提示后成功的调用。逐轮结果（本地记录）

0.2.4 的 Gemma 图像配置给计数、计算和最终回复预留三次模型请求（`max_rounds=3`）。两个配置均将 `max_tokens` 设为 96，对首请求和工具回填后的请求都生效。此项限制每个请求允许生成的 token 数。`max_context_bytes=8192` 限制序列化消息和工具定义的字节数，`max_message_bytes=4096` 再限制单条消息。Qwen 配置还向 oMLX 发送 `enable_thinking=false`，让有限的输出预算留给工具参数。Gemma 配置省略该扩展。测试采用串行前台调用；同时另起多个 CLI 会创建多个客户端。

0.2.1–0.2.4 的 Qwen 配置用 `max_rounds=3` 为初次提议、一次参数纠正和最终回复分别留出一次请求。合法工具收到非法参数后，Loop 将具体验证错误配对回填。模型若未给出合法的同名工具调用，该轮终止。成功实例与失败尝试均有记录。Qwen 自动纠错验收（本地记录）

0.2.5 的 Qwen 配置允许每回合最多 6 次模型请求，每批最多 4 个工具提议。工具仍按模型给出的顺序依次审批和执行。单个请求始终最多 96 个输出 token，上下文仍限 8192 字节。Qwen 用 `temperature=0` 收紧采样。可选的 `tool_result_prompt` 在完整工具结果之后附加一条临时请求上下文，提醒模型逐项核查用户所问的值，计入消息和字节上限。`tool_result_for` 将这条提示限于指定工具的批次。正式配置填 shell，算术结果、普通问候与参数纠正均不带 shell 提示。在显式指定工具时，首个完整提议漏调或选错会触发一次同回合纠正。二次漏调会失败。网络失败、审批拒绝、截断的模型输出均有各自终态。

CLI 的 `--image` 接受一个带文字提示的本地 PNG，适用于 `run` 和 `resume`。每边最多 1024 像素、文件最多 1 MiB；在低预算配置中，base64 后的消息必须先满足更小的单条消息和上下文上限。检查点保存图像字节，后续恢复无需打开原始文件。新图片按新输入接收，历史图片随该会话一同保存在私有会话目录。

## 适配范围与边界

- 模型插件发送 `model`、`messages`、`stream` 及启用的函数工具定义。输入支持纯文本或一图一文，当前只处理单个 choice 的文本和 `type=function` 输出。按 `tool_calls[].index` 重组交错的 ID、名称和 JSON 参数片段，使用工具消息的 `tool_call_id` 回填。一次最多解析 64 个索引，Agent 的配置可以进一步收紧。
- `finish_reason=stop` 与文本回复配对，`tool_calls` 与函数批次配对。长度耗尽映射为预算状态。旧式 `function_call`、响应本身的重复键或异常 JSON、批内重复调用 ID、流截断和不支持的结束原因会明确失败。对已配对的调用，函数参数字符串中的歧义 JSON、非对象或字段校验错误会进入一次纠错。若服务器直接拒绝 tools，错误包含 HTTP 状态。服务器若悄悄忽略 tools 并生成普通文本，线上协议本身无法可靠探知，需通过第 4 步验收。
- SSE 支持 UTF-8 跨块、LF/CRLF/CR、注释心跳、同一事件的多行 data 和结束后的 usage 统计（在 `[DONE]` 前）。delta 事件仅用于展示，完整回复校验成功后才能进入会话。已展示的半句文本可能随后跟着失败或取消终态。
- macOS 模型传输默认采用连接 10 秒、首个响应字节 60 秒、响应字节间空闲 120 秒的独立时限；响应头与 SSE 心跳也计为活动。默认不设请求总墙钟，慢但持续响应可继续。显式正值 `requestTimeoutMs`（运行时 `model.timeout_ms`）仍是从连接开始计算的硬上限，优先于空闲缺省；取消始终有效。首字节与空闲失败分别返回 `model_first_byte_timeout` / `model_idle_timeout`，显式硬上限保留 `model request timed out`。其他平台契约本轮不变。正值 `max_response_bytes` 限制响应体总字节数，包含流式协议帧。macOS 模型的最大输出为 0 时，请求省略输出 token 上限，客户端单独累计流式 JSON 事件的内容，帧标记和心跳不占该额度。流式 JSON 事件正文合计及非流式 JSON 缓冲使用 16 MiB 本地处理边界，单条聊天消息及上下文仍按各自容量校验。HTTPS 证书默认验证，HTTP 重定向不跟随。错误信息汇报本地原因、HTTP 状态或已知 SSE 错误类别，不抄录远端正文。工作区内的模型输出、会话数据仍可能包含用户主动传给模型的敏感内容。
- 新增原生协议的具体范围见本文首表；音视频、JPEG、多图同轮、服务端持久线程和统一的跨厂商 reasoning 表示仍未实现。模型/HTTP 可分别替换。v1 边界见 `include/dunlin/compact/model.h`、`include/dunlin/compact/http.h`，新增边界见 `include/dunlin/compact/protocol.h`、`include/dunlin/compact/http2.h`。参照 [Chat Completions API](https://developers.openai.com/api/reference/resources/chat) 与 [libcurl 流式接收接口](https://curl.se/libcurl/c/CURLOPT_WRITEFUNCTION.html)。

## 原生流、工具与计量契约

所有网络分片只用于累积与显示；完整响应通过终结、结构和 ID 校验后，才作为工具提议交给现有 Loop 验参、审批、执行和持久化。截断、服务错误、未知工具类型、矛盾结束状态均不能触发工具。错误文本不复制服务正文或凭据。Chat 的 usage-only 尾块与 finish 同块的 usage 均可计量；缺失用量保持未知。

| Wire 协议 | 请求/响应和工具身份 | 成功终结、错误及统计 |
|---|---|---|
| OpenAI Chat | `messages` / `choices[0].message`；SSE `choices[0].delta`；`tool_calls[].index/id/function.arguments` 为字符串参数；tool 消息带 `tool_call_id` | 本实现接受 stop 或 tool_calls，并要求 `[DONE]`；length 为预算失败，content_filter 等不能当成功。`stream_options.include_usage` 请求末尾统计；`prompt_tokens/completion_tokens/total_tokens` 与 cached/reasoning 细分分别记录。[Chat reference](https://developers.openai.com/api/reference/resources/chat/subresources/completions/methods/create) |
| OpenAI Responses | `input` / `output[]`；function schema 平铺；SSE `response.output_item.added`、`response.function_call_arguments.delta/done`；结果 `function_call_output.call_id` | `response.completed` 才提交；failed、incomplete、error 分开处理。`input_tokens/output_tokens/total_tokens` 与缓存、reasoning 分项保留。原生 output 包括 reasoning 必须回放。[函数工具](https://developers.openai.com/api/docs/guides/function-calling)、[流式事件](https://developers.openai.com/api/docs/guides/streaming-responses)、[官方 usage 类型](https://raw.githubusercontent.com/openai/openai-python/main/src/openai/types/responses/response_usage.py) |
| Anthropic Messages | 顶层 system、`messages[].content[]`、`tools[].input_schema`；tool_use 对象 input；下一 user 放 tool_result，用 `tool_use_id` 配对 | `message_start` → content_block_* → message_delta → `message_stop`，无 `[DONE]`。`input_json_delta.partial_json` 完整后才解析；message_delta usage 是累计值。input、cache_read、cache_creation 分开统计；输出 token 不能逐事件相加。[Messages](https://platform.claude.com/docs/en/api/messages/create)、[SSE](https://platform.claude.com/docs/en/build-with-claude/streaming)、[工具回填](https://platform.claude.com/docs/en/agents-and-tools/tool-use/handle-tool-calls) |
| Ollama 原生 | `messages` / `message`；工具 arguments 为对象，回填 `role:tool/tool_name/content` | `application/x-ndjson`，逐行 JSON，`done:true`，末行可没有换行；中途 error 仍是失败。`prompt_eval_count/prompt_eval_cached_count/eval_count`；持续时间为纳秒，不与 token 混合。[Chat](https://docs.ollama.com/api/chat)、[stream](https://docs.ollama.com/api/streaming)、[工具](https://docs.ollama.com/capabilities/tool-calling)、[errors](https://docs.ollama.com/api/errors) |

原生 assistant 的 `_dunlin_provider` 私有对象只保存对应协议的原始 output/content/message；磁盘检查点必须保留它。发请求时适配器取出其原生内容，不把这个 DUNLIN 包装发给服务。存在不匹配协议的续接状态时明确拒绝。不可把删去签名的“纯文本历史”当作等价恢复，也不能跨模型复制这个状态来声称续聊兼容。工具调用仍使用现有 normalized ID 和 tool_call_id 配对；Ollama 的本地 ID 从系统随机源生成，恢复后沿用已保存值。

`model.metrics` 中 `request_bytes` 是交给传输层的请求 JSON 的 UTF-8 字节数，不证明整个请求已传到服务端。`response_bytes` 计传输层交给解析器的 2xx body 字节，包含 SSE/NDJSON 帧、但不含 HTTP 头；仅 `response_bytes_known=true` 时有这个测量意义。传输层不会将非 2xx 正文交给解析器，因此 HTTP 错误时该标志为 false，数值 0 不能理解为网络未收到正文。它们不是分词数，也不是完整网络流量。token 字段仅来自供应商 usage，未提供的字段不输出；缓存读取、缓存写入、reasoning 细分不能与已经包含它们的总数重复相加。Anthropic 仅当 uncached input、cache read、cache creation 都有统计时才给出归一化 input，总数还要求 output 已知。失败或取消可能没有最终 usage，未知不能记为零。`max_context_bytes` 仍是本地序列化消息/工具请求视图的资源边界，不是 token 上限或账单。

### macOS 开发版：输入超限和图片卸载

curl v2 对 HTTP 400、403、413、429 最多缓存 4,096 字节错误正文，只做本地分类，不进入流解析、用量、轨迹或界面。
**429 单独处理额度与限流，不触发以下恢复。** 400、403、413 必须传输完整且能解析为完整 JSON 对象。
优先取 `error` 字段，缺省时看顶层对象；按下列顺序判断：

1. **图片卸载**：`code`（缺省时看 `type`）等于 `IMAGE_OFFLOAD_REQUIRED`，或 `message` 含这个标记，返回 `DUNLIN_HTTP_IMAGE_OFFLOAD`。
2. **上下文超限**：`code` 或 `type` 匹配已知码（如 `context_length_exceeded`），或者 `message`（无字符串时看 `detail`）命中固定短语，如 `Input length exceeds the context length`。字符串形式的 `error` 也支持一组固定短语，如 `context-window-overflowed`。命中返回 `DUNLIN_HTTP_CONTEXT_LIMIT`。
3. **未识别**：沿用原 HTTP 错误处理。未知码本身不触发恢复，也不阻止独立的短语匹配。把带下划线的错误码嵌进普通提示不等于命中短语。上述文本匹配仅检查不含内嵌 NUL 且不超过 2,048 字节的字符串；畸形、超长或传输不完整的正文不能触发恢复。

模型适配器同时核对 HTTP 状态码和传输分类。桌面凭据传输层 `desktop/secret_transport.c` 对 403 另有校验：
可保留匹配的上下文超限状态，当前不保留图片卸载分类对应的 403 状态码。因此不能把底层的 403 识别写成桌面图片自动恢复保证。
运行时的两种回调和重发上限见[请求投影与恢复](runtime.md#请求投影与恢复)。

启用自动上下文压缩时，桌面可从被拒绝的请求生成较短的派生视图，并在当前模型步骤内发送一次。摘要请求禁用工具，原始聊天和已提交的工具回执保留。摘要触发单次请求时限，或 OpenAI Chat 兼容服务明确因输出长度限制截断摘要时，只要回合仍可继续，就丢弃未完成摘要并改用更小的分段。停止操作和回合总时限仍然生效。原失败请求、摘要和缩短后的请求分别记录实际用量。派生视图必须缩小。若缩短后的请求仍被拒绝、限流、连接失败或超时，回合保留该次请求的原因与已提交的回执。继续生成需要用户发起。普通自动重试不会重建已被拒绝的原上下文。

预测 token 与返回 usage 应分开使用：OpenAI 提供 `/v1/responses/input_tokens`，Anthropic 提供 `/v1/messages/count_tokens`，Gemini 提供模型 `:countTokens`；这些操作也需要匹配模型、工具定义、系统提示和多模态输入。DUNLIN 本轮只记录生成后 usage，未实现这些预估端点或本地模型 tokenizer。更短的 JSON、原生协议或 `previous_response_id` 都不能直接证明 token 更少；OpenAI 明确说明 response chain 的历史输入仍计费。[OpenAI token counting](https://developers.openai.com/api/docs/guides/token-counting)、[Responses 状态与计费](https://developers.openai.com/api/docs/guides/migrate-to-responses)、[Anthropic counting](https://platform.claude.com/docs/en/build-with-claude/token-counting)、[Gemini counting](https://ai.google.dev/api/tokens)

## 兼容服务和未实现范围（2026-11-05 官方资料核对）

- DeepSeek 兼容 Chat，但 thinking + tools 需要回放 `reasoning_content`，结束块可以同时含 usage；`insufficient_system_resource`/`aborted` 等结束不能当普通 stop。本实现不把厂商专用的 thinking 配置自动当作 OpenAI 标准。[DeepSeek reference](https://api-docs.deepseek.com/api/create-chat-completion/)、[thinking](https://api-docs.deepseek.com/guides/thinking_mode/)
- Qwen / DashScope 的 OpenAI-compatible 接口与原生 DashScope 是两套协议；native 的 `output.choices` 和 `X-DashScope-SSE` 未实现。模型对 required tool_choice、thinking 和 max token 参数的限制不同，不能只改 base_url 后宣称全部能力通过。[Qwen Chat](https://www.alibabacloud.com/help/en/model-studio/qwen-api-via-openai-chat-completions)、[流式工具元数据](https://www.alibabacloud.com/help/en/model-studio/qwen-function-calling)
- Mistral 的 Chat 层有相近 function/ID 形状，但结构块 content、错误结束、对象型参数等扩展不在本 Chat 文本子集内；真实 endpoint、模型和参数组合仍需实测。[Mistral Chat](https://docs.mistral.ai/api/endpoint/chat)、[工具回填](https://docs.mistral.ai/inference/conversations/function-calling)
- Gemini generateContent 使用 `contents[].parts`、functionCall/functionResponse 的对象参数、`usageMetadata` 和不透明 thoughtSignature；当前实现处理无 candidates 的 promptFeedback 阻断及 MAX_TOKENS/SAFETY/MALFORMED_FUNCTION_CALL 等，并把公开 thought 文本与签名分开。Google Cloud 的可选 `partialArgs/jsonPath/willContinue` 没有当作所有 Developer API 的通用流格式，Interactions 仍是另一套未实现协议。真实 Google 服务尚未验证。[generateContent](https://aistudio.google.com/api-reference/generate-content)、[Google API 总览](https://ai.google.dev/api)、[Cloud 工具流](https://docs.cloud.google.com/gemini-enterprise-agent-platform/models/tools/function-calling)、[Interactions 迁移区别](https://aistudio.google.com/docs/migrate-to-interactions)

Gemini GenerateContent 的运行轨迹将工具提示计入输入，将思考计入输出。缓存计数已包含在提示词计数中，并作为细分显示。合计优先使用服务商报告值。 [Gemini UsageMetadata](https://ai.google.dev/api/generate-content#UsageMetadata)

新增 `tests/protocol_unit.c`、`tests/protocol_responses_unit.c` 覆盖注入传输的字节级解析与负例；`tests/protocol_e2e.py` 使用仅 loopback 的固定 HTTP 服务，经真实 CLI 和文件工具检查写入、读取、回填、检查点与完成态恢复。fixture 的 usage 只能验证字段传递和统计逻辑，不能证明真实 token 节省、模型能力或云端兼容。真实 HTTPS、各厂商账户/模型及未执行的平台持续标为 unverified，最终测试输入和结果以本轮验证报告为准。


0.2.6 在已有会话中隔离失败回合，避免新问候继续执行旧请求。正式 Mac 配置的系统指令覆盖文件、工作目录和机器信息检查，实际执行仍逐次审批。修改配置后需要退出旧 CLI 并重新启动，才能加载新配置与二进制。Qwen 自动选择工具的能力由模型决定，显式 /tool 的单次纠正规则仍生效。最终模型、输入、失败及工具结果见本轮记录（本地记录）。


0.2.7 在已知非零退出时保存实际错误，允许模型提出一次纠正调用，重新审批。纠正成功后根据实际结果收尾，不再调用工具。第二次失败、文字替代调用或拒绝审批都会明确结束。执行可能有部分副作用，不能把非零退出解释为未执行。桌面适配显式传递 HOME，支持依赖用户目录的常规程序。

本轮先按 96 token 复验，再把正式 Qwen 请求 max_tokens 提高到 256，保留单并发和 8192 字节上下文。oMLX 实际采用请求上限，服务源码的优先级是 request > model settings > global（如有 OCR defaults 则插入模型与全局之间）。服务接收日志和更多真实任务在0.2.7 验收（本地记录）。重新启动 CLI 可加载新配置，已有会话保留。


0.2.8 修复长会话里具体调用纠正混入旧工具历史的问题。256 token、单客户端和原上下文上限下，Mac 与 Linux 的多轮、参数/执行纠正、审批前中断恢复和恢复后引用均有实际记录。连接终端的独立 resume 可重新审批尚未执行的提议，管道恢复拒绝审批。测试代理仅用于脱敏抓包，正式运行直接连接已配置的 oMLX。实测与复验（本地记录）。


0.2.9 的启动器每次默认不传 --session，由 C CLI 生成随机新 ID。不同 Shell 相互独立。显式 qwen-chat.sh --session ID --mac 才延续这个 ID，兼容旧的位置参数 ID。结果对象中的 session 字段可用于后续显式恢复。同一进程内的多轮仍共用它本次的新 ID。

工具结果后的运行库提示使用 system 角色，并明确限定最后一条实际 user 请求。过去的成功历史仍可供必要引用，运行库不伪造额外的 user 问题。旧会话问时间的对照、新会话隔离和显式续聊的实测见0.2.9 报告（本地记录）。


0.2.10 新增终端编辑、本地帮助/实际目录文件查询和 CLI 专属审批政策。默认只读命令可自动执行；未知/写入操作支持 y/n/a、回车默认值与本进程按工具授权。重启清除授权，显式恢复会话也不继承。正式 Qwen 配置额外启用已有 read_file / write_file 工具，工作目录挂载可写，写入仍须审批。具体边界和命令见 [CLI 说明](cli.md)。

## ESP32-S3 的 OpenAI 配置

S3 可使用 `/model set https://api.openai.com/v1/responses gpt-6.1-sol KEY`，随后 `/model effort low` 或 `/model effort xhigh`；`/model status` 不显示密钥。首次 HTTPS 需要正确 UTC；固件尝试读取无凭据 HTTP Date 校时，再执行完整 CA/主机名验证，操作员也可用 `/model time UNIX_SECONDS` 校时。HTTP Date 校时本身未经认证。模型配置含完整密钥与强度，以 v2 NVS 保存，兼容读取旧 v1；不写入固件。

此 MCU 适配器以 `store=true`、`previous_response_id` 保留任务内服务端上下文；每个新任务重置链，只有 completed 结果可派发工具。桌面适配器仍以 `store=false` 回放原始 output items，两者不可混为同一资源成本。S3 固定资源上限由 `dunlin-copilot/esp32/esp32/config/openai.json` 生成 Flash 常量，当前输出预算 4096 token、原始响应 65536 字节、归一化响应 8192 字节；每任务 120 秒、单次阻塞网络 I/O 最多 30 秒（多阶段请求仍受总任务期限约束）。指标中 request_wall_ms 包含连接/TLS/服务等待，不是纯模型生成耗时；未知 usage 不记作零。
