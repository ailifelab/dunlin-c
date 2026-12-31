# macOS 语言包

## 使用

用 Xcode 打开 `dunlin-copilot/macos/DunlinCopilot.xcodeproj`，在 `DunlinCopilot` 方案中选择 My Mac，按 ⌘R。进入「设置 → 通用 → 语言」。默认跟随系统，选择后保存在当前身份的 `general.language`。可切换已打开的设置和工作区，草稿保留。选择「跟随系统」可撤销手动选择。修改系统首选语言后，可重新启动以重新读取系统列表。

| 显示名称 | 配置值 |
|---|---|
| English | `en` |
| 简体中文 | `zh-Hans` |
| 繁體中文 | `zh-Hant` |
| Español | `es` |
| 跟随系统 | `system` |

英语只有一个选项。旧的 `en-US`、`en-GB`、`en-AU` 配置、参数和环境变量都可继续使用。读取时统一识别为 `en`，不主动改写已有文件。再次保存语言时使用 `en`。界面语言与听写的识别地区分别设置。

Command 的临时覆盖只对当前进程生效。选项写在命令前面。

```sh
dunlin --language en --help
DUNLIN_LANGUAGE=es dunlin --help
dunlin --lang zh-Hant --help
```

按以下顺序决定语言。

1. 命令行 `--language` 或 `--lang` 优先，其次是有效的 `DUNLIN_LANGUAGE`。命令行语言参数重复或值非法报错。显式指定 `system` 时按终端环境解析。
2. 同时指定 `--desktop-data` 和 `--identity` 时，核对当前身份后读取该身份的偏好。保存的 `system` 或未设置的值与 Copilot 一样使用 macOS 首选语言顺序。
3. 独立 Command 使用首个非空的 `LC_ALL`、`LC_MESSAGES`、`LANG`。均未设置时读取 macOS。系统标签支持地区、脚本和 POSIX 编码后缀。例如 `zh_HK.UTF-8` 匹配繁体中文，`zh-Hans-HK` 匹配简体中文，`es-MX` 匹配西班牙语，`en_GB.UTF-8` 匹配英语。无可用匹配时使用英语。

要用 Command 保存偏好，先关闭该身份的桌面写入端，使用同一身份的最新 `revision` 和 `etag`。审阅并确认提示，旧值失效后需重新读取。以下变量由当前用户指定，不要用真实数据做回归测试。

```sh
dunlin --desktop-data "$DATA" --identity "$IDENTITY" settings-show
dunlin --desktop-data "$DATA" --identity "$IDENTITY" --revision "$REV" settings-set "$ETAG" language es
```

## 生效范围

- 界面、终端提示和可识别的内置诊断使用对应语言包。身份名、输入原文、已存消息、模型与第三方插件的输出、未知诊断和文件路径保留原文。JSON 字段、命令语法、授权键、原始回执和历史导航标识保持稳定。
- 任务总结由两端共用的 C 层生成。新答复先格式化系统生成的状态、变更、验证结果和后续处理，再附上模型正文。切换语言不会重写已保存的聊天。工具返回的文件名、数字和不认识的内容不做全文替换。
- 桌面新请求会携带默认回复语言，用户明确指定的回复语言优先。旧请求沿用已有快照。实际回复由模型生成。修改语言会改变提示和预算，旧费用建议需要重新预览。已经运行的独立后台服务使用其自身配置，重启后可重新载入。
- macOS 隐私提示按系统选择的应用语言读取 `*.lproj/InfoPlist.strings`，不由窗口内的选择器实时切换。运行时没有在线翻译、脚本下载或任意语言包路径加载。

## 维护

在 [catalogs/languages](../catalogs/languages/) 单独编辑语言包。英语、简体中文、繁体中文和西班牙语各自提供完整且一致的键集合。新增用户提示应直接使用稳定键，避免根据展示文案判断状态。

- Swift 使用 `appText`，参数为 `{0}`、`{1}` 等，仅对模板插值一次。旧内置标识可用 `appLabel` 精确匹配，禁止传入任意用户内容。
- Command 的原文常量放在 `command.inc`。展示用 `CLI_UI`，原文到键和 C 格式签名由 `manifest.json` 维护。新增动态宿主回执在 `feedback.json` 中声明可识别字段和边界。无法确定边界时保留原文。
- `model.reply_preference` 只允许指定对应语言并保留用户覆盖权。工具执行约束、审批和协议逻辑不交给翻译文件控制。
- `scripts/compile-macos-languages.py` 校验语言代码、词条、插值、格式串、控制字符、命令选项和回复约束，并检查英文和西语中的中文残留。Xcode、macOS Command 和 MCP 命令入口共用同一份 C11 静态表，修改语言包后重新构建即可。

从仓库根目录执行离线检查。增加 `--command` 并给出隔离构建的 Command 路径可再检查终端颜色、宽度和语言优先级。

```sh
python3 -B tests/macos_languages.py
python3 -B scripts/check_validation.py --ready --only MACOS-LANGUAGE-QUALITY-20261228
```

台账检查只验证记录和文件完整性。实窗步骤、终端请求、失败证据和未验证边界见 [四语言验收](../reports/mac-l10n-20261228/README.md) 和 [合并前的六语言验收](../reports/mac-language-20261228/README.md)。
