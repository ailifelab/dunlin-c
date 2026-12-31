# 在 Command 和 Copilot 之间继续工作

以下操作适用于 0.4.1 开发版。先运行 `dunlin --help` 核对本机安装版本。把示例中的数据根、当前身份和聊天 ID 替换为实际值。先查询，不要为了重连删除数据目录或密钥。

```sh
dunlin --desktop-data "$ROOT" --identity "$PERSON" sessions
dunlin --desktop-data "$ROOT" --identity "$PERSON" permissions "$CHAT"
dunlin --desktop-data "$ROOT" --identity "$PERSON" chat "$CHAT"
```

## 日常审批

桌面对话的 `chat` 默认沿用当前聊天保存的模式。`request` 下普通写入需审核，`agent` 和 `full-access` 允许的工作区读写不会再次弹出工具确认。使用 `--terminal-approval` 会主动要求逐次复审。跨目录、上传、账号变更及不可撤销操作仍有独立限制。批准计划不授予工具权限。

在线脚本使用 `--chat-permissions followup CHAT REQUEST_ID PROMPT` 明确沿用保存策略。默认不带工具的脚本仍不执行工具。目标、协作和恢复命令也可显式传 `--chat-permissions`。恢复保留原任务的强制复审，提交前仍需核对恢复对象。重复的稳定请求号仅用于找回同一次提交。看不到回包时先运行 `request REQUEST_ID`，不要用新请求号重发。macOS 也可在“设置 → 命令执行环境”按请求号查看状态。

- `grant-list CHAT active` 和 `grant-show CHAT ID` 查询决定与执行结果。运行中仅用 `grant-revoke CHAT ID` 取消对应授权。已经发生的效果仍需检查。
- `permission-paths CHAT` 查询当前临时路径权限，`permission-revoke-paths CHAT` 撤销。需要原在线宿主。
- `grant-platform-show CHAT ID` 查看账号授权代次。`grant-stop-local` 只停本机，`grant-revoke-account` 还联系原服务商。两者都需核对代次及交互确认。远端结果不明时先查 `grant-attempts`。
- Linux 用 `shell-status CHAT` 查持久 Bash 设置。关闭会清理该聊天的终端，活动回合中禁止修改。需要独占写入时先结束对应宿主。

## 文件和历史

在桌面模式的 `chat` 中，`/last` 按本次打开聊天后取得的任务号读取结果，不会重新执行。退出后再打开同一聊天，用 `/history` 查看已保存的消息。若要核对某次写入，在已连接同一身份的 Command 中使用原来的 `request REQUEST_ID` 或 `status TASK_ID` 查询任务，再用 `actions CHAT` 和磁盘文件核对效果。不要重新发送写入指令来确认结果。

`project-references` 和 `project-preview` 可核对项目内文件和摘要。进入 `chat` 前传 `--reference RELATIVE_PATH SHA256`，仅首条新消息附带，发送前可用 `/clear-input` 清除。`/status` 和 `/history` 不消耗选择。文件失效会拒绝发送。

`attachment-list CHAT` 返回选择版本。`attachment-preview CHAT SNAPSHOT` 在终端核对。图片、二进制和已排队的附件在上传前另行确认，管道里的文字仅作正文。队列操作需带同一份回执与摘要。

| 目的 | 命令 |
|---|---|
| 保存可读副本 | `transcript-export-markdown CHAT NEW_FILE` |
| 保存可恢复副本 | `transcript-export CHAT NEW_FILE` |
| 先看标题与条数 | `transcript-preview FILE` |
| 恢复为新聊天 | `transcript-restore NEW_CHAT FILE` |
| 批量整理 | `session-delete-batch REVIEW` 需复核清单并两次确认，含归档聊天，跳过忙碌项 |

恢复仅带回问答文本，不执行历史工具，也不恢复授权。已保存副本可能包含私人对话，须存放在本人控制的目录。

## 模型和扩展

- 服务商下保留原有密钥时只编辑公开配置。遇到账户访问失败先检查密钥库是否可用，区分认证拒绝、套餐不足、限流和临时网络错误。不要将密钥写进参数或历史记录。
- `profile-pricing MODEL` 查询已有参考价，`profile-advice MODEL CHAT` 查看草稿估算。参考价不能代替官方账单。
- `plugin-commands` 列出受支持的公开操作。`plugin-run` 需按当前插件版本、摘要、参数和权限核对。原生页面仍在图形客户端中操作。
- 受保护的本机向量索引用 `knowledge-index-tick-bearer`、`knowledge-search-local-bearer` 和 `knowledge-memory-search-local-bearer`。凭据不可用时停止，不降级为匿名请求。
- macOS 的 `remote-host-list` 和 `remote-host-show` 查询登记，`remote-host-save`、`remote-host-remove` 要求版本和终端确认。登记不会发起 SSH 连接。

## 升级和在线查询

- `session-migration` 对应 Copilot 数据设置中的升级前副本。返回当前身份的升级类型、相对文件名、记录大小与文件是否匹配。它不会创建或还原备份。文件匹配不保证内容可恢复。
- Copilot 打开时也能使用 `plugin-catalog`、`plugin-community-list`、`skill-catalog` 和 `knowledge-index-settings` 查询本地数据。浏览不会新增来源。刷新和安装需要单独操作。
- `--revision N provider-check ID` 在明确无需认证时可与桌面写者共存。要查已存凭据时先确认系统密钥库可用，写者正忙时无需重配密钥。
- `--revision N profile-advice MODEL CHAT` 和 `--stdin --revision N history-budget CHAT MODEL` 分别估算已存草稿和标准输入。需要实时工具定义时请回到对应的 Copilot 聊天预览。

## 排查任务和模型

- 在 macOS 上运行 `command-environment-status` 可查看本次启动的 Command 能否使用已签名的本地助手。该操作不会执行项目命令。请用应用包内的 Command 诊断，独立副本的结果只代表该副本。
- `helper-list` 只列出目前可以领取的任务。请用 `helper-show ID` 查正在执行或已结束的任务。运行或取消要在交互式终端中使用 `--revision N helper-run ID` 或 `--revision N helper-cancel ID`。请求送达后再查状态，取消无法收回已发送的内容。
- 查看关联资料时用 `knowledge-graph-get ID` 和 `knowledge-graph-neighbors ID TYPE [LIMIT [CURSOR]]`。结果只含关系摘要。继续翻页时保留同一节点与关系类型。达到宿主上限时，空游标不代表已经遍历整张图。
- 在 macOS 上，已保存的官方 DeepSeek Flash 路线可以用 `--revision N profile-pricing-refresh MODEL`，确认后从公开目录更新参考价。该价格用于估算，不代表实际消费。
- macOS 聊天目标面板可填写阻断原因、清空、标记完成或运行目标。标记完成不会执行剩余步骤。若终端在审批时意外退出，先用 `recovery-inspect` 和 `history-tool` 查看记录。服务未给出续接许可时，请核对实际结果，避免重复执行。

[完整命令与参数](cli.md) · [跨端验收记录](../reports/q21/REPORT.md) · [通用 SDK 使用说明](agent-sdk-consumer.md)
