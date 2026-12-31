# Dunlin Agent 静态库接入指南（HV-AGENT-1）

目标为 Ubuntu 18.04 AArch64 小端、glibc 2.27。以下路径相对解压根目录。组件来源、ABI、功能位、默认开关和摘要以包外可信索引为准。

## 先验包，再验证

按独立可信渠道提供的 SHA-256 校验包外索引，核对目标和归档摘要后，解压到只读或独占目录。拒收 `INTERNAL` 包。核对验证脚本摘要后，在源码树和 SDK 外的私有目录串行运行。`SDK` 为解压根的绝对路径，`OUT` 为新输出目录的绝对路径，只预建其父目录。

```sh
sh "$SDK/verify-sdk.sh" "$SDK" "$OUT" "$TRUSTED_SUMS_SHA256"
```

第三参数是可信索引中 **`SHA256SUMS` 文件的 SHA-256**，切勿用归档摘要或现场自算值替代。验证另需 C11、C++11、C++17（旧宿主）、binutils、GNU coreutils 和 findutils、Python 3（含 ssl）、openssl 命令和本机回环。无需官方运行目录。退出非零即停止接入，保留输出和链接图排查清单、库或示例错误。

## 编译与链接

在新的工作目录按下列顺序链接。C++ 示例将 `cc -std=c11` 换为 `c++ -std=c++11`，源文件换为 `host.cpp`。

```sh
cc -std=c11 -I"$SDK/include" -I"$SDK/deps/include" "$SDK/examples/host.c" \
  "$SDK/lib/libdunlin-embedded-agent.a" "$SDK/lib/libdunlin-identity.a" \
  "$SDK/lib/libdunlin-knowledge-graph.a" "$SDK/lib/libdunlin.a" \
  "$SDK/lib/libdunlin-kernel.a" "$SDK/lib/libjson-c.a" "$SDK/lib/libsqlite3.a" \
  -l:libcurl.so.4 -pthread -lm -Wl,-Map,host.map -o host
```

公共示例无需额外功能宏。使用 POSIX 接口的 C 源在系统头前定义 `_POSIX_C_SOURCE=200809L`。包内 SQLite 已用 `SQLITE_ENABLE_FTS5`、`SQLITE_THREADSAFE=1`、`SQLITE_OMIT_LOAD_EXTENSION` 编译，宿主无需重复定义。libyaml 已编入 embedded-agent，json-c 和 SQLite 使用同包静态库，许可见 `licenses/`。宿主提供支持 URL API 的动态 `libcurl.so.4`、pthread 和 libm，时区调度另需 zoneinfo。

## 宿主接线

启动前核对必需功能、接口版本、内核与 Agent ABI 和接口表大小，缺失或不兼容即拒绝启动。功能检查调用见 `include/dunlin/agent_sdk.h` 和 `examples/`。功能位不授予权限，Worker 握手只覆盖当前连接。

1. 宿主提供私有数据根、命名空间、存储、凭据、时钟、传输、取消与审批。用 `dunlin_open_with_transports` 打开，返回 NULL 时读错误缓冲区。按人隔离时，在空闲期用 `dunlin_set_session_owner` 绑定已认证身份。串行调用 `dunlin_turn_for_model`，传原始会话 ID。用完释放 `free(result.text)`，待 `dunlin_close` 返回 `AK_OK` 再释放借用的传输和回调上下文。
2. **显式预留写入窗口**。旧宿主默认不启用。内置循环空闲时按 `examples/effects.c` 设置 `ah_tool_reservation_v2`，填入 `AH_TOOL_RESERVATION_ABI_V2`、完整结构大小、`prepare`、`returned`、`finish` 和 `AH_RESERVE_EFFECT_WINDOW`。调用 `dunlin_set_tool_reservation(runtime, &window.base)`，返回 0 即停止，禁止降级。保持对象不变至解除绑定或关闭。窗口不足返回 `AH_BUDGET`，不派发。
3. 写工具设 `require_operation=1`，检查 `dunlin_set_approved_effects` 成功后才启用。逐动作核对最终主体、目标、参数、修订与期限。预留票据和进度事件均不能授权。
4. 按 `result.status` 处理回合。`AH_DONE` 表示完成，`AH_BUSY` 时先排查写锁和恢复状态，`AH_DENIED`、`AH_CANCELLED`、`AH_TIMEOUT` 或 `AH_FAILED` 时停止。遇 `AH_UNKNOWN` 或未结算写入，保留原操作 ID 和回执，只对账，禁止重放。

