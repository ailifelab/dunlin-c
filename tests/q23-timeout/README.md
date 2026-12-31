# macOS 超时专项复跑

在仓库根目录用 macOS arm64、Python 3.12 和 Apple clang。测试进程只连接自己的 127.0.0.1 临时端口。若执行环境拒绝回环绑定，须按宿主规则允许回环后再运行。无需运行 GUI、随包命令、账号、真实模型或外部服务。不要将新桌面对象与旧静态归档混链。只读使用主线有标记的全量构建。

| 参数 | 主线通知 | 原位受测库 |
| --- | --- | --- |
| mac3 | reports/q23/lead/mac3.ready | Xcode Debug 原包内的 Dunlin Copilot.debug.dylib |
| sdk5 | reports/q23/lead/sdk5.ready | build/q23-e/libdunlin-test.dylib |
| mac2 | reports/q23/lead/mac2.ready | Xcode Debug 的 Dunlin Copilot.app/Contents/MacOS/Dunlin Copilot.debug.dylib |
| sdk3 | reports/q23/lead/sdk3.ready | build/q23-c/libdunlin-test.dylib |
| sdk2 | reports/q23/lead/sdk2.ready | build/q23-b/libdunlin-test.dylib |

[original.py](original.py) 记录应用绝对路径。运行前检查通知与库指纹，原包同时核启动器及随包命令的哈希。结束后再核输入。重建期间不启动，不用旧文件补签。证据的完整路径为 `reports/q23/timeout/<批名>`。每个输出名仅能使用一次。以下每个脚本都以新目录运行，不会把失败重试为成功。

## 只读既有证据

```sh
P=/opt/homebrew/opt/python@3.12/bin/python3.12
T=tests/q23-timeout
R=reports/q23/timeout
shasum -a 256 -c --quiet "$R/SHA256SUMS"
shasum -a 256 -c --quiet "$R/SHA256SUMS.sdk3"
shasum -a 256 -c --quiet "$R/archive-mac3.sha256"
shasum -a 256 -c --quiet "$R/archive-fix4.sha256"
shasum -a 256 -c --quiet "$R/fix4-b.ready"
"$P" -B "$T/compare.py" mac3 sdk5
"$P" -B "$T/progress_audit.py" mac3 sdk5
"$P" -B "$T/input_check.py" mac3-input sdk5-input
"$P" -B "$T/diagnostics.py" fix4-b-matrix
"$P" -B "$T/empty_result.py" fix4-b
"$P" -B "$T/verify_fix4.py" fix4-b
"$P" -B "$T/history.py"
"$P" -B "$T/review.py"
"$P" -B "$T/diagnostics.py" sdk2-matrix
"$P" -B "$T/diagnostics.py" mac2-matrix
"$P" -B "$T/input_check.py" mac2-input sdk3-input
"$P" -B "$T/summarize.py" | cmp - "$R/summary.json"
```

下列命令逐条执行，各自应保留退出 1。sdk3 的 aux-control-limited 未注入即在首个可见请求前退出，旧采集器缺少该次零请求的快照。incident.py 只读这次已归档现场，逐案列出另 31 场及失败那一场的单次耗时，整批仍然失败。empty_result.py 单独检查已有结果的提示。

```sh
"$P" -B "$T/diagnostics.py" sdk3-matrix
"$P" -B "$T/compare.py" sdk2 mac2 sdk3
"$P" -B "$T/incident.py"
"$P" -B "$T/progress_audit.py" mac2 sdk3
"$P" -B "$T/empty_result.py" mac1 sdk2 mac2 sdk3
"$P" -B "$T/empty_result.py" mac3 sdk5
```

history.py 核 Q21、Q22 旧日志与当时的结果清单，不会启动历史二进制。文件创建和末次写入仅供对照当时可能并行的进程，复制后会改变。review.py 对已保存的 mac1、sdk1、取消证据运行交叉检查及 12 个仅修改内存的负例。diagnostics.py 核对修复候选同一轮的进度行、时限来源、耗时、未执行计数、重开结果和原始失败，同时在内存中构造多写一行、串轮、错误阶段、额外字段四类负例。progress_audit.py 将缺快照的场次判为失败并检查其余场次，另外核查预算、提前截止、请求和整轮超时混淆、未执行提案提示反转。它们不接受 `-O`。

## 运行全套专项

