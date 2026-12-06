# macOS 多用户身份与数据域

本页记录 2026-12-06 的身份切换范围。身份目录与部分切换流程已有实现；本轮补齐的
跨身份拒绝、Compact owner 接线与逐人清理仍需源码检查和真实原生客户端证据。
文档成文不表示这些验收已通过，也不修改 [发布范围](release-scope.md) 的门槛。

## 身份模型与边界

`modules/identity/identity.c` 提供本地身份目录，公开接口在
`include/dunlin/identity.h`。宿主传入当前 OS 用户拥有的私有根目录；目录写者持有
独占租约，调用由宿主串行调度。它是同一 OS 账户内的资料域分离，不是对敌对 OS
用户的认证机制。模型和插件不能自行选择或声明当前身份。

| 项目 | 现有约定与本轮要求 |
| --- | --- |
| 身份 ID | 1–64 个 ASCII 字母、数字、`_`、`-`；不使用名称作为凭据 |
| `local` | 沿用宿主传入的数据根，兼容原有本机身份 |
| 其他身份 | 数据目录为宿主根下的 `Identities/<id>/` |
| `person` / `shared` | 都是可手动切换的独立资料域；类型不授予跨域访问 |
| `members` | `reserved: robot platform routing`；仅保留字段，不启用家庭路由 |
| 移除 / 恢复 | 目录中的隐藏标记变化，不等同于删除会话或清理凭据 |

当前代码将 `shared` 标注为“家庭共享空间（路由功能未启用）”。成员列表不代表个人聊天、
知识或凭据已经共享；本轮不增加成员路由、投递接口或 mailbox 集成。只有未来机器人
平台保留家庭路由方向，其他平台不开放入口；该未来方向本轮也不实现。
**members不得作为授权依据**：它不授予读取成员数据、代审批或切换到成员上下文的权限。

## 数据域与拒绝语义

| 数据 | 当前接口边界与验收要求 |
| --- | --- |
| 聊天、运行、工具记录 | `dc_store` 按身份目录打开；受信宿主在 turn 前绑定当前 owner；读取还需核对当前 principal |
| Compact 检查点 | `dunlin_set_session_owner` 为 idle-only，runtime 复制 token；通用 `dunlin_turn_for_model` 可派生 person/profile 会话域，桌面自定义适配器另有边界 |
| 知识、记忆、检索 | `dc_bind_identity` 将物理 store 绑定 principal；绑定不一致失败，不允许重标旧数据归属 |
| 模型配置与凭据 | 配置来自当前身份；Keychain 访问组和条目引用还需独立的身份授权，目录分开不能证明凭据隔离 |
| 草稿与附件 | 切换前将原身份草稿保存完毕；切换后清空内存投影与附件队列，读取目标域 |
| 插件投影 | 关闭旧入站服务，清空页、客户端和权限投影，按目标身份重新装配 |

旧无 owner 检查点归属未知，不得自动归入当前身份；owner token 必须来自受信宿主，
不能由模型参数、共享成员字段或可见进度消息提供。既有 epoch 与单写租约保持不变。

跨身份读取须返回明确错误码，不能用成功的空列表掩盖越权。本轮需分别实测聊天、知识
与凭据入口；现有绑定 API 的失败也不能替代这些入口的拒绝证据。不存在的本域资源与
已识别的跨域请求需区分，同时不得泄露另一身份的内容。

当前新增的受信宿主入口包括 `dc_read_identity_view`、`dc_identity_knowledge_call` 与
`dc_identity_access_error`，在读取前核对物理 store 的持久 owner 与宿主提供的 principal。
不匹配返回 `identity_access_denied`，缺失绑定返回 `identity_not_bound`，存储读取失败返回
`identity_storage_error`。这些入口不会搜索其他身份目录来判断任意未知资源 ID 的归属，
本域中不存在的裸 ID 仍按缺失处理，不能将这一限制写成已覆盖所有跨域请求。

原生模型凭据路径在读取 Keychain 前通过 `dc_identity_credential_check` 核对当前数据域
已提交的 model/provider 注册表。未知引用返回 `identity_credential_denied`，Swift 调用
失败显示身份凭据拒绝；这只证明引用准入，不提供 OS 用户认证，也不读取凭据内容。
当前注册表中的引用仍由受信宿主管理，不能把同一 Keychain 访问组当作身份授权。

## 切换语义

macOS 的 `Platform/IdentityStore.swift` 负责用户触发的切换。当前代码流程为：

