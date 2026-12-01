# Our Free Model 本地接入

如果已有 `~/.our-free-model/settings.json`，可以直接从 Dunlin 服务商设置导入。
还没有这个文件时，可在已验证的上游 v2.9.1 源码目录运行下面的命令。它只开启本机监听，
并在终端显示实际绑定的端口。保持服务运行，再导入生成的设置文件。

```sh
npm run start:standalone -- --no-lan
```

1. 启动独立服务，或在 DSH 中开启插件的本地转发。
   需要隔离测试时，在上面的命令末尾追加 `--data-dir <测试目录> --port 0`。
2. 在 Dunlin 的设置中打开「服务商」，添加或编辑服务商，选择「从 Our Free Model 导入…」。
3. 独立服务默认写入 `~/.our-free-model/settings.json`，DSH 插件默认写入
   `~/.dsh/our-free-model/settings.json`。在文件选择器中选择运行中的网关对应的文件。
   DSH 使用自定义 `DSH_HOME` 时，选择该目录下的 `our-free-model/settings.json`。
4. 核对填入的回环地址，保存服务商。到「模型」设置从该服务商加载模型清单，选择要测的模型。
   如果 DSH 插件使用 `localhost`、随机端口，或原端口被占用，选择「使用实际监听地址…」，
   填入实际绑定的数字回环 Base URL，例如 `http://127.0.0.1:18900/v1` 或
   `http://[::1]:18900/v1`。如果插件页面仍显示 `localhost`，可在插件中明确设置
   `forward.host` 为 `127.0.0.1` 后重新启动转发。

`forwardKey` 是本机网关启动时生成的 Bearer 令牌。文件生成后可以直接导入，
服务商编辑器会遮挡令牌值。IPv6 回环配置 `::1` 和 `[::1]` 都导入为
`http://[::1]:端口/v1`。独立服务写入实际绑定的
`standalonePort`。插件配置的 `forward.port` 可能只是请求的端口。Dunlin 只接受
当前用户可读的私有普通文件和明确的回环地址，并沿现有系统钥匙串流程保存该令牌。
使用绑定到本机的 API 根地址，如 `http://127.0.0.1:18900/v1`。
通过网关的免费模型通道可免账号测试。令牌只在本机网关使用，上游服务使用各自的鉴权和额度。

默认路径下没有 `settings.json` 时，先启动独立服务，或开启插件的本地转发。
独立服务通过 `OFM_HOME` 或 `--data-dir` 指定数据目录时，选择该目录下的文件。
对应实例生成设置后，直接在服务商设置中导入文件。请保留网关运行，以便刷新目录和发起推理。

令牌轮换后，重新导入并保存。此接入复用上游提供的 OpenAI 兼容网关。网关转给模型
上游的请求、模型资格与额度由对应渠道处理。

build 42 在签名 macOS 应用及四套 Ubuntu 安装包上复验了导入和重启后鉴权。
显式 Bearer 凭据丢失或被移除时，应用会在发送请求前停下。macOS 可在原服务商中
重新导入轮换后的设置文件，恢复模型清单刷新和连接测试。
build 42 凭据验证（本地记录）

## 测试模型

保存后在「模型」设置中刷新列表，再选一个模型发送简单的测试消息。清单加载与实际推理
是两项独立检查。可用模型跟随上游变化，自动路由与具体模型也可能返回不同结果。
v2.9.1 的隔离复验中，独立网关成功调用了 Nemotron 和 Liquid，应用兼容修复后的 Dunlin
托管网关成功调用了 Nemotron 和 Kilo Auto。早期托管 Liquid 返回 429，两种网关的
DeepSeek 免费路由均曾返回 502。
v2.9.1 验证记录（本地记录）
macOS 隔离实测中，独立网关和 Dunlin 托管插件的网关均成功调用了 Kilo 的
`nvidia/nemotron-3.5-lightning:free` 和 `liquid/lfm-3-1.7b:free`。
当前源码也在两种网关上实测了这两个模型的流式增量与最终回复。v2.9.0 网关可在终止帧前发送用量统计，
Dunlin 会读取该帧并继续等待终止帧和 `[DONE]`。
Ubuntu 18.04 和 24.04 的 AMD64／ARM64 源码 SDK 均已复验托管网关的流式处理。
四套环境均实测了上述 Nemotron 和 Liquid 路由，流式增量与最终回复一致。
build 37 已将修复纳入 macOS 和四个 Ubuntu 安装候选，并通过隔离回环回归。
Ubuntu 当前源码复验（本地记录） · Ubuntu 历史复验（本地记录） · build 37 安装包验证（本地记录）
托管复测中遇到过 429，OpenCode 的 DeepSeek 路由返回 502。测试时可从实时清单
选择其他免账号模型。

