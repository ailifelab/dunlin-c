# macOS 当前待办与缺口台账

2026-12-07 建立。本页是**当前 macOS 阶段唯一的待办入口**，回答「按现在这版 macOS 客户端已暴露的功能看，
还有哪些没做完」。逐项状态仍以 `validation/requirements.json` 为准，本页只做归并与索引，
不替代真实运行证据。

维护规则：只在实施确认或有新的真实结果时改动；改一项就写明日期、结论和对应证据路径。
不得把「文档已写」当成「功能已验证」，也不得把旧候选的证据升级为当前候选的通过。

## 一、台账快照（2026-12-07 读取）

| 范围 | 需求条目 | pass | unverified | fail | not_applicable |
| --- | --- | --- | --- | --- | --- |
| 全仓 | 760 | 1759 | 727 | 24 | 5 |
| `MACOS-*` | — | 619 | 101 | 6 | 4 |

未验证项绝大多数属于**冻结平台**（Ubuntu / Windows / ESP32）与历史候选，不构成本阶段待办。
本阶段真正需要推进的是下面第二、三节。

## 二、活跃缺陷（本阶段要处理）

| 条目 | 现状 | 性质与处理方向 |
| --- | --- | --- |
| `DEV-03-MACOS-LOCAL-COMMAND-DETACHED-20261203` | `detached-session-lifetime` fail | `setsid`/`node detached` 后代在结算、取消或宿主失联后仍存活并可能迟到写入项目。已按已知限制收录进首发，**不得标 pass**；修复要真正终止后代或在文档中继续声明边界。 |
| `DEV-03-MACOS-PROJECT-LOCAL-EXECUTOR-20261203` | 原 `macos-normal-client-no-template-required` 聚合 fail 保留 | 2026-12-08 核对：新增 `current-release-local-effects-20261208` 记录同源 Release `aef7bca3c5f6` 的分层原生/helper/真实模型子集；不是当前 Debug 全量复验。detached 完整回收仍失败，Guest VM 未验；旧 status/hash 不改。证据 `reports/macos-release-native-20261207/`。 |
| `MACOS-CONTEXT-RECEIPT-SUMMARY-FIDELITY` | `local-model-label-and-value-fidelity` fail，`known_limitation` | 2026-12-08 核对：Qwen 辅助摘要仍会丢失/改标事实或输出形似工具调用的文本，后续回答可能漏事实或误用标签/数值。编号原文保护仅覆盖有界 ASCII 标签/整数行；应核对原始回执，不宣称一般保真已修复。原失败保留，不能仅归因为尚缺设置或模型未加载。 |
| `MACOS-DEFAULT-READABLE-TASK-RESULT` | 原 Build102 数值任务 fail、原生完整工作负载 unverified 保留 | 2026-12-08 核对：新增 `current-release-local-readable-20261208` 仅覆盖同源 Release 的可读结论、默认折叠和工具跳转。原八文件区间计算存在真实数值错误，不能因历史夹具或界面已通过而注销；原 Kimi/完整工作负载条件另留。证据 `reports/macos-release-native-20261207/`。 |
| `MACOS-SWIFT-CAPTURE-AUDIT-20261206` | `zero-capture-warning` fail | **已被 2026-12-07 的 `reports/macos-settings-dedup-20261207` 取代**（`execute` 仅加显式 `[self]`，四次干净构建后警告消失）。台账未刷新，旧条目按历史失败保留，不得据此外推当前候选仍有该警告。 |
| `TIMEOUT-20261207` | 原 `existing-regressions` 聚合 fail、自然慢首字节 unverified 保留 | 2026-12-08 核对：运行时、ASan/UBSan 与历史引用哈希应分别新增映射；今天已有 disposition 只说明处置，不改旧 status/hash。原 SwiftUI 空闲原因及真实 Qwen 长回答证据见 [`timeouts.md`](timeouts.md) 第八节；首传输字节至少 20 s 的真实服务条件仍未复现。不把专项回归外推为整 App 或全台账通过。 |

## 三、未验证的发布门槛（不修就会挡首发）

按 `release-scope.md` 的五条 P0 与首发范围整理，只列当前仍未闭环的部分。