compare.py 要求按运行时间传入批名，输出每个进程的单次 CPU 和墙钟，跨组只比较可复验的行为，不要求不同候选的耗时相同。summarize.py 校验各批的原始输入与当时的构建通知，成功只表示汇总可复算，产品结论见输出中的 status。旧批归档为 archive-mac2、archive-sdk3 与 archive-input，最后一份仅保留新增或修改过的输入。旧批的 check.py 会查当前文件指纹，测试脚本或应用更新后应查看原批审查日志及归档。

下列块运行一次主线新包。独立 SDK 对照把第一行的 `mac3` 改为 `sdk5`。原位应用已重建时，用主线新的 `macN.ready` 对应批名。旧包只能使用已保留日志复核。顺序执行，不并行重试。所有子进程使用私有 HOME 和临时目录。

```sh
key=mac3
set -eu
set -C
umask 077
P=/opt/homebrew/opt/python@3.12/bin/python3.12
T=tests/q23-timeout
R=reports/q23/timeout
batch="$key-$(date -u +%Y%m%dT%H%M%SZ)"
test -s "reports/q23/lead/$key.ready"
"$P" -B "$T/original.py" "$batch-original" "$key"
raw=0
"$P" -B "$T/run.py" "$batch-matrix" --library "$key" || raw=$?
printf 'matrix raw exit %d\n' "$raw"
test "$raw" = 1
"$P" -B "$T/check.py" "$batch-matrix" >"$R/$batch-matrix.tsv" 2>"$R/$batch-matrix.audit.log"
"$P" -B "$T/diagnostics.py" "$batch-matrix" >"$R/$batch-diagnostic.tsv" 2>"$R/$batch-diagnostic.log"
"$P" -B "$T/cancel.py" "$batch-cancel" "$key"
"$P" -B "$T/compat.py" "$batch-compat" "$key"
"$P" -B "$T/compare.py" "$batch" >"$R/$batch-cpu.tsv" 2>"$R/$batch-cpu.log"
"$P" -B "$T/progress_audit.py" "$batch" >"$R/$batch-progress.log" 2>&1
```

单独执行 `"$P" -B "$T/receipts.py" "$batch-receipts" "$key"` 和 `"$P" -B "$T/empty_result.py" "$batch"`。前者用独立 C 宿主检查 15 组纯呈现，后者核对矩阵里实际投影的提示。mac3 与 sdk5 两条命令均退出 1，修复后均应退出 0。使用 set -e 时在独立子 shell 执行并记录各自退出码。修复后同一批名的全部数据齐备时，可运行 `"$P" -B "$T/verify_fix4.py" "$batch"`，核对回执、继续权限和用户提示。

独立补测输入提交后的首次回调。使用上面的 P、T、R、key 变量。每库各运行一次，单独起批，先完成 mac3 再运行 sdk5。首次 chat.commit 回调停 2 秒，显式 1500 ms 时两个原断言均退出 1，缺省时均完成。input_check.py 检查真实暂停、原断言位置、HTTP、工具、最终结果、落盘和重开。不能用它补写先前未注入的 sdk3 现场。

```sh
batch="$key-$(date -u +%Y%m%dT%H%M%SZ)"
raw=0
"$P" -B "$T/run.py" "$batch-input" --library "$key" \
  --case context-input-limited --case context-input-default \
  --case aux-input-limited --case aux-input-default || raw=$?
test "$raw" = 1
"$P" -B "$T/input_check.py" "$batch-input" >"$R/$batch-input.tsv" 2>"$R/$batch-input.audit.log"
```

单独复现一个停点时，另起新批名运行下列示例。仅运行缺省对照时原命令应退出 0。

```sh
batch="lock-$(date -u +%Y%m%dT%H%M%SZ)"
raw=0
"$P" -B "$T/run.py" "$batch" --library "$key" --case context-lock-limited --case context-lock-default || raw=$?
test "$raw" = 1
"$P" -B "$T/check.py" "$batch"
"$P" -B "$T/diagnostics.py" "$batch"
```

原入口和 cancel.py 均须退出 0。完整矩阵的 10 个显式故障场景必须让原六阶段断言失败并保留原退出 1，另 22 个退出 0。缺失结果、其他异常、输入漂移、断言改变或未命中注入均不能判定复现成功。check.py 对照当前实际输入指纹，换包后使用落盘的审查日志、构建通知和哈希清单。不要复制应用脱离 bundle。

## 零执行修复的私有复验

使用主线 sdk5 同批内核、运行时与固定版本依赖，重编桌面 C 文件。只写本组目录。先核对 fix4-source 的输入和补充头，原始新旧字节必须与 [READY4.md](../../reports/q23/timeout/READY4.md) 的单行差异相符。主线若更换了 sdk5 依赖，保留旧证据，停止该命令。实际批名为 fix4-b，以下复跑生成独立名。首轮缺少平台头的编译日志仍在 fix4-link 中。兼容性投影和纯呈现均无模型操作。