## 功能边界与恢复

库提供 Compact、身份与关系图、按人会话、原生工具与 Worker、审批恢复、事件、DSH 管理接口、MCP 客户端、Skills 依赖检查和单执行器调度。静态导入的 MCP 服务默认禁用，不执行动态脚本。禁用、撤权或目录变化后立即撤销旧视图和待决审批。

包内无 Node、pnpm、DSH、Cordis、官方插件或运行目录。宿主自行核验并部署后端、启动器和隔离环境。缺任一条件保持关闭，禁止自动下载、安装、编译或降低隔离要求。模型不得安装或授权。

升级前停写并保留旧包、可信索引和一致的状态备份。回退时停止全部写者，保留最新未决记录，按旧索引重新验包，整套换回旧头、库和依赖，重新编译并链接所有静态消费者。用旧包和对应摘要在新目录重跑三参数验证，核对状态兼容性和外部回执后再恢复服务。禁止混包或覆盖未决记录。

## 按人文件会话定时投递

只在同一份 SDK 带有 `schedule_files.h`、对应实现和 `examples/file_delivery.c` 时启用。旧包 `dunlin-agent-20261217.1` 无此接口。静态宿主须用新包整体重链。现有 `ak_plugin`、`ah_session_service` 布局和非定时文件行为不变。该能力属于受信宿主，不向模型暴露。

1. 宿主独占原私有文件根和唯一配套 SQLite 数据库，所有访问走同一串行队列。用文件型 main，正常日志和 FULL 同步。先调 `dl_schedule_store_schema`，将 `dunlin_open_with_transports` 创建的运行时和连接交给 `dl_schedule_files_bind_v1`。它返回借用句柄。失败必须停止使用这个实例。运行时成功关闭后再关数据库。每次冷启都要重新绑定。
2. 认证并用 `dunlin_set_session_owner` 设置主体，`dunlin_select_model` 选择原模型。宿主在自己的运行记录中保留 run、主体、原始会话 ID、模型路由及发生项。用 `dl_schedule_store_due` 扫描并验证时间规则，按先后顺序准备 1 至 64 项。保持输入、运行 ID 和批次只读直至返回。
3. 直接调用 `dl_schedule_files_turn_v1(files, scope, items, count, run, decision_ms, hooks, tools)`。不要另写占位消息或另调 admit。函数连接当前修订的提示，按 Compact 真实追加的 user 序号准入。检查点和全部准入共用一个短事务。提交点在 SQLite，文件是完成发布后的常规存储。两者没有跨文件系统的同时可见保证。原单写锁下完成文件原子替换、目录同步和暂存清理，再进模型。临时检查点含会话内容，数据库、WAL 和备份必须按会话数据保护。
4. 任何返回均用 `dl_schedule_store_receipt` 核对 run 和每个发生项。未提交时原到期项仍可扫描。提交后不重复注入输入。文件或确认失败返回 AH_UNKNOWN，重启后在独占租约下核对原路由和回执。如需继续，按原身份和模型调用 `dunlin_turn_for_model`，传 NULL 输入。该调用会恢复文件并尝试继续原回合，遵守原授权和未知效果保护。外部改写、损坏或未决效果须人工核对。不要为了清除暂存而伪造完成或删除数据库。
5. 按实际终态调用 `dl_schedule_store_finish`。确认中断后才使用身份级 recover。待发布时禁止新定时批次、旧投影和按人清理。回退到旧包前先排空并确认没有未发布记录，停止所有实例，保留配对备份。切勿并行运行未绑定的文件客户端。

链接顺序沿用 embedded-agent、Compact、kernel、json-c、SQLite 及原平台依赖。无需桌面库或常驻服务。故障注入示例应在独占空目录运行。

文件投递从 SDK ABI 1.1 起可选。启动时用 `DL_SDK_REQUIRED_V1 | DL_SDK_FEATURE_SCHEDULE_FILES` 检查，旧库拒绝该位。默认必需集仍为 `0x1fff`。需要此能力的静态宿主须使用同一清单中的头库重新链接，且检查通过后才能绑定。禁止降级到先投递后补写回执。

## 无模型单动作写入