1. 活动回合或任务存在时，提示停止活动并等待结算；停止未确认前不提交切换。
2. 保存原身份草稿、设置，等待草稿队列写完，取消旧本地索引与查询。
3. 先打开目标 store、绑定 principal 并载入配置；失败时保留原身份。
4. 以预期 epoch 提交 `select`。过期或目标不可选时返回
   `identity_missing_or_stale_epoch`，不强行覆盖选择。
5. 成功后替换 store 与数据根，更新 epoch，失效旧聊天、项目、知识检索、插件、草稿、
   附件和运行投影，再载入目标身份的项目、配置和索引。异步结果需核对 epoch 或请求标识，
   不能把旧域结果写入新页面。

本轮还在原有重置链中失效延后修改、跟进消息编辑、凭据恢复、待发输入、计划唤醒与
持久 Bash 偏好，重置授权和回执分页状态。上述是代码流程核对，真实切换后所有投影
是否正确重载，仍需原生验收。

身份目录 API 还会返回 `missing_epoch`、`invalid_identity`、`invalid_member` 等明确
错误。它们是目录操作错误，不等于跨身份数据读取已被拒绝。

模型凭据普通读取禁止交互，设置页才允许显式授权，细节见 [权限与模型凭据](permissions.md)。
既有 `clearLegacyModelCredentials()` 是无缓存实现的空 hook，不能仅凭该调用宣称已清理
或隔离 Keychain 条目。本轮需核对当前身份凭据引用与拒绝路径，并在真实切换后验证。

桌面当前经 `dunlin_turn_with_coordinator` 使用自己的 SQLite 会话适配器，未经过通用的
`dunlin_turn_for_model` 存储派生路径。因此，turn 前设置 session owner 不会自动重映射
桌面聊天 ID，也不替代桌面 store、读取和凭据边界的校验。

## 桌面逐身份清理与 Compact purge

macOS 设置页新增“清理当前身份的会话…”入口：预览当前身份完整聊天目录，逐项调用
既有 `chats.cleanup.preview`，确认后通过 `deleteReviewedChats` 与
`dc_delete_chat_preserving_memories` 删除审阅过的聊天、草稿和专属附件。
存在活动会话、未决效果或身份 epoch 已变化时仍受原有守卫限制。

这一流程保留独立记忆、项目文件、凭据配置及其他身份数据，不撤销已执行工具效果。
删除不是全部原子提交；部分失败会报告已清理数量，要求重新预览后再处理剩余项。
它使用桌面 SQLite 数据域，不等同于下面的 Compact POSIX 检查点清理。

`include/dunlin/compact/runtime.h` 已声明 `dunlin_preview_session_purge` 与
`dunlin_apply_session_purge`。宿主须确认当前 person，以 preview 返回的 token 审阅
检查点、临时文件及未解决文件数量；执行时提供唯一请求 ID 和原审阅 token。

- 旧 token 返回 `DUNLIN_SESSION_PURGE_STALE`，不得删除。
- 忙碌返回 `DUNLIN_SESSION_PURGE_BUSY`；未完成的持久清理意图使普通访问保持忙碌。
- 恢复必须使用原 person、请求 ID 与 token，不能创建新的清理请求掩盖未结算操作。
- 已完成重试返回 `DUNLIN_SESSION_PURGE_ALREADY_COMPLETED`；存储错误、恢复要求与
  不支持分别保留其 `DUNLIN_SESSION_PURGE_*` 状态。

清理覆盖该 person 的已审阅 Compact 快照，不等于删除桌面聊天、知识、Keychain 或
宿主备份，也不能代替身份目录的 remove。原生预览、确认与执行链路须另行真实验收。
尤其不能将通用 POSIX store 的 purge 接口当作已清理桌面自定义 SQLite 会话的证据；
桌面逐人清理的实际覆盖范围须由其端到端执行结果单独确认。

## 本轮验收边界

本页已对照 G2 最终源码清单核对公开 C 接口、identity 模块、读取边界和 macOS 切换及
清理代码；C/SQLite 子集检查与 Swift 类型检查不能代替父代理的标准 Xcode Debug
真实运行。需保留身份 A/B、候选身份、实际错误码以及
切换前后聊天、知识、凭据、草稿、附件和插件投影的证据，不记录凭据内容。

普通对话、输出上限自动续跑、工具失败一次/三次、三档权限弹窗与跨身份隔离都不能由
文档或夹具验收代替。本页不宣称这些运行检查通过；已有真实失败与尚缺条件继续保留，
以维护者的当前验收账本及原始报告为准。
