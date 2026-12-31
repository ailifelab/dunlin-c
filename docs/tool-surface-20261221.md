# 模型可见工具裁决表（2026-12-21 决策；macOS 开发版已实施第二版收敛）

依据用户 2026-12-21 决策与 DSH 固定 `dsh-v0.2.1-rc.3` 设计：
Agent 不需要大量专用封装，凡能通过命令行或文件系统完成的都不再单独做成模型工具；
只保留一个执行入口，以及用户体系、记忆体系和宿主注入能力。下表列出设计目标，**不是每个聊天实际可用的工具清单**。
实际范围还取决于宿主、工作区、工具策略和模型能力。当前实现见下文第二版，第一版仅保留演进记录。

## 保留（用户域 / 记忆域 / 宿主能力）

| 工具 | 归属 | 处置 | 说明 |
| --- | --- | --- | --- |
| `shell`（吸收 `exec`） | 唯一执行入口 | 保留并合并 | 默认工作区的文件读写、列目录、搜索、构建和网络抓取以它为入口；审批、风险、回执、输出上限、超时、取消、未知效果不重放在这一层实现一次。文件编辑冲突保护（文档一致性/哈希）移到这一层提供。 |
| `get_goal` / `create_goal` / `update_goal` | 用户体系（任务目标） | 保留 | 用户确认 `goal` 属于用户体系。 |
| `todo_write` | 用户体系（任务进度） | 保留 | 用户确认 `todo` 属于用户体系。 |
| `schedule_create` / `schedule_list` / `schedule_update` / `schedule_delete` | 用户体系（定时任务） | 保留 | 用户确认 `schedule` 属于用户体系。 |
| 记忆 / 知识检索与写入 | 记忆体系 | 保留 | 用户明确要求封装的记忆体系；实施时核对当前工具名与入口。 |
| 身份 / 用户资料 | 用户体系 | 保留 | 用户明确要求封装的用户体系。 |
| `web_search` | 宿主服务（需凭据/服务） | 保留（已裁决） | 无法由本地 shell 等价替代；仅宿主配置搜索服务且策略允许时暴露，按 DSH rc.3 查询/回执。 |
| `read_image` | 模型媒体输入 | 保留（已裁决） | 仅声明图片输入的模型路由且项目 ask 策略可用时暴露；其他路由/文本模型不提供，不隐式降级。 |
| `run_code` | DSH 兼容编排 | 保留（已裁决） | PTC/项目 PTC-only/兼容扩展启用时由 PTC 组件提供；不是文件读写封装，不计入旧封装。 |
| `workflow` / `agent_*`（`delegate_agent`、`list_agent_models`、`list_project_agents`、`send_agent_message`、`send_child_message`、`send_parent_message`、`interrupt_agent`）、`structured_output` | DSH 兼容编排 | 保留最小集合（已裁决） | 仅在协作委派、扩展工作流或父代理结构化输出契约下提供；子代理隔离、逐次审批与回执沿用统一策略，不额外扩张。 |
| MCP / 扩展插件声明的工具（含 Docker broker 工具） | 插件/宿主注入 | 保留（由插件声明） | 不属于内置工具收敛范围；审批与回执仍走统一执行语义。 |
| `temporary_path_access` | 宿主授权 | 保留（已裁决） | 属于临时路径授权而非 shell 可替代能力，不能由 shell 自行扩权。 |
| `read_chat_attachment` / `read_search_result` / `read_skill_resource` | 宿主附件/资源 | 保留（已裁决） | 涉及宿主私有存储与安全边界，不能简单用 shell 替代；按 DSH 资源读取边界保留。 |

## 删除或并入 `shell`

| 工具 | 当前来源 | 处置 | 理由 |
| --- | --- | --- | --- |
| `read`、`read_file`、`list_files`、`grep`、`glob`、`mkdir_workspace` | `desktop/project_files.c` | 删除 | 文件系统能力由 shell 完成；不再单独封装。 |
| `write`、`write_file`、`patch_file`、`edit` | `desktop/project_files.c` | 删除 | 不保留 `apply_patch`；文件编辑统一由 shell 完成，并发/冲突保护转移到 shell 层。 |
| `inspect_environment` | `desktop/project_files.c` | 删除 | `command -v`/`which` 等可由 shell 完成；程序路径与版本由 shell 检查。 |
| `http_get`、`web_fetch` | `dunlin-compact/runtime/runtime.c`、`desktop/project_files.c` | 删除 | 可由 `curl` 完成；网络目标与审批策略改由 shell 执行层约束。 |
| `exec` | `dunlin-compact/runtime/runtime.c` | 合并进 `shell` | 同一执行入口，不保留两套审批/回执路径。 |
| `job_start`、`job_status`、`job_output`、`job_cancel`、`job_list` | `desktop/background_jobs.c` | 合并/删除 | 目标是单一后台管理入口；目前还需要跨重启查询和取消，未完成合并。 |
| `echo`、`calc` | `dunlin-compact/runtime/runtime.c` | 删除 | 示例/冗余工具。 |