SDK ABI 1.2 新增可选位 `DL_SDK_FEATURE_LOCAL_ACTION`（`0x4000`）。旧必需集保持 `0x1fff`，同时使用文件投递和本接口时要求 `0x7fff`。新头与静态库要整套切换并重链。旧库缺位时保持本机写入关闭。能力只证明接口可用，插件、本人审批、设备和 Worker 仍由受信宿主提供。

以下代码展示一次调用的最小边界，C11 与 C++11 共用。完整可运行宿主见 `examples/local_action.c`。该示例只在独立临时目录写测试文件，包含故障注入和强杀子进程。不要把示例审批决定用于产品。

```c
#include <dunlin/agent_sdk.h>
#include <dunlin/compact/local_action.h>
#include <stdlib.h>

static ah_status submit_one(const ah_local_action_v1 *service,
    const char *owner, const char *conversation, const char *request_id,
    const char *exact_scope, size_t size)
{
    dunlin_agent_sdk_v1 need = {sizeof need, DL_SDK_VERSION_V1, AK_ABI,
        DUNLIN_AGENT_ABI, DL_SDK_REQUIRED_V1 | DL_SDK_FEATURE_SCHEDULE_FILES |
        DL_SDK_FEATURE_LOCAL_ACTION};
    dunlin_agent_sdk_v1 actual;
    if (dunlin_agent_sdk_check_v1(&need, &actual)) return AH_DENIED;
    ah_result r = ah_local_action_run_v1(service, owner, conversation,
        request_id, "native_action", exact_scope, size);
    free(r.text);
    return r.status;
}
```

1. 每个在途请求保存只读快照。`ah_local_action_v1` 填 `AH_LOCAL_ACTION_ABI_V1`、`sizeof`、`agent`、`reservation`、`effects`、`current`。`ah_agent` 的 `model` 和 `model_config` 都置空。绑定 `ah_linux_sessions` 打开的原私有会话根和仅包含获准工具的快照。`hooks.user` 绑定认证主体、epoch、请求代次、策略、目标、插件版本和最终参数。`current` 回调每次从实时授权源核对，必须检查方法及参数白名单。`tools.check` 可重复调用，须无副作用且明确要求审批和写效果。
2. `owner`、`conversation`、`request_id` 各为 1–64 字节的字母、数字、下划线或连字符。请求号按人和会话保持唯一，重启后保持稳定。与按人模型会话共享存储、租约实现和清理规则，使用独立的无模型配置键。宿主仍须串行调度同一主体的模型、定时投递和本机动作。参数如 `{"method":"rgb_start","arguments":{}}`，字节数不含末尾 NUL。私有检查点保存精确参数，禁止传密钥、审批引用或原始语音。
3. `limits` 给出有限的整次动作和工具超时。必需单调时钟 `now_ms`、取消 `cancelled`、本人单次决定 `approve`，只有 1 为批准。审批等待必须能被取消和超时唤醒。绑定 v2 的 `AH_RESERVE_EFFECT_WINDOW`，预留回调不授予权限。使用 `ah_approved_effects_v1`，由宿主提供系统随机源和批准执行回调。目录绑定设 `require_operation=1`，`execute` 可用 `dl_tool_catalog_execute`。在受信写锁内再次核对当前约束，以 SDK 已持久化的 64 位十六进制操作号对接外部效果日志、受控 Worker 和回读。禁止直调 `tools.call` 或另造操作号。
4. 成功返回 `AH_DONE` 及脱敏回读摘要。原始执行输出仅供受信预留回调处理。`AH_RESERVATION_PAIRED_COMMITTED` 证明执行回执已配对保存，仍需按状态区分成功和已知失败。批准后取消、窗口缩短或权限失效可阻止未派发的效果。确认回读后才到达的取消不会抹去已完成的效果。`AH_BUSY` 可能是租约冲突或已结算请求，禁止通过更换请求号重试。
5. 异常或启动后，用 `char request[65], operation[65]` 调用 `ah_local_action_pending_v1(sessions, owner, conversation, request, operation)`。`AH_UNKNOWN` 表示该配置仍有待决项，按同一请求和操作号查外部日志、设备实际状态或人工协调。禁止重放、删检查点、自动消除待决或用新会话绕开。`AH_DONE` 仅表示没有待决项。其他返回值均需阻断，先排查租约、数据与读取条件。接口不提供强制清除功能。
