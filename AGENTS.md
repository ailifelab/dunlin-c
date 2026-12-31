# Dunlin C

## 范围与边界
- 当前开发阶段只改 macOS；Linux、Windows、ESP32 冻结，不新增验证。发布目标另见 `docs/release-scope.md`：可用的 macOS、Ubuntu 18.04/24.04 桌面端，不含 AI 音视频通话；不把全量 DSH 等价或实验功能当作本次发布门槛。
- macOS 主应用不进沙箱，命令子进程保留 App Sandbox；命令失败先查助手签名和打包，不拆保护。ROS2、蓝牙只经沙箱外桥接插件调用，Agent 不直连设备。家庭路由尚未实现；保留 `modules/identity.members` 并标记预留，当前只做多用户身份切换。
- 不回退旧命名，不碰 `.agents/AI-MEMORY.md` 列出的冻结符号；必要例外先说明再确认。不得靠 `git checkout/revert/reset` 恢复文件或弱化防护、测试断言。不重启 UID/GID 池、`SMAppService`、root broker、沙箱扩展、内核回收和 `kill(-1)` 的已停止研究。

## 架构与入口
- `dunlin-compact/{kernel,runtime,plugins,platform}/` 分别负责 C11 内核、运行时组合、Agent/模型协议插件和平台适配。`include/dunlin/compact/` 是公共接口；私有头文件随实现，公共 C 接口保留 C++ 链接保护，注明所有权、借用期、错误和线程约束。移动源码时同步 Make、CMake 与平台构建清单。
- `dunlin-command/src/` 是命令入口；`dunlin-copilot/macos/Sources/` 是原生桌面端，`Sources/CDesktop` 引用公共 C 接口。共享桌面服务在 `desktop/`、可复用 C 组件在 `modules/`；内核、插件与通用组件不引入 SwiftUI、AppKit、Qt、原生密钥库或产品路径。
- GUI、CLI、通用 SDK 宿主共用 Agent 循环与模型配置；宿主明确注入数据根、命名空间、凭据、传输、时钟和审批，不复制实现、不外传密钥。供应商协议在可选插件，窗口、IPC、密钥库在宿主适配器；保留单写者、取消、已执行动作不重放、按动作审批。界面进度不是授权。
- 大改共享组件时，用独立宿主注入配置，直接链接原组件验证；POSIX 通过不等于 Windows/嵌入式通过。需查对应层时读 `docs/architecture-vision.md`、`docs/runtime.md`、`docs/desktop.md`、`docs/reusable-components.md`。
- 消费项目的插件、适配、整应用联调及证据由消费项目维护。本仓库只处理可归因于共享核心、公开 SDK 或本仓客户端的错误，以独立宿主复现。

## 工作区和验证
- 维护者接手先从 `.agents/AI-MEMORY.md` 定位本任务，仅读相关条目和 `docs/baseline.md`，保护其他任务文件、进程与数据；在验证里程碑或暂停时记候选、证据和下一检查。`dev` 是开发主线；`main` 是发布线，仅在确认后 squash `dev` 自上一发布点的差异，提交信息记 `dev: <first>..<last>`。发布热修定向拣选或变基回开发线，不反向合并 `main`。
- 原生入口是 `dunlin-copilot/macos/DunlinCopilot.xcodeproj` 的 `DunlinCopilot` → My Mac；`scripts/build-macos.sh` 用同一 Debug 目标与 DerivedData。沿用应用身份与数据根，正常产物只留一份。`CURRENT-VERSION.json` 记录源码入口和已发布 SDK。
- 行为修复用 `dunlin-validation`；重大或高风险改动用本地 `old-coder` 定义证据，`general-code-review` 只审改动路径。行为变更把可观测结果、失败场景、契约和环境记入 `validation/requirements.json`；复现原故障并保留回归。标记 `pass/fail/unverified/not_applicable`，旧失败保留原始证据，不删断言、不重写旧哈希。没有设备、权限或证据算未验证。
- 台账：`python3 -B scripts/check_validation.py`；定向验收加 `--ready --only REQUIREMENT-ID`（可重复），整体去掉 `--only`。工具需 Python 3.7+，不在 Bionic 自带 Python 3.6 跑。旧输入失配按 `scripts/snapshot-ledger-inputs.py --apply` 从 Git 原字节恢复、保持 SHA-256；无法恢复按 `reports/ledger-split-20261207/` 处理。脚本不证明语义，模型/工具调用、实际副作用、用户结果与部署分别验收。
- 验证使用隔离 HOME、状态与输出，不碰 `dunlin-trial` 或用户模型，不自动批准模型指令。`scripts/test-arm64.sh` 会建容器、装包、改容器网络并写固定产物，不用于纯文档检查。性能报告分清 CLI、子进程、模型服务、容器/虚拟机、GPU 和宿主；保留 DSH/Cordis 的来源和差距，不重录期望来掩盖失败。
- 任务临时产物在证据落盘后清理；先递归核对台账 → 报告 → 输入与附件，保留原路径或校验哈希后的归档、失败证据及独立使用的 SDK。不清理别的任务、运行中容器/模型、凭据、聊天或用户软件，不做全局 prune。证据缺失就撤回通过结论。

**代码注释：**新增或修改本项目自维护代码的注释必须用中文，解释原因、约束或边界。API/标识符、机器识别指令、第三方原文及许可证不翻译；不为翻译批量改旧注释。