| 门槛 | 缺什么 |
| --- | --- |
| 分发产物 | 同源 Release 的签名、公证、装订与 Gatekeeper 实测；包 SHA-256、版本与安装说明。`*DIRECT-DISTRIBUTION`、`*DEVELOPER-ID-*` 条目里 `notarized-distribution` 均未验证。 |
| 任意 Shell 首次使用 | 来宾（Workspace Guest）准备与登记的可复现流程；`MACOS-SUPPORTED-SUBPROCESS-ISOLATION` 中 29 项未验证，核心是**真实 VM 来宾**下的作业宿、Xcode 映射、日志导出与稿件发布。本阶段改走**本地容器**验证命令路径，不替代来宾结论。 |
| 真实服务商主路径 | Kimi 账号/额度路线（`MACOS-BUILD103-*`）、OAuth 会话生命周期、凭据迁移到 Data Protection 后的冷读，仍缺当前候选的真实运行。 |
| 身份与数据隔离 | 已有多轮通过记录；仍需在首发候选上重跑一次跨身份拒绝。 |
| 输出上限续写 | 方案 B（调用内最多两次续写）已通过；截断提示与手动继续要在首发候选上复核。 |

macOS 26 实机验收已由 2026-12-06 用户决定**不再单列**（同源同候选，仅要求本机 macOS 27 通过）。
这条是范围调整，不是 macOS 26 已验证的结论。

## 四、已暴露但明确不做的能力（写进发行说明，不当作缺口）

| 能力 | 状态 | 用户可见后果 |
| --- | --- | --- |
| AI 语音 / 视频通话 | 2026-12-08 源码核对：设置、发起通话和通话窗口均有 TODO；设备与实时模型联调未完成 | 入口存在，当前首发不提供可用通话能力，不得宣传；不是按钮全部禁用的结论 |
| 聊天检索的本地语义检索 | 2026-12-08 源码核对：`IndexSettingsView.swift` 开关固定 false 且 disabled；`WorkspaceView.swift` 标明词语/短语匹配 | 只有原文匹配，同义表达可能找不到聊天。知识库另有需配置本机嵌入服务的 `LocalIndexControls.swift`，不混同为聊天检索已支持语义 |
| 超长回答 | 两次续写后截断，界面提示并允许手动继续 | 不会无限续写 |
| 家庭路由（`D3`） | 仅保留壳，`members` 标 `reserved` | UI 标注「路由功能未启用」，不得用于授权 |
| ROS2 / 蓝牙插件（`D2`） | 只有 `docs/plugin-broker.md` 边界，无运行时 | 不提供入口 |
| 图片输入 | 仅声明支持图片的 Chat 协议路由；其他协议显示「文本与图片（当前协议不支持）」 | 按协议逐条声明，不做隐式降级 |
| 非空 live 插件投影切换、整 App sanitizer / LSan | 未覆盖 | 不宣称 |
| Linux / Windows / ESP32 | 冻结，不改代码、不加验证 | 不纳入首发声明 |

`D1`（命令子进程保留 App Sandbox）是主动决策：命令跑不动时先查 helper 签名与随包分发，
**不得提议移除沙箱**。

2026-12-08 P4/P5 只读核对与新增 checks 映射：`reports/macos-feature-closeout-20261208/p4-p5/`。
本轮只修正文档限制说明，不改变模型能力 fail、旧 status/hash 或历史证据。

## 五、本阶段验证路线（2026-12-07 决定）

1. **SSH 暂停**：`192.168.8.150:22622` 超时判定为远端问题，用户自行修复。相关条目保持
   `unverified`，理由写「需要可达端点」，不改准入逻辑、不加自动重试。
2. **命令与执行器改本地容器验证**：在本地容器里跑真实命令路径与控制用例；
   容器结果不代替 Workspace Guest 的 VM 结论，也不代替原生客户端走查。
3. **超时按 [`timeouts.md`](timeouts.md) 处理**：先定策略与验收条件，再改代码。

## 六、接手顺序

1. 本页 → [`timeouts.md`](timeouts.md) → [`permissions.md`](permissions.md)
2. [`release-scope.md`](release-scope.md)（首发门槛）→ [`architecture-vision.md`](architecture-vision.md)（上位决策）
3. `.agents/AI-MEMORY.md`（冻结清单与禁止事项）
4. `validation/requirements.json`（逐项状态，只读引用，别批量改写）
5. 最近一次相关报告：`reports/macos-settings-dedup-20261207/`、`reports/macos-ssh-turn-approval-20261207/`

