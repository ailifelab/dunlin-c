# DSH 行为验收标准

用户要求是功能行为对齐、组件可以拆装。代码目录相似、工具同名、编译成功、模型
说“完成”、一次演示成功，都不构成等价验收。本标准取代旧库存中的完成度解读，
不改写旧报告的实际结果。Ubuntu 布局与交互仍以已批准的 macOS 客户端为参照。

基线固定为官方 `dsh-v0.2.1-rc.3`，commit
`1f81c047fc48fa190a683e469daa699857e9afe8`。重新验收时须按这个提交核对源码、Git blob 和文件哈希。
源码只作为参照；不得把另一套 JS Agent 或配置存储塞进 GUI。

## 每项如何验

行为矩阵 `validation/dsh-behavior.json` 为旧库存的每一个限定引用保留独立 ID，
包含上游源码、上游测试文件、候选 C 组件和验收状态。622 个引用分别是 366 个包、
73 个工具注册、99 个服务、82 个事件、一个宿主和一个别名；它们并非 622 项独立功能。
2008 个静态测试文件只是定位索引，动态测试仍需运行后枚举。候选映射未经行为审查，
不能视为“已移植”；旧 `C_SUBSET`、`DEFERRED` 标签只保留历史含义。

每项首先确定真实边界，再具体化以下检查。没有权限、取消或恢复语义的纯构建包，
须用其源码和边界说明不适用；不能机械造出一套不存在的运行时测试。发布范围排除
也不能写成行为相同。

| 维度 | 必须保留的观察 |
|---|---|
| 参数与默认值 | 相同入口的 schema、必填项、缺省值、未知字段、Unicode、错误输入；不能在上游注册层验参而仅比较 C 内部函数 |
| 成功 | 相同输入、模型响应、时钟、初始文件及策略；比较结构化结果、公开事件顺序、文件/进程实际效果和持久状态 |
| 失败 | 错误类别、已完成的部分、未知副作用、用户可见说明及允许的下一步；不能吞错或伪造自然语言成功 |
| 权限 | 每档下相同操作是否执行、拒绝是否零副作用、参数改变是否重新审查；审批绑定具体效果，进度文案不能授权 |
| 取消 | 请求前、流式期间、工具执行及等待审批期间取消；子进程退出、窗口和回调寿命、恢复状态 |
| 恢复 | 在持久提交边界中断、重启、分支或重载；结果未知不重放，保持顺序与配置来源 |
| 边界 | 原版和宿主真实的大小、分页、编码、超时与预算限制；差异先记录，不能放宽断言求绿 |
| 宿主 | GUI、Command 共用核心与配置；独立宿主以注入接口链接同一组件源码，验证脱离 Dunlin 应用后仍能工作 |

对照记录必须包含可复现输入、官方原始实现的观察、Dunlin 的观察、命令/退出码、
环境、源码与产物身份、实际副作用及限制。可显式归一化随机 ID、时间等非确定字段，
但不得丢掉审批对象、事件顺序、错误、私有续传约束或实际效果。对当前 Todo 数值
子集采用逐行结构化 JSON 精确比较；其他工具的事件/副作用须使用相应观察器，
不能将这个数值比较器冒充整个 Agent 的验证器。

## Agent 必测场景

下表是当前产品优先验收场景，不是完整 DSH 清单的替代品。每个场景都要关联矩阵
条目和实际原版测试；原版成功而 Dunlin 失败时先保留双边负例，再修公共组件。

