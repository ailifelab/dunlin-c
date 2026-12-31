# 当前桌面发布范围

## macOS 开发验收边界

当前只验收 macOS。以下两条只说明范围，不进入检查项总数，也不计作通过、失败、未验证或不适用。

- **签名身份**。本机公证配置名为 `dunlin-copilot`，无需同名独立证书。Debug 使用 Apple Development，Release 使用 Developer ID Application。保留整包直签、嵌套组件、描述文件与沙箱检查。
- **平台**。Linux、Windows 和 ESP32 冻结。Ubuntu 18.04 和 24.04 仍属单独的桌面发布目标，本轮没有新增跨平台验收。

[当前验收](macos-open-items.md)区分了本机实测和九项按约定使用模拟环境的检查。实际设备、外部服务和公证等操作只按各自证据声明。AI 语音和视频通话不在发布范围。

## macOS 正式发布检查

应用 ZIP 和签名 DMG 分别提交公证，分别检查[Apple 原始日志](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow)。两次都要求 `Accepted`、状态码 0、可分发结论，以及明确的 `issues: null` 或空数组。任何警告、错误、未知问题、日志缺失或身份不符都应立即停止。Guest 解包失败没有例外。保留失败日志，修复后用新提交和新目录复验。

**应用阶段**。Release 构建进程使用 `umask 022`，保留凭据和验收目录原权限。按[工程说明](../dunlin-copilot/macos/README.md)核对原位 Release 签名、描述文件和授权，再用 `python3 -B tests/macos_release_distribution.py --before-notarization "$APP"` 检查权限和深度签名。这一步只做提交前检查。

在仓库根目录执行下列步骤。每次提交保留原上传文件和提交编号，等待 Apple 完成处理。`APP` 是实际签名应用，`ZIP` 是对应上传原件，`APP_JOB` 是这次 ZIP 的提交编号，`PROFILE` 是已配置的公证配置名。`APP_RECORD` 和 `DMG_RECORD` 指向应用外两个尚不存在的独立目录，父目录必须已创建。

```sh
set -eu
python3 -B scripts/macos_notary.py "$ZIP" "$APP_JOB" "$APP_RECORD" \
  --keychain-profile "$PROFILE" --app "$APP" --staple
python3 -B tests/macos_release_distribution.py "$APP" --app-notary "$APP_RECORD"
```

**DMG 阶段**。应用阶段全部通过后，用同一应用制作并签名 DMG。提交后保持上传原件 `SIGNED_DMG` 的名称和字节不变，使用这次镜像自己的 `DMG_JOB`。在独立的发布脚本中顺序执行，任何非零退出都停止后续步骤。

```sh
set -eu
python3 -B scripts/macos_notary.py "$SIGNED_DMG" "$DMG_JOB" "$DMG_RECORD" \
  --keychain-profile "$PROFILE" --app-notary "$APP_RECORD" --staple
```

**分发前和下载后**。装订后将镜像放到正式文件名 `Dunlin-Copilot-<版本>-arm64.dmg`，重新计算并独立保存最终摘要 `FINAL_SHA256`，生成同名 `.dmg.sha256`。发布前对正式产物执行下列命令，公开下载后对下载件和校验文件重复执行。最后保留实际安装、覆盖升级和首次启动检查。

```sh
python3 -B tests/macos_release_dmg.py "$DMG" --expected-sha256 "$FINAL_SHA256" \
  --app-notary "$APP_RECORD" --dmg-notary "$DMG_RECORD"
```

[回执工具](../scripts/macos_notary.py)只查询指定提交的 `notarytool log`，不上传或重签。指定 `--staple` 后，检查通过才会原位装订。每个目录保留原始 `apple-log.json` 和 `submission.json`，后者记录提交编号、上传名称、装订前文件 SHA-256 和日志 SHA-256。保留两组记录用于复验，不随分发包上传。取回中断时使用原编号和新目录重新查询。

当前发行布局包含 15 个签名程序和 3 个应用目录，对应 18 条唯一路径、28 条应用票据记录。DMG 另有 1 条外层签名记录。内层记录允许顺序不同，路径、架构、CDHash 和出现次数必须一致。两次提交编号必须不同。验收使用装订后的实际文件、票据和 Gatekeeper。重建或重签后重新公证对应产物。

提交编号和摘要中的十六进制字母允许大小写不同。上传时间须包含有效日期、时分秒和时区，小数秒可有不同精度。上传文件名和票据路径仍区分大小写。日志摘要按原始字节计算，正式校验文件仍使用小写 SHA-256、两个空格、完整文件名和换行。

离线回归运行 `python3 -B tests/macos_notary_receipts.py`。保留本地验收资料的维护者可加 `--replay reports`，同时回放真实警告，并用历史签名清单在临时目录生成完整零警告测试样本，覆盖两份回执中 `null` 和空数组的四种组合。离线样本不能作为发布凭证。每次正式发布仍须取得本次应用和 DMG 各自的 Apple 原始日志。

## macOS 0.4.1（163）正式版