```sh
set -eu
set -C
umask 077
P=/opt/homebrew/opt/python@3.12/bin/python3.12
T=tests/q23-timeout
R=reports/q23/timeout
key="fix4-$(date -u +%Y%m%dT%H%M%SZ)"
"$P" -B "$T/private_link.py" "$key"
shasum -a 256 -c --quiet "$R/$key.ready"
"$P" -B "$T/receipts.py" "$key-receipts" "$key"
raw=0
"$P" -B "$T/run.py" "$key-matrix" --library "$key" \
  --case aux-lock-limited --case aux-sync-limited --case aux-wire-limited \
  --case context-lock-limited --case context-sync-limited --case context-wire-limited \
  --case aux-control-limited --case context-control-limited \
  --case aux-callback-limited --case context-callback-limited \
  --case context-sync-default --case aux-lock-default || raw=$?
test "$raw" = 1
"$P" -B "$T/check.py" "$key-matrix"
"$P" -B "$T/diagnostics.py" "$key-matrix"
"$P" -B "$T/empty_result.py" "$key"
"$P" -B "$T/original.py" "$key-original" "$key"
"$P" -B "$T/cancel.py" "$key-cancel" "$key"
"$P" -B "$T/compat.py" "$key-compat-open" "$key"
"$P" -B "$T/verify_fix4.py" "$key"
```

该 12 场子集保留 8 次定向原断言失败。verify_fix4.py 同时检查旧库 15 场中原始的两项失败、修复候选其余 13 组提示的字节一致性、独立时钟与回执。仅允许首次提案后锁等待、同步延迟两组零执行尾句改变。每组标识在各自的轮次内核对，跨进程不比较随机标识或绝对耗时。

## 场景与时钟

* 两种夹具 context 和 aux 分别定位第 3、1 次主请求。显式组直接调用原 task、task-deadline 用例，缺省组只省略 task_timeout_ms，均设置 timeout_ms 为 5000。另有 600/8000 等原始预算。
* control 无干预。sync 对目标后的第一个 WAL xSync 一次延迟两秒。lock 用独立进程对同一个私有数据库持有 BEGIN IMMEDIATE 两秒后回滚。wire 在发响应头前等待两秒，gil 用专用 Python 线程持有解释器锁两秒。callback 在指定 tool.post_execute 回调中停两秒。measure 只在原生调用返回后推迟调用方看到结果。pressure 最多向独立数据库写入 600 个 1 KiB 小事务，间隔至少 20 ms。
* 只在本组 .work 下编译 VFS 计时探针。子进程使用新 HOME、CFFIXED_USER_HOME、XDG 目录、SQLite 临时目录及工作区。工具由合成服务提出，限只读，审批回调始终拒绝。每场输入只发一次。按独立进程串行，关闭后清除私有目录。
* timeline.csv 使用 CLOCK_MONOTONIC 相对微秒，mark 0 和 99 分别为 C 入口和返回点。阶段号为服务端解析到的请求序号，同号事件可处于不同线程。CPU 列为所在原生线程，汇总的 cpu_ms 为测试进程 CPU。原生与 Python 两种定时采样不能代表全机调度。
* observation.json 的 handlers 与 injected 中的绝对微秒减 originUs 可对齐原生时钟。wireUs 从 Python 调用前起算，原脚本 segments.sdkReturnMs 是 Python 取得返回值的时间。sent 表示服务端写出，是否接受另看请求结束事件。工具实读核对开始、返回、结算、结果、源文件内容和回执，另以取消组文件访问时间复核。重开两次须无变化。
* 每次已有记录的超时轮只允许一条进度。请求阶段从事件到首次响应或请求结束，事务开启和提交字段为本轮会话保存的单次最大值，回调只测模型统计和工具返回通知。可能包含线程等待，不能据此断定网络、磁盘、锁或模型的物理故障。零表示毫秒分辨率以下或缺少观测，界面不展示该数值。
* compat.py 只用本组新建数据库和仓库隔离测试写者预置合成历史记录，使用正常主连接恢复、两次只读和重开核对。单独用 `"$P" -B "$T/cold.py" "$batch-cold" "$key"` 检查无主连接期间同一记录的读取边界。本轮 mac2、sdk3 的 cold.py 都在保存八阶段记录后退出 1，详情见 stages.json。两项不运行任何模型和工具。失败时不要修改写者保护或重试覆盖原日志。
