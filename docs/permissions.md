# 聊天工具权限

聊天输入区的权限菜单按聊天保存，由共享 C 数据域持久化。新聊天默认为“请求批准”。
模型、提示词和工具返回内容不能改变权限。正在执行或有未结束检查点的回合不能切换权限；
应先停止并处理原回合，避免恢复时静默提升权限。

| 模式 | 只读操作 | 工作区文件修改 | 其他需要审批的操作 |
| --- | --- | --- | --- |
| 请求批准 / `request` | 无需审批 | 请求用户批准 | 请求用户批准 |
| 帮我批准 / `agent` | 无需审批 | 校验通过的 `write_file`、`patch_file` 自动批准 | 不确定的命令、插件等仍请求用户批准 |
| 完全访问 / `full-access` | 无需审批 | 跳过普通审批 | 跳过普通审批 |

“完全访问”保留项目工具限制、参数与路径校验、受控文件历史、工作区隔离和破坏系统操作的
硬性拒绝。它不授予系统管理员身份，也不能代替 macOS 钥匙串、相机等系统授权。
“帮我批准”当前使用确定性的本地策略适配器；这里没有声称另有一个模型替用户审查任意命令。

文件读取、文件列举等明确的只读工具无需审批。POSIX 命令还使用共享的
`dc_readonly_command` 规范化组件，识别固定系统程序和允许的字面参数，例如 `pwd`、
`date`、`uname`、常用 `ls` 以及受限 GET 形式的 `curl`。实际执行规范化后的固定路径命令，
避免 PATH 中的同名程序改变含义。命令替换、重定向、控制运算符、不支持的选项或未知
程序无法据此证明只读，在前两档仍需审批；不能只凭命令文字看起来像读取就免除审批。

macOS Copilot 的工作区 `shell` 和 `exec` 需要已配置的 Dunlin 来宾，判定为只读的命令也受这一条件约束。
来宾不可用时，执行入口会报告原因。受控文件工具仍按聊天权限和工作区范围运行。

## 公共接口

- `permissions.get`：`{"op":"permissions.get","chat":"<id>"}`。
- `permissions.set`：`{"op":"permissions.set","chat":"<id>","mode":"request|agent|full-access"}`。
- 接口通过 `dc_workspace_request` 使用，与其他桌面 C 接口相同，必须遵守宿主队列与单写入者租约。
- 通用模式解析和授权仍使用 `dunlin_permission_mode_parse`、`dunlin_permission_authorize`；
  Command 的 `--permissions` 和 `/permissions mode` 使用同一三档定义。
- POSIX 命令分类在 `dunlin-compact/platform/readonly_command.c`，公开头文件为
  `include/dunlin/compact/readonly_command.h`。它只依赖 json-c 和 POSIX，不依赖桌面窗口、
  应用目录、账户、凭据或 libedit；望仔宿主可直接使用此接口。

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