两条 Kilo 路由也通过独立网关的工具调用和结果回填。Dunlin 的只读工具测试中，两款模型都留下了正确的文件读取回执。最初 Nemotron 逐字回复，Liquid 返回正确内容及额外文字。build 42 同源 SDK 按原条件复跑，两款都通过了逐字回复和回执校验。首次只读工具验证（本地记录） · build 42 免费模型复验（本地记录）

开发环境可运行以下检查。参数分别是 Desktop 测试 SDK、私有设置文件和测试目录。
脚本使用固定测试文字和最多三个免账号模型，输出鉴权状态和推理结果判定。
可通过重复 `--model <模型 ID>` 从脚本列出的免费模型中明确选择两个或三个。
显式指定时，脚本会逐一记录结果。目录缺少任一指定模型、推理失败或回复不匹配时，命令会返回非零。

```sh
python3 -B tests/desktop_our_free_model_live.py <Desktop测试SDK> <settings.json> <测试目录>
```

追加 `--retry-recovery` 可验证模型步骤重试。测试在回环中给每个模型的首个请求注入
一次 503 和 1 秒 Retry-After，再将同一载荷发送到实际网关。输出分别记录注入的状态、
网关返回的状态、重试排程和是否获得预期回复。

## 作为 Dunlin 扩展加载

在使用当前兼容 Worker 的 Dunlin 中，打开「扩展」，导入 [2.9.1+dunlin.1 扩展目录](../dist/our-free-model-2.9.1+dunlin.1)，再按宿主权限提示启用。打开工作台，在「设置」中查看上游原版模型清单，并从「网关设置」开启本地转发。
v2.9.1 的托管安装需要包含兼容 Worker 修复的 Dunlin。原签名 macOS Build 70 通过原生工作台验证，四份 Ubuntu Build 70 安装库通过插件生命周期和网关鉴权验证。Build 70 验证记录（本地记录）
可用包含提交 `748d97a9dde64eb024be832bbaf66d27f6cfb4fd` 的上游 Git 副本重建。

```sh
python3 -B scripts/package-our-free-model.py <上游副本> <新目录> --version 2.9.1
```

脚本读取固定 Git 对象并写入 Dunlin 扩展描述，包含原版客户端入口。`--version 2.9.0` 仍可重建 [2.9.0+dunlin.1 回退目录](../dist/our-free-model-2.9.0+dunlin.1)。托管模式下，上游会跳过首启公告，首次进入设置时仍显示原版使用说明。插件升级由 Dunlin 管理。省略 `--version` 时仍使用提交
`e05742d1700d3a8cf0aeae54ce7099ca461ad534`，对应 [2.8.9 回退目录](../dist/our-free-model-2.8.9)。

由 Dunlin 加载时，插件放在当前身份的兼容工作进程中，设置位于身份数据目录下的
`Compatibility/dsh/.dsh/our-free-model/settings.json`。如果要在无浏览器界面的宿主
开启网关，先停用插件，在这份私有文件中设置 `forward.enabled` 为 `true`，
`forward.host` 为 `127.0.0.1`，`forward.port` 为可用端口，并保留原有其他字段。
新建文件时给它设置 `0600` 权限。重新启用后，上游会生成并保存 `forwardKey`，
再从 Dunlin 的服务商设置中导入。build 38 包含兼容 Worker。原版设置工作台已在签名 macOS 应用和 Ubuntu 18.04／24.04 的 AMD64、ARM64 GTK WebKit 宿主中验证。Ubuntu 工作台探针使用各自 DEB 中的库、网页资源与 Worker，实际安装应用的 GTK 导航也已单独验证。build 38 候选验证（本地记录）

Dunlin 管理安装包的生命周期，停用会撤销插件注册和关闭监听。模型列表和插件注册保留于
兼容工作进程。Dunlin 聊天通过回环服务商连接，继续沿用应用里的服务商、模型和凭据配置。

[上游独立服务说明](https://github.com/Ebony-Vinyl/dsh-our-free-model/blob/b8c029b85503e5de7783be76f801a98225ca6682/packages/standalone/README.md) · [上游转发实现](https://github.com/Ebony-Vinyl/dsh-our-free-model/blob/b8c029b85503e5de7783be76f801a98225ca6682/src/forward.js)
