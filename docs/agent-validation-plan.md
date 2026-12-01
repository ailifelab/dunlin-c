# Agent 验证与协议扩展计划 · 2026-11-05

目标是验证 Agent 运行库及交互壳的契约，用确定性模型边界替身减少人工重复测试，
不评价模型聪明程度。现有 v1 C ABI、用户配置、会话和正在运行的旧 CLI 保留。
本轮采用项目 dunlin-validation、old-coder 和 general-code-review 规则。

## 范围与验收

1. 在真实 kernel + 默认 Loop 上装配 model/tools/sessions/permission/clock，
   断言最终环境状态、必要调用 ID/事件顺序、拒绝/取消/保存失败和不重复副作用。
2. 脚本化 CLI 用户流程涵盖默认自然语言、显式 JSON/events、公开推理内容的显示
   开关、思考强度能力拒绝、多模型切换、历史隔离、切回和会话恢复。
3. 新增独立协议适配 API，保持现有 model/http v1 struct 和入口不变。
   按官方协议实现可完整测试的 Responses、Anthropic Messages、Ollama 原生子集；
   Chat Completions 保留兼容。无法保真回放的能力明确不支持；Gemini 等差距单列。
4. 计量区分请求/响应字节、厂商报告的 token、耗时和进程资源。fixture usage
   只验证解析，不能用于声称真实节省 token。真实服务和硬件不由 mock 通过替代。

## 不变约束与失败模型

- 核心、Loop、工具仍为 C，不把 Python/Node 引入生产宿主；测试脚本仅为开发工具。
- 不变更固定 Cordis oracle；不修改 ESP32 固定池和已有硬件代码。
- 控制轮数、上下文、响应和工具输出；拒绝截断流、重复 ID、非法参数和未知状态。
- 存储失败前不得执行效果；效果已发生而保存失败时不得自动重放。
- 切换仅在 idle，保留工具/会话服务的有效生命周期；不同模型历史和厂商状态不串用。
- 只显示厂商实际公开提供的 reasoning/summary；不保证完整思维链，不伪造未返回内容。
- 无能力依据的非默认 effort 明确拒绝，不能静默当作已生效。
- 用户配置/凭据/已有会话不改；fixture 使用独立 HOME、会话、工作区与 loopback 服务。

## 验证环境

先在专用 build/agent-validation-* 运行本机基线和新增用例，再做 ASan/UBSan、公共头
和现有嵌入式 host/RTOS 替身回归。Linux ARM64 使用任务专属环境和独立输出；不得
进入或改动正在工作的 HomeView 容器。ESP32/Jetson 实机、真实云端服务仍单列未验证。
当前另一 DUNLIN 开发线程为空闲，但用户旧版 CLI 仍在运行；不停止或替换它。

变更清单、原始失败、修复后命令、工具链与源码/产物指纹保存在
reports/agent-validation-20261105/。需求当前状态登记到 validation/requirements.json。
通过新测试并不证明所有未来任务都合格；最终交付列出自动覆盖与轻量人工抽查边界。
