# Agent 自身的确定性契约测试

对应需求：`DUNLIN-AGENT-CONTRACTS`，验收总范围见
[本轮验证计划](agent-validation-plan.md) 和
需求台账（本地记录）。实现为
[tests/agent_contracts.c](../tests/agent_contracts.c)。

这些测试验证 C Agent 运行库怎样组装、执行、保存和恢复，不评价模型的推理、
任务规划或自然语言理解能力。它们没有请求真实模型，也不把 fixture 的最终文字
或 `completed` 单独当作任务完成证据。编译、测试执行结果及具体输入身份由本轮
报告记录；本文描述测试设计，不把历史运行结果自动延续到后续源码。

## 被测路径与替身边界

测试通过公开 C API 创建真实 `ak_context`，安装 model、tools、sessions、permission、
clock 和 loop 插件，再由 `dunlin_turn` 绑定服务调用默认实现 `ah_agent_run`。
先安装 Loop 时它应等待依赖，全部服务可用后才激活。测试不直接调用内部函数，
不替换 Loop，也不访问私有头文件。

| 部件 | 实际使用的实现 | 本测试能证明的范围 |
| --- | --- | --- |
| kernel、服务生命周期 | 正式 C 内核 | 依赖激活、服务绑定、空闲撤销与重新安装、内核内存回收 |
| Agent Loop | 正式 `ah_agent_run` | 提议到调用、审批、保存、预算、取消、恢复的控制流 |
| model | 有状态的 C 脚本回调 | 指定请求下的工具结果回填、会话历史和确定性分支；不证明模型能力或 HTTP 协议兼容 |
| tools | 内存 `put`/`get` 服务 | 真实可观察的内存状态变化、调用次数、审批和结果配对；不证明 OS 文件工具或 shell 行为 |
| sessions | 正式 `ah_linux_sessions`，外加故障装饰器 | 重新打开磁盘检查点后的恢复；装饰器精确选择一次保存失败的位置 |
| permission、clock | 宿主注入的 C 服务 | 审批绑定、取消后的不执行、确定性 deadline；不使用真实计时等待 |
| observer、事件订阅 | 正式 `dunlin_turn` 转发 | 会话 ID、精确数据长度、两种事件出口的一致性 |

工具的内存状态独立于会话 JSON，因此测试能观察效果发生次数和最终值。每次会话
open 从真实磁盘解析新 JSON，保存失败时不会把 Loop 的可变 JSON 指针冒充已提交
快照。恢复用例会销毁内核、关闭存储，再重新装配和打开原临时目录；它们不是
SIGKILL 或断电试验。

脚本逐请求检查最后一个用户输入、必要的历史输入、调用 ID 和配对工具结果。
脚本耗尽后仍有模型请求会直接失败。所需效果、请求数、审批数和最终状态另行
断言，不依赖最终回答中的成功声明。

## 自动覆盖

| 场景 | 主要可观察断言 |
| --- | --- |
| 完整组装与多轮 | `put(7)` 实际改变环境；后续 `get` 返回 7；模型收到同 ID 结果；完成态重复恢复不再请求模型或调用工具 |
| 会话隔离 | beta 看不到 alpha 的用户消息；重新装配后的 alpha 保留自己的成功历史，不混入 beta |
| 审批服务归属 | 已安装服务拒绝或缺少审批回调时无效果；observer 中相反的 approve 回调不能绕过它；observer 的 clock 也不能覆盖注册时钟 |
| 宿主工具适配器 | `dunlin_turn_with_tools` 使用适配器的 schema/check/call，并回填它的实际结果；原注册工具服务与环境不被替换或调用 |
| 保存失败发生在效果前 | 分别在输入、模型轮数、提议、pending 保存处注入失败；返回 failed，工具效果为零，lease 释放 |
| 效果后的结果保存失败 | 返回 unknown，磁盘 pending 保留；重新装配后重复 resume 及新输入都不增加请求或效果 |
| 只读结果保存失败 | 返回 failed，不把没有发生的外部副作用标成 unknown |
| 保存已提交但返回错误 | 当前调用保守返回 unknown；恢复读取已有配对结果，继续收尾，效果仍只发生一次 |
| 终态保存失败 | 当前调用不能返回 completed；恢复保留已配对效果，可重新请求最终回复，但不能再次执行工具 |
| 取消与期限 | 模型返回后、审批返回后分别触发取消或期限耗尽；提议不得被执行 |
| 轮数上限 | 一次模型轮数允许的工具效果可完成，下一请求返回 budget；终态恢复不重复效果 |
| 空闲撤销 | model 插件移除使 Loop 等待；缺少服务时无请求、无会话打开；重新安装恢复可用 |