## 2026-12-09 第二轮 W1 验证与收口

`MACOS-W1-UNKNOWN-BOUNDARY-20261208`：按用户裁定实现双通道：正常调用须观测成功 spawn；仅启动恢复可用已持久 admission。新机制无 admission→failed/未派发，旧数据无事件→unknown；均不重放。admission 在 spawn 前 FULL 提交，returned 审计在 waitpid 后写入，失败重试一次。三项故障注入与三项真实崩溃恢复、原生 registry/P2/旧24字节ABI/原recovery回归通过。

历史 `AUTH-V2-W5-20261208/native-ui-mode-approval-and-turn-reuse` 原 fail 保留。四组实际矩阵与 LLDB 退出栈定位到旧测试 harness 的 async-main/AppKit 事件循环生命周期；改为显式 NSApplication.run 后，两版 broker 都通过，固定旧 SDK+旧 broker 对照也通过。原面板数和真实效果断言未改。证据 `reports/W1-20261208/REPORT.md`、`four-way-matrix.json`、`REVIEW.md`。不据此改写旧记录，也不外推真实模型能力；W1 的归档/清理与台账 ready、dev 提交身份记录在该报告目录；下一包 W2 处理两个指定的长期失败测试。

## 2026-12-09 第二轮 W2 测试修正

两个脚本的原exit1已复现；schema fixture实测JSON=3/text=1，不再把文本工具错误当JSON导致断线。process-jobs在macOS/无Guest时正确观察不可用工具错误后completed、零派发，并另外验证真实权限拒绝仍denied/无文件效果；产品行为未改。

完整 job_start 任务集成在该 fixture 无 Workspace Guest 时明确 quarantined，负责人 DUNLIN macOS runtime maintainer、到期2026-12-16，入口输出可见且到期后失败。完整执行/取消/恢复断言保留；当前未验跟踪 `MACOS-W2-OWNED-GUEST-JOB-INTEGRATION-20261209`，不能把脚本exit0视为执行器通过。证据 `reports/W2-20261208/REPORT.md`；W2按目标允许的quarantine兜底收口后，下一包W3处理日志落盘。

W3 second closeout (2026-12-09): new macOS jobs spool8MiB to0600 append-only files; memory preview stays32KiB head/tail. Actual6.29MiB full middle pages and9.44MiB exact truncation pass, as do24/40-byte ABI, cancel/recovery/paging and rollback/commit/orphan cleanup count. New `MACOS-W3-DURABLE-JOB-OUTPUT-20261208`; evidence `reports/W3-20261208/REPORT.md`. Old checks unchanged. Next W4 grounded extractive summary.

W4 in progress: strict extractive JSON/verbatim grounding and host original quotations, kept/dropped and deterministic fallback implemented on macOS. Independent adversarial Desktop cases and context regressions pass; source and evidence `reports/W4-20261208/REPORT.md`. Original Qwen3-14B is not loaded, model-load decision pending (another user model loaded), and native count UI observation remains. `MACOS-W4-GROUNDED-SUMMARY-20261208` has one independent subset pass/two unverified; original summary fail unchanged. Do not enterW5/W6 or claimW4 closed.

W4 UI follow-up: actual normal Debug list/detail visibly show kept2/dropped1 and kept1/dropped1, matching exact archived mock trace. `reports/W4-20261208/UI-REPORT.md` and screenshot/AX/cleanup prove rendering. Current W4 checks:2pass/1unverified; only original Qwen3-14B workload remains pending model-load decision. W4 not closed; noW5/W6.

W4 closed after user-authorized original Qwen3-14B load: same original four-file workload completes, ALPHA9247/BRAVO3301/REFERENCE203 verbatim; actual kept2/dropped0 and kept1/dropped0, original receipts unchanged/no replay. Deliberate off-topic fallback and native UI counts already proved. Fresh baseline happened to preserve labels; historical fail and controlled pre-fix leak remain unchanged. Current3 checks pass in MACOS-W4-GROUNDED-SUMMARY-20261208; final evidence reports/W4-20261208/REAL-REPORT.md. NextW5, thenW6; main unchanged.

