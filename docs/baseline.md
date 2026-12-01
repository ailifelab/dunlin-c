# Dunlin C · DSH 基线与功能对照

本文记录固定上游版本及历次验证范围。命名、目录和可运行接口采用当前 Dunlin 组件名称；历史证据位于工作区外的冻结档案，不能作为当前构建的通过证明。

当前逐项功能行为验收遵循 [DSH 行为验收标准](dsh-behavior-standard.md)。旧库存标签、
下表的阶段记录以及新增模块存在，都不能代替固定原版与当前 Dunlin 的双边行为证据。

## 版本锁

本阶段延续望仔实际测试的 DSH 预发布版 `dsh-v0.2.1-rc.3`，Git commit 为 `1f81c047fc48fa190a683e469daa699857e9afe8`。望仔 `foundation/dsh/lock-tested.json` 和 `foundation/dsh/RESULTS.md` 指向这个提交。较早的 `foundation/upstream/dsh-ref.txt` 是一次 master 采样 `22ddee3792402c3e70ec5f86a63c3e3e895a2f60`。本次从官方 Git tag 重新检出，不混用两个源码树。[rc.3 发布](https://github.com/deepseek-ai/deepseek-harness/releases/tag/dsh-v0.2.1-rc.3)

2026-11-04 按官方 Releases API 的发布时间、官方 Git tag 对照核查。rc.3 发布于 2026-10-23，之后同系列的 rc.4 指向 `504a01a9578abc2c6f1fb896b1dc322c9fe24f66`，rc.5 指向 `b830ec950faba0a46dda564be3e2d854afed94f1`。较新的 0.2.2-alpha.2 指向 `f3803c96974ad4a94195fb97e5c637e9c2a3afe3`，查询时最近发布的 0.2.2-alpha.3（11 月 3 日）指向 `05b1cae8db6e674c5685101494d4eec24652424a`。上述均为预发布。本轮选择 rc.3 是为了与望仔已保存的实际基准可比，后续迁移需要重新生成对照清单及语义轨迹。[官方发布列表](https://github.com/deepseek-ai/deepseek-harness/releases)

| 对照输入 | 精确身份 |
|---|---|
| 根 pnpm 锁 | SHA-256 `911b049924e8256d8d6e684235cf935ca75b28fd0dd46f0c3b316a51c2cf5dc1` |
| DSH vendor/cordis | Harness 包 `@deepseek-ai/cordis@4.0.5`；上游 `cordis@4.0.0-rc.7`，commit `56b3d4f725681cf4556c1a8695a709cc3b6eed74`；实际 vendor Git tree `c4e609dedb77aa531776ddf71abd61aca062f46f` |
| DSH vendor/cosmokit | Harness 包 `@deepseek-ai/cosmokit@1.8.6`；上游 `1.8.1`，commit `16f6fc058ade66e8ac5da0033d35a8d0f279f544`；实际 tree `6279f7f28bed4d7906a87840e071c5d87f2c489d` |
| vendor 补丁清单 | 固定版本 `vendor/README.md`，SHA-256 `463f0475336df70f35805c60ea897b94d15cdd295595d8a50074dedd4555d311`；逐文件轨迹输入哈希见 `tests/cordis/source.sha256` |

DSH 以整棵 vendor 源码树交付这些修改。版本号相同的 npm 包也不能代替这个输入。vendor 日志的 1–5、7、10、16–17 包括打包、类型和文档变更；6 涉及 effect 设置/卸载重入、部分失败、子 fiber 所有权与异步清理；8–9、11–15、18–20、23 涉及 loader/include/HMR、持久写入和延迟配置；21 固定 logger exporter 的 disposer 身份；22 涉及 volatile config 判等与热更新；24 是 timer 本地化。C 内核测试采用已包含这些修改的官方源码。C 与上游在异步生命周期和重入上的差异另列于内核契约。[官方 vendor 变更逐项说明](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/vendor/README.md)

## HomeView 审计

输入目录为 `/Users/sherard/workspace/ailifelab/homeview`，独立维护目录为 `/Users/sherard/workspace/ailifelab/dunlin`。两处根目录审计时均无 Git 工作树。本阶段只读检查 HomeView，未向其中写入源码、构建结果或测试状态。已读取根 `AGENTS.md`，遵循其容器编译、隔离测试状态和证据分级要求。源码目录未发现针对本任务的项目 `SKILL.md`。范围基于 `foundation/docs/PROTOCOL.md`、`DSH-ADAPTER.md`、各模块说明及实际实现。

| 望仔输入 | 审计与处理 |
|---|---|
| foundation/core/wz_core.c、wz_tasks.c | C 状态机用 epoch/ID 拒绝迟到或重复结果；队列容量 8，ledger 64 项，能力白名单包括望仔专用的相机与设置接口。DUNLIN 延续有限资源和取消原则，用通用服务、每会话租约与工具策略实现，没有将设备权限表带入微内核。 |
| foundation/agent/main.cpp、TaskJournal.h | Qt 事件循环、stdin JSON、请求准入、取消和超时已可运行；C Agent Loop 另在 DUNLIN 的插件层实现。 |
| foundation/host/DshToolBridge.cpp、PluginHost.cpp | 原宿主负责子进程启动、输出校验和结果提交。独立 C 运行库从平台服务取得这些能力，望仔可在 Qt 侧调用公开 C 接口。 |
| foundation/dsh/real-todo-tests.mjs、c-bridge-real-tests.mjs、lock-tested.json | 实际运行过选定的 TS Cordis/todo/session 子集，也测试过 C 准入、磁盘提交与 pending 禁止重放。此次另运行固定源码的 Cordis oracle，对照新 C 事件与生命周期。todo 业务工具在 DUNLIN 仍属后续阶段。 |

## 核心机制与产品行为

“已完成”表示 Dunlin C 已有对应实现及当前证据；“部分完成”表示只有明确列出的
子集；“缺失”表示固定 DSH 版本存在而当前没有等价实现；“不适用”表示属于 DSH
的 JS/Electron 产品或市场生态，并非紧凑 C Runtime 的交付目标。“已验”仅适用于
列出的 C 行为及具体测试，验证域是 Docker Linux ARM64 和本地 deterministic mock。
0.2.0 另作 oMLX 实测，0.2.3 在 Docker 和原生 Mac 上实测了通用 shell。
执行证据（本地记录）“待实测”表示已有接入代码但相应
外部条件缺失。平台限制单列部署和操作系统前提。名称或用途相近不表示完整兼容。

| 官方功能域 | DUNLIN 本阶段与证据 | 仍待验证或后续范围 |
|---|---|---|
| Context、Scope、Service、Fiber | 已验。上下文隔离、父子插件归属、ABI 与精确版本查找、必需依赖激活/停用、可选服务、环检测、失败清理、可撤销句柄。见 kernel.c、tests/kernel.c。 | 上游 service isolation/intercept、Proxy、动态服务 readiness、异步生命周期与重入恢复后续。 |
| 事件分发 | 已验。五种模式的返回、启动顺序、等待、聚合错误、异步 next 包裹、veto、重复 next 与反向释放，以真实 Cordis 43 行轨迹逐字节核对。 | JS thisArg 过滤、内部调试事件、类型合并及事件观察生态后续。 |
| Boot、profile、bundle、配置 | C 静态插件根据配置装配；CLI 初始化、校验和列出装配，参见 tests/cli.py。 | 完整 YAML/!!js、补丁多层合并、动态安装、市场、HMR、volatile config 及 SDK/ACP profiles 后续。 |
| Agent 实例、请求、轮次与返回 | C 服务绑定 + 可替换 loop，支持单会话多轮、预算、取消、多工具回填。tests/agent_unit.c、model_e2e.py。 | 官方多 Agent 注册表、异步 inbox、可改写的 pre-step/request/turn-stopping、重试系列与完整 request/header 语义后续。 |
| Prompt、模型协议、stream | Chat Completions 普通/流式回复、SSE 拆帧、分片工具参数、ID 对应与协议错误有 mock。新增 Responses、Anthropic Messages、Ollama 原生适配及本地固定 HTTP 工具闭环测试，范围见[协议文档](model-protocol.md)。此前已用密钥引用连接本机 oMLX，实测 Qwen 文本和 Gemma 单 PNG 输入的流式工具闭环及恢复。历史记录（本地记录） | 新适配的真实厂商/模型、真实 HTTPS、其他模型和图像格式仍待验。DSH 深度思考/账户扩展、pi-ai、Gemini 原生、完整附件系统、精确输入 token 预估、压缩与路由后续；厂商返回 usage 解析不等于 tokenizer 或性能证明。 |
| Session、持久恢复、投影 | C 会话状态在步骤边界持久化，临时流式 delta 独立。中断后检查 pending 和结果未知状态，参考 tests/model_e2e.py。 | DSH 完整 append-only SessionEvent、跨进程订阅、官方 JSONL 格式与投影、分支、修剪和迁移后续。 |
| Tool registry 与执行 | schema 供模型调用，check 验参、permission 审批、call 执行、结果 ID 回填、bounds 与 durable pending 有测试。C 工具包括 echo、calc、read_file、write_file、exec、受限的公开 HTTPS `http_get`，以及显式启用的 shell。`http_get` 仅执行无凭据、无重定向、有大小/超时限制的 GET，并拒绝本地和私网目标；shell、执行和写入仍按原策略审批。0.2.5 支持在明确指定工具且首个提议漏调时纠正一次，Linux 及原生 Mac 验收见实际结果（本地记录）。 | 官方 tools/pre-execute→monotonic guards→execute→project→post-execute→finalize→frozen result、extra context FIFO、PTC 调用和 UI projection 均待移植。 |
| 文件、子进程和审批 | Linux 平台用工作区目录 FD、路径分量检查、受管进程和参数绑定审批；见 dunlin-compact/platform/tools.c 和资源/故障用例。 | 完整 OS sandbox、Landlock、凭据域、SSH、跨平台 PTY、背景作业及官方 shell 语义后续。工作区约束只适用于受控文件工具。 |
| 外壳与集成 | C API、静态运行库、CLI 一次性及交互式任务、恢复与机器输出；嵌入样例与测试见 tests/embed.c。 | 原生 Mac ARM64 已单独验证 CLI 和本地任务，ESP32、Jetson 实机未验证，Node/Python 宿主、图形 UI、Electron、Web RPC、SDK 与 ACP 后续。 |
| 扩展与应用 | 完整下钻清单见 `dsh-inventory.csv`。 | MCP、subagent、workflow、plan/goal/todo、skills、搜索、浏览器/计算机操作、遥测、模型市场、持久 shell、计划任务与全部产品 UI 等按固定版本追踪。 |

固定产品语义以这三份文档为锚点。官方对工具执行、持久事件和实时事件有独立契约。[架构与 turn flow](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/architecture.md) · [Cordis 入门](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/cordis-primer.zh.md) · [工具执行流水线](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/tool-execution-pipeline.md)

## 完整库存的读法

`docs/dsh-inventory.csv` 列出固定版本 `pnpm-workspace.yaml` 所选 **366 个工作区包**（包括 packages 下 343 个、9 个 vendor 包、5 个应用以及原生、站点、测试及 Python 运行依赖分发），另列 Python SDK。第二层来自官方生成的清单，覆盖 **73 个包与工具名组合、1 行工具别名、99 个能力服务、82 个已声明 Harness 事件**。同一工具名由不同插件提供时保留多行。上游生成器用默认配置或声明的必选配置，因此动态 MCP 服务器可以在实际运行时增加其他工具。非 Harness 的第三方事件字符串、测试 fixtures 和平台包内私有依赖不作为产品功能计算。

CSV 的 `C_SUBSET` 指 DUNLIN 有相关 C 能力，参考最后一栏定位实现；完整官方 schema/行为仍以基线为准。`DEFERRED` 是后续阶段。`PLATFORM` 对应已有平台前置条件但本次没有实施的官方部分。真实模型、可靠性、原生系统的验证状态另按上表和实际运行报告区分。官方事件名即使有语义相近的 C 通知，仍以“后续”登记，避免把名称和负载的任何相似点算成 wire 兼容。[包边界](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/pnpm-workspace.yaml) · [工具参数与别名](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/tool-catalog.md) · [能力服务](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/capability-seams.md) · [事件及其生产者/消费者](https://github.com/deepseek-ai/deepseek-harness/blob/1f81c047fc48fa190a683e469daa699857e9afe8/docs/event-producer-consumer.md)

2026-11-17 任务进度子集：已读取固定版本 `tool-todo` 与 `ui-tool/todo-row.tsx` 并在独立 C 可选组件实现三态整表更新，桌面共用持久消息投影。语义差异、宿主接入及本轮证据见 [任务进度](agent-task-progress.md)；这不是完整 DSH session event wire、历史 diff 或计划模式交付。旧表的后续范围仍保留，具体 todo 子集以本条和库存注记为准。
