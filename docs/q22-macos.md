# macOS 本轮操作与验收

Command 和 Copilot 使用同一身份的数据目录。调用随包命令时指定 `--desktop-data DIR --identity ID`。目录、运行号、修订和回执取当前身份的最新值。不要复制另一个身份的数据或在命令行传密钥。功能编号见[双向核对表](../reports/q22/parity/MATRIX.md)，表中是改动前快照。

| 功能 | 操作和边界 |
| --- | --- |
| B08 审批 | 已许可工作区普通读写使用保存的“帮我审批”或完全授权。手动模式、显式强制复审、越界和高危动作仍受各自规则限制。在途收窄请从桌面权限菜单复制一次性命令，在终端和桌面核对目标。不能借此扩大权限。 |
| C02 排队消息 | `queue-list CHAT` 取回执和版本。`queue-show CHAT UUID RECEIPT VERSION` 在前台终端核对原文。撤回使用 `queue-withdraw` 和同四项参数。查看不发送消息。 |
| C05 在途计划 | `queue-live CHAT` 取 RUN，`plan-status CHAT` 取模式修订，执行 `--revision N plan-mode CHAT on RUN` 或将 on 换为 off。在终端确认，旧运行号失效。 |
| C09、C10 提醒 | 从聊天定时任务窗切换活动和暂停列表，可筛到期、查看历史、暂停和重新启用。暂停未来投递与停止当前聊天分开。 |
| E04、E08 模型 | 独立模型使用 `--revision N discover model:ID` 和 `--revision N provider-usage model:ID`。目录、用量和实际生成分别检查，服务商未提供的能力无法返回。编辑同一路由时留空保留密钥。临时错误先重试连接。 |
| E11 额度等待 | `quota-wait CHAT` 查询已保存的等待状态。关闭 Copilot 和其他写者后可用 `quota-wait-pause CHAT RUN` 停止自动继续。查询不访问供应商，不触发新一轮。 |
| F03、F04 记忆 | `knowledge-memory-from` 的末项 linked 随来源删除，independent 独立保留。`--revision N --stdin knowledge-memory-edit ID` 支持 4096 字节多行正文，独立终端确认。 |
| F06 知识索引 | 从“向量空间与维护”设置配额、分批清理过期向量或重新排队。降低配额不会删除有效资料。 |
| G01 工具 | `history-tool CHAT ID review` 在前台终端确认后核对参数与回执。效果未知时先检查实际结果，不能直接重放。 |
| H01 插件 | `plugin-config S P V show` 在前台终端确认后查看允许展示的配置。默认输出仍只有摘要。 |
| H07、H08 目录 | 签名目录导入支持 4 MiB，保留摘要及验签。社区索引可从桌面导入本地文件，导入索引不会安装包。 |

| N10 轨迹 | `trace-events CHAT SEGMENT review ID` 只复核指定事件已保存的内容。缺失、截断或已脱敏的部分无法还原。 |
| N11 社区来源 | `plugin-community-review ID P` 在终端核对索引来源和仓库地址。来自索引的声明仍需自行核实，查看不联网、不安装。 |

## 超时排查

整轮时限会覆盖模型、工具、等待和同步存储。只限制单次请求时，留空整轮时限。遇到整轮时限先看最后记录的步骤和工具回执。最近一步只能帮助定位，不能据此判断哪个操作独占了时间。首字节、流中空闲、单请求和工具超时分别排查。账单、认证、用户取消和需要审批的动作不能靠自动重试解决。