W5 atomic mapping (original AUTH-LAYERS-L2-20261208/credential-private-identity-peer-isolation stays unverified unchanged): current MACOS-W5-ATOMIC-ISOLATION-20261208 has4 independently passing checks, sandbox-denies-outside-workspace / sandbox-denies-other-identity / peer-workspace-isolation / credential-target-denial. Actual signed helper EPERM with present readable second identity data/peer/credential targets, own read and ENOENT controls; separate canonical product refusal0 instrumented starts/0jobs. reports/W5-20261208/REPORT.md. No identity lease/sandbox/runtime change. NextW6.

W6 completed: Release `d72b219809cfc70a355f4a615914a1ab93e5aa1a` version0.3.1/158, App+DMG Accepted/stapled, strict/spctl/syspolicy and actual quarantined AppTranslocation first-open/UI pass. Local DMG `dist/macos/Dunlin-Copilot-0.3.1-dev-d72b219809cf-arm64.dmg`, SHA256 `bd9fef2c4cfe7f631565e40bb9804907ea38e404405cd71392e2171e1c2f0681`; no publication/main mutation. Signer now explicitly handles existing empty-entitlement broker with exact identifier, unknown/badID/grant negatives remain rejected. reports/W6-20261208/REPORT.md.

User2026-12-09 final criterion is unadjudicated fail=0, not declining historical fail count. `reports/W6-20261208/fail-adjudication.json`:2 historical/11 disclosed/0 unadjudicated, exact old13 check objects preserved; twelve existing known_limitation check rows have dates/triggers. Current-goal ready only; no global ready claim. Final retained Release additionally proves W4 count UI/W5 helper denials after another Xcode writer changed mutable normal Debug signatures, so no old byte identity is recreated. External cloud/Guest/SSH and AppStore/frozen platforms remain as documented.

### 2026-12-10 SSH / Compose / Docker CLI boundaries

S3 reproduced actual `shell docker ps` hard refusal: macOS destructive_guard explicitly reserves Docker CLI; keep the hard denial and clarify the receipt to name the signed Docker tools. Current direct signed broker docker_version/docker_ps exit0. Evidence: `reports/ssh-compose-boundary-20261209/`. S2 real sale_goods compose contains prohibited defaults/build/external network; compliant real input decision pending, no claim of Compose deployment. S1 remote user confirms unavailable; no real SSH acceptance claimed.

2026-12-10 S2 ruling supersedes the earlier pending-input choice: repository
fixture supplies repeatable real build/service acceptance. Literal defaults,
workspace build and bounded bind.create_host_path are allowed; name warns and is
ignored. sale_goods remains untouched and is rejected specifically for external
network postgres at line37, not declared deployable (its .env is currently absent).
Evidence: reports/ssh-compose-boundary-20261209/s2-live.json and S2-REPORT.md.
Remote S1 remains deferred/unverified per the user's local-Docker priority.

2026-12-10 S1 implementation: identity-local remote-host settings + dedicated
signed SSH broker, per-call request/agent consent and full-access host policy,
durable audit/one-shot admission, ordinary-chat job controls and no replay.
Native registration edit/save and actual Docker sshd execution passed; both
OpenSSH separator positions work, Dunlin's after-host parser incompatibility is
fixed. S1-REPORT.md in reports/ssh-compose-boundary-20261209/ is authoritative.
Real192.168.8.150:22622 hostname/docker ps/three-mode/cancel acceptance remains
unverified (TCP timeout + real registered account/key/known_hosts refs needed);
no mock/local-peer result replaces it. Main remains untouched.

2026-12-10 S1 native local supplement: the unchanged production SwiftUI frontend
and exact signed SSH helper were exercised through real native approval buttons
against a task-owned loopback Docker sshd. Request/agent each required two separate
SSH approvals in one turn; full-access SSH had no manual panel. All three modes
showed actual hostname output and cancelled real jobs to unknown with retained
output. Existing job_cancel still requires its own one-shot manual consent in all
three modes. Native grant/tool views and durable output SHA/audit were checked;
restart left jobs, grants and audit unchanged. Report:
reports/ssh-compose-boundary-20261209/s1-native/REPORT.md. Controlled model proposals
are not live-model coverage. Actual192.168.8.150 acceptance remains unverified.
