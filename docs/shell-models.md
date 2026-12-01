# Shell 模型与公开 reasoning

原生 `dunlin chat` 默认打印回答正文。`scripts/qwen-chat.sh` 现在同样默认正文，
不再隐式附加 `--events`。显式 `--json` 保留每回合一个
`{status,session,text}` 结果对象；`--events` 保留逐行 `{event,data}` 事件及末尾
结果对象。帮助、本地命令、审批和 reasoning 显示在 stderr。启动器的安装路径与
镜像版本不因此更新；新模型命令需要实际运行包含这些 API 的新 CLI。

模型公开返回 reasoning 文本时，普通输出标为 `[Reasoning]`；公开摘要标为
`[Reasoning summary]`。没有返回时不补造文本，不声称显示模型完整的内部思维。
`show_reasoning` 默认为 `true`，可在配置中设 `false`，或在交互提示符输入
`/reasoning off`；`/reasoning on` 恢复显示。该选项只控制公开展示，不删除供应商
续接所需的不透明状态。`--json` 仍只有终态结果，`--events` 可包含新增的
`reasoning.delta` / `reasoning.summary`。

| 交互命令 | 行为 |
| --- | --- |
| `/models` | 列出配置 alias、模型名、协议与当前选择，不列出 endpoint 或凭据 |
| `/model`、`/model status` | 显示当前 alias；status 保留为查询子命令 |
| `/model ID` | 在空闲提示符切换到已配置 alias |
| `/reasoning [on\|off]` | 查询或更改公开 reasoning 显示 |
| `/effort [default\|none\|low\|medium\|high\|xhigh]` | 查询或更改当前模型的 reasoning effort |

`dunlin --model ID ...` 和启动器的 `--model ID` 可指定初始模型。所有模型复用
同一个 Agent Loop、工作区、工具注册表与权限策略；切换不销毁工具适配器。
同步回合执行期间没有切换入口。错误 alias、错误 effort 或不支持的 effort
会明确报错并保留原设置，不请求模型。选项只改变本进程内存，不写回配置文件。
管道输入中的 `/model ...` 等文本继续作为用户消息，只有交互 TTY 才解释本地命令。

多模型配置示例（地址与模型名需替换为实际部署）：

```json
{
  "workspace": "work",
  "session_dir": "sessions",
  "show_reasoning": true,
  "active_model": "local",
  "models": {
    "local": {
      "protocol": "chat",
      "base_url": "http://127.0.0.1:8080/v1",
      "model": "local-model",
      "key_env": "LOCAL_MODEL_KEY"
    },
    "reasoner": {
      "protocol": "responses",
      "base_url": "http://127.0.0.1:8081/v1",
      "model": "reasoning-model",
      "key_env": "REASONING_MODEL_KEY",
      "reasoning_capabilities": ["none", "levels"],
      "reasoning_effort": "low"
    }
  }
}
```

`reasoning_capabilities` 是部署者确认的能力：`none` 允许显式关闭，`levels`
允许 low/medium/high。没有声明时只接受 `default`。这不是能力探测，也不保证
任意供应商或模型都支持这些选项；协议自身不支持的设置仍被拒绝。
`default` 不发送额外 effort 参数，不能解释为一定启用或关闭 reasoning。
`show_reasoning` 与模型是否生成 reasoning 是不同控制项。

没有 `models` 的旧配置保留原会话 ID 与单模型行为，alias 为 `default`。
使用 `models` 后，同一个公开 conversation ID 在每个模型配置下有独立的内部
存储 ID；映射绑定 alias、协议、模型名与 endpoint。首次选择新模型从空历史开始，
切换回去恢复那个模型自己的历史，不复制旧模型私有状态。变更上述身份字段也会
得到新的历史。相同模型配置下可用同一个 `--session ID --model ID` 跨进程续聊。
JSON 返回的 `session` 始终是可直接复用的公开 conversation ID。

将旧单模型配置改为 `models` 不迁移或覆盖旧 journal；旧 ID 的会话文件保持原样，
新命名空间开始新历史。公开 conversation ID 与模型身份随各会话检查点原子保存；
`sessions` 命令列出当前模型可恢复的公开 ID，可直接用于 `--session ID`，不会
把内部 ID 二次派生。权限授权仍只在当前进程内有效，不随任何会话恢复。

`tests/shell_profiles.py` 用独立 HOME、配置、工作区、会话目录和 loopback provider
运行真正的 CLI/Loop/工具/存储。它验证 shell 行为、协议适配接缝与确定性工具
结果；不证明真实模型能力、远程认证、部署成功或完整 DSH 兼容。

ESP32-S3 与电脑交互壳共用 `/help`、`/model`、`/model status`、`/models`、`/effort`、`/effort low`、`/effort xhigh` 的入口。S3目前仅保存一个模型配置，`/models` 查询这一配置；不虚构桌面多profile能力。S3的effort保存NVS，电脑只修改当前进程，永久默认仍由配置文件控制。S3继续兼容 `/model effort low|xhigh`；配网和GPIO等只在支持的设备出现，文件和进程功能只在支持的宿主出现。