| 场景 | 验收输入与结果 | 原版参照 / Dunlin 入口 |
|---|---|---|
| 工具闭环 | 固定模型先发说明、再读文件、据结果决定下一步、最终自然语言总结；核对调用 ID、顺序与实际内容 | `core/agent-loop/tests/loop.spec.ts`；`plugins/loop.c`、`tests/agent_contracts.c` |
| 命令失败后的继续 | 环境没有 `python` 但有 `python3`；首条失败后模型必须收到真实错误并能改用可用解释器；不能硬编码假回复 | `core/agent-loop`、`shell/tool-bash/tests/tools.spec.ts`；`tests/model_e2e.py`、真实模型桌面任务 |
| 文件与项目根 | 同一项目读现有 README、列 docs、分页、非 UTF-8、缺失文件、越界/符号链接；比较工具契约与安全策略差异 | `fs/tool-fs/tests/{tools,integration,read-image}.spec.ts`；`desktop/project_files.c`、`tests/desktop_file_pages.py` |
| 编辑的真实效果 | 精确匹配、匹配不存在/多处、旧内容被他人修改、写失败、批准后落盘、拒绝不改文件 | `fs/tool-fs/tests/tools.spec.ts`；`modules/file_history`、`tests/desktop_file_history.py` |
| 工具执行管线 | 验参、单调 guard、审批、执行、投影、后处理、最终冻结；各阶段故障不能生成重复效果 | `docs/tool-execution-pipeline.md`；`tests/agent_execution_observation.c`、`tests/agent_contracts.c` |
| 三档权限 | 只读、项目内写、项目外写、含写入的 shell、网络、参数变化、拒绝与取消逐项对照 | `interaction/permission-presets/tests/permission-presets.spec.ts`；`modules/agent_policy`、`tests/agent_tool_policy.c` |
| 重试与断线 | 连接前失败、流式半途断线、429/403、模型工具参数分片损坏；区分可重试与有未知效果 | `llm/llm-retry/tests/{retry,transport-recovery}.spec.ts`；`tests/model_unit.c`、`tests/model_e2e.py` |
| 取消与恢复 | 取消等待模型、等待审批、运行命令；提交前后崩溃；重新打开不重复执行 | `core/agent-loop/tests/cancel.spec.ts`、`session-format-v3-to-v4/tests/interrupted-turn.spec.ts`；Agent/桌面恢复回归 |
| 任务进度 | 空列表、三态、重复项、并行策略、更新顺序、持久恢复、真实 UI 展示；进度不是批准 | `todo/tool-todo/tests/*.spec.ts`、`client/ui-tool/tests/todo-*.spec.*`；`modules/agent_progress`、`tests/desktop_agent_progress.py` |
| 模型与会话 | 同一 provider/model 在 GUI 和 Command 的协议/参数相同；切换保留历史、不泄露私有续传数据 | `api/session-controller/tests/session-models.host.spec.ts`；公共 provider 配置与桌面切换回归 |
| 用户反馈 | 当前步骤、工具结果、失败原因、最终答复直接可读；JSON 仅在详情；长回复、代码表格不撑开窗口 | 固定 DSH UI 行为与批准的 macOS 布局；GTK 真控件/流式/原生桌面验收 |
| 可拆装 | 相同组件源码在独立宿主注入路径、凭据、传输、审批；GUI 不另写 Agent，插件不强绑产品路径 | `docs/reusable-components.md`；独立 C 宿主、实际 GUI/Command 集成分别记录 |

上述路径中省略的上游前缀是 `packages/`，Dunlin `plugins/loop.c` 位于
`dunlin-compact/`。列出已有测试不表示本轮已执行，更不表示已与原版双边对照。
真实模型的任务完成率与确定性协议回归须分别记录；不能用提示词保证模型会重试，
也不能在工具已失败时由 UI 制造完成通知。

## 已知差异和状态

目前没有证据证明完整 Agent 或完整 DSH 产品等价。矩阵保留未验状态。已完成的双边
子集仅是 Todo 的 36 组 schema 合法值的规范化、计数和并行策略：执行固定源码的
原始方法与独立 C 组件，结果一致。注册验参、持久 append、取消、恢复及整个工具
仍未由这次对照验证。

已有明确需要继续检查的差异：文件工具的相对路径/分页与原版接口不同；持久 shell
是否被实际默认 Agent 装配不能由模块存在推定；原版 Auto 有审查器及独立 sandbox/
approval 旋钮，不能只凭“三档”名称认定一致。用户要求只读不弹窗是需记录的明确
策略，不能把它伪装成原版所有模式的行为。

Ubuntu 通用页的发送键、通知和公开摘要设置已在 ui27 补齐；公开摘要使用同一个 C
投影和公开事件，真实拼音输入及 GNOME 通知已有单独验证，见
ui27 跟进报告（本地记录）。
这些宿主验收不构成 DSH 逐项等价：公开推理的扩展插槽等仍需独立对照，不能用
通用页修复覆盖整个产品差距。当前
发布仍排除 AI 语音/视频通话；可选功能、其他宿主和上游生态继续保留在矩阵，
不能据此宣布整个 DSH 已对齐。

## 检查命令

以下命令需要维护者本地行为矩阵、固定源码清单和成对的对照轨迹。2026-12-15 清理历史台账后，
0.4.0 的发布证据仅供复核 macOS 分发。再次检查 DSH 行为前须恢复完整输入或按锁定的基线重新采集。

`python3 -B scripts/check_dsh_behavior.py` 检查清单、证据身份及已记录的精确数值对照。
`--ready` 会因未验条目失败；`--only FACET-ID --ready` 只允许声明该子集。
`python3 -B tests/test_dsh_behavior_gate.py` 检查门禁会拒绝缺项、空轨迹、身份变化等
坏数据，它不是运行时验收。项目要求账本仍由 `scripts/check_validation.py` 管理。
恢复上游源时按归档成员哈希核验，不重新下载
某个“最新版”覆盖固定预期。