[GitHub Release](https://github.com/ailifelab/dunlin-c/releases/tag/macos-v0.4.1) · [覆盖升级、插件恢复与 SHA-256](macos-release-notes-0.4.1.md)

直接分发版面向 Apple 芯片和 macOS 26 及以上系统。安装、覆盖升级和重启在 macOS 27.2.1 上验证，未在 macOS 26 真机复测。

本次 0.4.1 以连续的 gzip 成员封装 Worker Guest，修复了 Apple 公证服务无法完整解包的问题。应用和 DMG 均已签名、公证及装订。两份回执均为 Accepted、状态码 0、零警告，分别核对了 28 和 29 条票据，并通过两层 Gatekeeper 检查。实测范围见[安装与升级验收](macos-open-items.md)。

升级前请正常退出旧版，再整包替换同路径应用。保留原数据目录。如提示兼容环境等待恢复，请按[修复与资料范围](desktop.md)核对清单，确认后逐个启用需要的插件。旧审核不能用于新资源。

最终镜像位于 `dist/macos/release-0.4.1/Dunlin-Copilot-0.4.1-arm64.dmg`，装订后 SHA-256 为 `5e385b93efd6b3eb227e13c3ddcb131ca572d91b6ff72e0bb9fa8d18719ca120`。此前的 0.4.1 与本次使用相同的版本和构建号。下载校验及[离线恢复 Guest](../scripts/worker-guest/README.md)均以实际文件摘要为准。

## macOS 0.4.0 正式版

[macos-v0.4.0](https://github.com/ailifelab/dunlin-c/releases/tag/macos-v0.4.0) 对应构建 162，
公开提交 `e08dd17be1235211de163a25d5b13a10f57ff6b4`。直接分发包面向 Apple Silicon、macOS 26 及以上版本。
应用和 DMG 均已签名、公证和附票。在 macOS 27.2.1 完成 Gatekeeper、挂载内容、隔离启动与退出验证，
发布后核对了匿名下载文件。macOS 26 真机及跨平台行为未在本次发布中复测。

[桌面设计](desktop.md)列出当前交互。下文早期候选和旧台账编号只标记当时的范围。

## 系统和功能边界

| 目标 | 当前实现及已存在的证据 | 发布仍需确认 |
| --- | --- | --- |
| macOS | SwiftUI/AppKit 客户端；当前配置为 macOS 26+、arm64；已有 macOS 27.2 开发构建与原生操作记录 | 本次正式包已完成签名、公证与启动验证。macOS 26 实机仍待验证，不支持 Intel Mac。 |
| Ubuntu 18.04 | GTK 3/WebKitGTK 客户端；ARM64/AMD64 Debian 包及 Xorg/Wayland 九页导航记录；固定 DSH 引擎有私有 loader 适配 | 现有容器/虚拟显示及 AMD64 仿真不代替目标用户桌面完整使用验收；核验模型、凭据、文件操作、恢复及最终安装包。 |
| Ubuntu 24.04 | 同一 GTK 客户端；ARM64/AMD64 Debian 包及 Xorg/Wayland 导航记录；Node 使用系统 loader | 同上，另按目标机器真实桌面/密钥环环境验收。 |

macOS 的最低版本和架构沿用现有构建配置，不据此扩展到其他 macOS 或 Intel。
Ubuntu 按现有包目标分别记录 ARM64/AMD64，不把一种架构或模拟显示结果推广到另一环境。

必须验收的非通话功能包括：首次启动与模型/服务商配置、凭据保存与失败提示、普通/项目
聊天和流式输出、模型切换保留上下文、附件与图片、项目文件与命令的逐次审批和真实效果、
取消/崩溃恢复/未知效果不重放、工具记录和文件回退、身份与数据隔离、记忆/知识/索引与
上下文整理、Skills、协作任务、已暴露的插件/主题/商店管理、数据导出导入/删除及基础设置。
插件安装、升级、停用、崩溃隔离和权限撤销应有可观察回执；第三方插件逐项声明兼容范围。
不能将“可浏览社区目录”或“Node 能启动”当作所有插件可用。

AI 语音/视频通话及其专用设备、实时协议和通话录像回看不阻塞本次发布，但必须明确保持
实验/TODO 状态，不宣传可用。调用失败不得损坏普通聊天或诱导用户授权。Windows、ESP32、
完整上游 DSH 等价、所有第三方包兼容、Mac App Store 上架均不是本次隐含交付要求。
普通桌面软件的直接分发与商店上架分别验收，不把商店适配当作直接分发的必需功能。

## 当前开发的启动入口

macOS 使用 `DunlinCopilot.xcodeproj` 的共享 `DunlinCopilot` scheme，直接从当前工作树构建和运行。
`CURRENT-VERSION.json` 记录工程入口和外部组件 SDK。历史安装及验证记录仍可通过各自报告查找。
Ubuntu 验证顺序为 ARM64、AMD64，均在 macOS 功能收口后继续。

## 当前结论与发布门槛

**目前不能依据现有证据宣布三个系统的桌面版正式可发布。**
主要缺口是当前产物和端到端验收收口，而不是已经证实所有待验功能没有实现。
本次只发布 macOS，其他目标的门槛独立保留。

1. 按目标系统和架构记录实际 Git 源、构建输入和运行结果。需要外部分发时记录包和应用哈希。
   旧应用、较早公共源码候选和后续 CLI 测试不能拼接成当前整包验收。
2. 在各目标系统验收上面的非通话用户流程。隔离 HTTP 模拟证明协议/回执；真实模型任务
   另验证文件效果、执行结果和上下文，不自动批准模型命令，不读取用户凭据到证据中。
3. 核验首次安装、正常退出/重启、更新和可恢复性，以及系统密钥环不可用/拒绝访问、
   网络中断、工具拒绝/超时、插件故障等负面流程。数据与授权边界不能只靠截图证明。
4. macOS 直接分发须通过[应用和 DMG 的正式发布检查](#macos-正式发布检查)，并从分发包实际启动。App Store 路线另立要求。
   系统级全进程保护目前只有模拟与未完成部署，不得当作已部署能力。
5. 对当前必要回归和证据引用完成闭包核对。缺失证据恢复原字节/哈希或重新验收；保留历史
   失败与新结果，不能通过重写旧记录或缩小产品声明来伪造通过。

## GitHub macOS 首发

[首发操作、已知限制和历次候选结论](../reports/mac-scope-20261229/before/docs/release-scope.md)保留原文，供追溯当时的测试边界。
