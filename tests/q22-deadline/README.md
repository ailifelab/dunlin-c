# Q22 · macOS 桌面任务总限离线复验

从仓库根运行。需要 macOS、系统 Python 3、clang、SQLite 开发头和测试动态库。仅编译原 `storage_probe.c` 到自有临时目录。沙箱必须允许绑定 `127.0.0.1` 的临时端口。全过程不需要外部网络、真实凭据、模型服务、App 构建、容器或桌面会话。

```sh
python3 -IB tests/q22-deadline/run.py build/q21-fx11/libdunlin-test.dylib --run old-local
python3 -IB tests/q22-deadline/audit.py old-local
```

新库替换首个位置参数。库应与现有测试 SDK 的 C ABI 一致，链接能被此计时器观察到的系统 SQLite，并支持原生桌面工具、轨迹和只读视图。

```sh
python3 -IB tests/q22-deadline/run.py /absolute/path/to/libdunlin-test.dylib --run candidate-local
python3 -IB tests/q22-deadline/audit.py candidate-local
python3 -IB tests/q22-deadline/audit.py candidate-local --require-distinct
```

第三条是单独的诊断对照，旧库预期退出 1。它只要求三个不同截止点的前台正文存在差异，仍需人工复核文案是否准确。普通矩阵分别验收总限、单次请求和主动取消的事实及用户结果。运行名必须全新，省略 `--run` 用 UTC 时间生成，省略库参数用指定旧库。选跑示例如下，选跑结果不能用于全量审计。

```sh
python3 -IB tests/q22-deadline/run.py --case unset-proposal --case zero-proposal --case limited-proposal
python3 -IB tests/q22-deadline/run.py --case limited-returned --case limited-main --case limited-base
python3 -IB tests/q22-deadline/run.py --case limited-cancel-sync --case limited-start --case limited-admission
```

## 矩阵

三组前缀 `unset`、`zero`、`limited` 分别省略 `task_timeout_ms`、显式传 0、显式传 1500。下表的数字为 HTTP 到达数 / 工具实际返回数。请求预算单位为毫秒。

| 后缀 | timeout_ms | 阻塞或取消点 | 未设置及 0 | 1500 |
| --- | ---: | --- | --- | --- |
| base | 5000 | 摘要只发半截 JSON | 完成 10/4 | 总限 6/4 |
| proposal | 5000 | 第三次 HTTP 后首次 WAL 同步 | 完成 10/4 | 总限 3/2 |
| returned | 5000 | 第四次读取已返回，随后首次 WAL 同步 | 完成 10/4 | 总限 4/4 |
| cancel | 5000 | 收到挂起摘要信号即请求取消 | 取消 6/4 | 取消 6/4 |
| cancel-delay | 5000 | 先阻塞，再在挂起摘要时取消 | 第三次 HTTP 后阻塞，取消 6/4 | 启动计时前阻塞，取消 6/4 |
| cancel-sync | 5000 | 第三次 HTTP 后在阻塞窗口内发取消 | 取消 3/2 | 取消 3/2 |
| main | 600 或 5000 | 第五次主请求等不到首字节 | 600 单次超时 5/4 | 5000 请求被总限终止 5/4 |
| short | 600 | 摘要挂起，单次超时后缩小 | 完成 10/4 | 预算足够时完成 10/4 |
| short-delay | 600 | 第三次 HTTP 后首次 WAL 同步 | 完成 10/4 | 总限 3/2 |

另有三项，`limited-admission` 在 SDK 调用开始后的首个 WAL 同步延迟，预期该点早于 `turn.start`，仍进入 6/4。相同延迟在 `limited-start` 的 `turn.start` 回调后首次 WAL 同步生效，预期总限 0/0。`original-request` 沿用原对照 600 ms 单请求及 8000 ms 总限，预期完成 10/4。所有注入都限定一次 2000 ms，底层同步照常执行，保留原返回码。若负载过高导致提前截止，保留失败场次，禁止重写原预算或修改期望。

## 证据读法

* `run.py` 每场新进程、临时 HOME、XDG、临时目录、工作区和 DB。75 秒为夹具异常看护上限，不是产品时限。单次 `dc_run_with_secret`，只读文件，不调用重试或恢复入口，审批回调总是拒绝。测试发信和查询不操作真实模型或外部服务。
* `drive.py` 复用原 `Meter`、`TimeoutPeer`、文件和答案。使用原始 SSE 主请求及 JSON 辅助摘要。模型依次提议四次不同读取，第五次报上下文溢出。大摘要故意不闭合，恢复路径必须分成三个小摘要，随后一条主请求返回唯一答案。主请求挂起对照在第五次只接收和验参。
* `checks.py` 将 `tool.post_execute` 与同一 ID 的开始、终结、提交、文件访问时间、原文回执、下一请求携带内容交叉核验。文件访问时间仅佐证访问过哪些文件，不能计数底层 read 系统调用。未执行的第三条配对记录单独计数。要求文件系统支持 atime，禁用时不可认定通过。
* 验收包括前台 `delta`、SDK 直接返回、`dc_messages`、`chat.outcomes`、SQL 状态、轨迹及两次关库重开。核对未重复访问、无新增运行或请求、无半截回答、无授权记录。关闭后重开同一进程内的数据库，未测试进程崩溃恢复或真实窗口渲染。
* `reports/q22/deadline/<run>/inputs.json` 记录命令、库与输入指纹。每场 `observed.json` 保存请求、事件、前台及三次快照，`storage.csv` 是 VFS 原始计时，`run.log` 保留异常，`checks.json` 记录分项结果。根部有 `summary.json` 和 `SHA256SUMS`。校验可在该场次根目录运行 `shasum -a 256 -c SHA256SUMS`。
* CSV 的 stage 0 是 SDK 调用入口，1 到 10 是 HTTP 序号，40、44 为特定场次附加的 `turn.start` 和第四个 `tool.post_execute` 记号，99 为 SDK 返回。只认 kind=1、operation=sync、delay_ms=2000 的目标 WAL 同步。不同线程的 wall_us 可以重叠，不把总和视为整轮耗时。
* `audit.py` 只读取完整 30 场和当前输入，检查清单、结果和八个内存反例。输入如已变化会拒绝背书。首次运行有失败时先查单场日志和摘要，换新名称复跑，历史证据保留。