每个已绑定回合还检查：`turn.start` 和 `turn.end` 各一次、结束状态正确、observer
与内核订阅负载一致、所有成功打开的 lease 均关闭、销毁后内核分配计数归零。
该分配计数只覆盖内核分配器，不是全运行库的堆泄漏检测。

轨迹只锁定必要偏序，例如审批在 pending 提交前，pending 提交在工具开始前，
效果在结果提交前，结果提交在 tool.result 前。没有锁定每次内部 save 或完整
事件列表；真实模型可以采用其他合法工具路线。

## 运行及证据

`make test` 和 `make check` 都运行 `test-cli-integration`。双平台验收要在两端分别执行，
保留同一提交的两份日志。测试只使用隔离的 HOME、TMPDIR、配置与回环模型。

| 执行环境 | 命令与检查范围 |
| --- | --- |
| Linux 原生进程 | `make test-posix-cli` 运行安装意图、进程心跳、实时终端及完整 `model_e2e.py`，包括已派发写入后强制退出与重开不重放。两个聚合目标都包含该组。 |
| macOS 独立命令 | 用真实 PTY 和回环模型验证系统探测、审批、等待与拒绝。无执行器时不得派发或报告执行进度。 |
| macOS 项目命令 | 使用完整签名客户端和隔离项目验证本机 helper、App Sandbox、进度、取消、文件效果与重启不重放。缺件和签名异常必须拒绝。 |

macOS 上 `make test-intent-progress test-shell-live-ui` 共用独立命令行测试。签名组件单独运行 `sh tests/macos_local_command_route.sh "/绝对路径/Dunlin Copilot.app" "/绝对路径/libdunlin-test.dylib"`，使用同源 Debug 包、独立测试库与新建目录。此检查覆盖真实子进程、写回、取消和拒绝，不覆盖 SwiftUI 人工审批。Linux 仍分别执行原脚本。

`make test-cli-integration` 在两端用真实 PTY 验证首包前的等待提示及五秒心跳。
`make test-cli-view` 用固定时钟检查首段输出、150 毫秒内的合并刷新、控制字符、
空行与结束后的迟到输出。

构建入口为 `make BUILD=<独占目录> test-agent-contracts`；其可执行文件为
`<独占目录>/agent-contracts-test`。本轮聚合入口为 `test-agent-suite`。需要现有桌面开发
依赖 json-c、curl 和 C11 工具链，无新增 Agent 框架或 Python 生产依赖。

测试创建 `/tmp/dunlin-contracts-*` 私有目录，正常完成后清理自己的检查点和锁文件。
它不读取 HOME、用户配置、凭据或 `dunlin-trial`，不执行 shell 工具或网络请求。
断言失败时保留该临时目录供诊断。测试只会操作自己创建的目录。

执行前按项目 [dunlin-validation](../.agents/skills/dunlin-validation/SKILL.md) 协调构建
目录，记录命令、退出码、OS/架构、工具链、测试源码及所链接归档的哈希。新的源码
或归档需要重新运行相关检查。完整内存安全结论要求运行库和测试一起以 sanitizer
编译，不能只给测试驱动加 sanitizer 再链接未插桩归档。