## 第一版实施状态（2026-12-21）

- 仅在模型工具清单含 `shell` 时过滤旧封装；无 shell 的配置（无工作区普通聊天、只读/受限策略、
  纯工具配置）保留其唯一的文件/网络入口。
- 模型请求发往服务商的工具清单已过滤 `read`/`read_file`/`list_files`/`grep`/`glob`/`mkdir_workspace`/
  `write`/`write_file`/`patch_file`/`edit`/`inspect_environment`/`http_get`/`web_fetch`/`exec`/`echo`/
  `calc`/`job_start`/`job_list`（`dunlin-compact/runtime/runtime.c` 的 `model_visible_tools`）。
- 默认 Compact 配置新增安装 `shell`，示例配置改用 `["shell"]`；系统提示改为用 shell 完成文件读写与检查，
  并说明 `xcrun`/`xcode-select` 在 App Sandbox 内不可用。
- 旧工具名仍在会话内保留检查/执行入口，用于读取旧会话、旧工具记录与现有回归套件；模型已看不到这些工具。
- 显式选择 DSH 兼容文件配置（`desktop_file_profile` / `dsh-rc3`）时，`tool_surface` 自动设为 `legacy`，
  仍向模型提供 DSH rc.3 兼容工具名（write/read/edit/patch 等），由桌面端配置覆盖默认收敛面。

## 第二版实施状态（2026-12-22）

- 默认收敛面在桌面装配层设置后，直接从源 schema 删除 `retired_wrapper_tool` 列出的旧封装
  （read/read_file/list_files/grep/glob/mkdir_workspace/write/write_file/patch_file/edit/
  inspect_environment/http_get/web_fetch/exec），不再只依赖请求前过滤；check/call 仍保留拒绝防线。
  DSH legacy（`desktop_file_profile=dsh-rc3`）、只读策略、无 shell 与 ptc_only 配置不设置收敛面，
  保留旧会话兼容工具入口与 DSH write/edit 执行。
- `shell`/`exec` 增加可选 `expected_sha256` 对象（工作区相对路径 → 当前完整文件 SHA-256，或 `new`
  表示应为缺失），最多 16 项；在审批前与派发前校验，不匹配、`new` 命中已存在文件、缺失文件却给哈希
  均返回 `file_version_conflict` 且不派发命令，覆盖并发写与失败不落盘。
- 2026-12-22 补充：声明了 `expected_sha256` 的 shell/exec 目标在命令执行前后读取文本（UTF-8 常规文件
  ≤1 MiB），实际改变后写入同一 `file_operations` 回退历史并结算；多目标使用唯一索引调用键，无变化不写，
  删除记录 `afterExists=false`。未声明目标或非文本/超限目标不伪造历史，保持原有工具记录。DSH 参考项
  （read_image/web_search/run_code/workflow/agent_*、structured_output 及宿主资源读取）按上表最终裁决保留。

### macOS 开发版：路由与后台作业

- `shell` 是默认的项目命令入口，不代表所有命令都在同一执行器运行。宿主可将可发现的单一 CLI 调用路由到 `host_exec`，登记主机的命令路由到 `ssh_exec`。审批绑定最终目标和参数，实际执行入口同步到新提案的原生续接块。项目命令仍受签名 App Sandbox 助手与工作树发布检查约束。
- `model_visible_tools` 不再统一过滤 `job_*`。macOS 的 `desktop/background_jobs.c` 在生成 schema 时省略 `job_start`，直接调用也不能启动；宿主代理提交的作业仍可通过 `job_list`、`job_status`、`job_output` 查询，具有效果权限时按策略提供 `job_cancel`。`waiting_budget` 仍需要查询入口。
- `workspace_inputs` 选择私有快照的输入，不增加访问权，也不能替代 `expected_sha256`。选区外的目录合并、`.tmp/` 写回限制及启动前拒绝的结算规则见[桌面命令设计](desktop.md)。

## 实施顺序与验收

1. 先改模型可见 schema 与提示词，删除/合并上表工具；保留旧会话与旧工具记录可读，不重放。
2. 把审批、风险分级、回执、输出上限、超时、取消、未知效果不重放集中到 `shell` 执行路径，删除按工具名散落的分支。
3. 文件编辑冲突保护在 shell 层实现，并补回归（并发写、哈希不匹配、失败不落盘）。
4. 用户域（goal/todo/schedule/记忆/身份）与 DSH 对齐项各自补参数与行为测试。
5. 在 macOS、Command、Ubuntu ARM64 GUI/Command 与 SDK 上按新工具面重跑权限三档、越界拒绝、取消/恢复、长任务与工具记录回归。
6. 旧台账证据保留在归档，不复用旧通过；新增专项按新工具面登记。