与已有测试保持分工：`tests/agent_unit.c` 检查真实桌面工具、进程取消、路径安全；
`tests/model_e2e.py` 检查 CLI、HTTP mock、PTY、SIGKILL 和复杂纠错；本测试补充外部
C 应用组装和精确保存故障。真实模型兼容性、文件系统断电耐久性、CLI 用户体验、
容器部署、ESP32/Jetson 实机与全系统资源消耗仍需各自证据。一次模拟保存错误不
证明真实磁盘发生了同类错误；内存工具的效果也不等于真实文件或系统命令效果。

## 方法来源与本地选择

- Pydantic 官方区分围绕模型的确定性代码单测与模型质量评测；`FunctionModel`
  可以控制工具调用并检查回填，通用 TestModel 则可能漏过目标分支。
  本地采用同一边界原则，以 C 回调实现，不引入该 Python 框架。
  [Unit testing](https://pydantic.dev/docs/ai/guides/testing/)
- Google ADK 明确区分 EXACT、IN_ORDER 和 ANY_ORDER 工具轨迹匹配。本地固定脚本
  检查必要 ID 和偏序；不将一条完整执行路线强加给开放式真实模型任务。
  [Evaluation criteria](https://adk.dev/evaluate/criteria/#tool_trajectory_avg_score)
- Anthropic 区分 transcript 与环境 outcome，建议独立试验环境和确定性判定，
  并指出过度固定工具路线可能误判合法解法。本地据此独立断言内存效果、持久状态
  与输出，而不是只接受一句成功声明。
  [Demystifying evals for AI agents](https://www.anthropic.com/research/demystifying-evals-for-ai-agents)
- Temporal 的故障测试指南强调部分失败、恢复和重复效果。本地使用公开服务表
  注入保存故障，沿用 DUNLIN 的保守 unknown/不重放契约；不照搬 Temporal 的自动重试
  行为，也不声称具备 Temporal 的工作流持久化能力。
  [Pre-production testing](https://docs.temporal.io/best-practices/pre-production-testing)
- τ-bench 按最终环境状态核对任务结果，并区分一次成功与重复执行的可靠性。本地
  采用独立环境状态断言；固定脚本的重复成功不是该论文的真实模型可靠性评分。
  [τ-bench](https://arxiv.org/abs/2406.12045)
- AgentEvals 提供轨迹、无序步骤和参数匹配等判定方式。本地只固定安全和持久化
  所必需的顺序与 ID 配对，不引入其 Python/JS 框架，也不对开放任务锁定唯一路线。
  [AgentEvals](https://github.com/langchain-ai/agentevals)

这些来源支持方法选择，不是 DUNLIN 行为的测试证据。未来可补独立固定的 v1/v2
检查点语料；本文件中的新测试并未实现这项格式兼容性语料，也不替代固定
DSH/Cordis oracle。

### macOS 验收包的 Worker 冷恢复

在仓根使用专属临时 HOME、TMPDIR 和 XDG 目录。准备已核验的
`org.dunlin.desktop.acceptance` 副本和同源测试宿主。构建宿主时可将该副本
放在 `$OUT/mount/Dunlin Copilot.app`，使用
`MAKEFLAGS=-j1 python3 -B scripts/build-desktop-test-macos.py "$OUT" --worker-guest-fixture`。
`$OUT` 位于仓内 `build/`，确认验收包的签名和 Worker 资产摘要后执行

```sh
python3 -B tests/macos_packaged_worker.py "$OUT/mount/Dunlin Copilot.app" \
  "$OUT/libdunlin-test.dylib" "$OUT/cold-start"
```

最后一个目录必须尚未创建。测试宿主只负责准备和禁用隔离插件。验收应用从自身签名包
恢复 Worker，两次启动各有一个助手，正常退出后助手消失。冷禁用只更新绑定，第三次启动
无助手。数据库应有三次绑定、两次退出结算，均为已报告，且没有模型工具调用或故障。
另用 `scripts/test-macos-worker-guest.sh` 核验固定
正式资源的角色、沙箱和客户端测试。两种测试均不覆盖真实窗口内的授权操作。
