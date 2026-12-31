# 暂停日程与 20261220.1 的离线切换

**不能让固定版 `.1` 直接读取含暂停项的库。** 它把 `state=4` 报成存储错误。使用候选配套的 [schedule-compat](../hosts/agent-sdk/schedule-compat.c) 先准备降级，回到候选前显式恢复。恢复后记录仍然暂停。普通打开、投递恢复和 SDK 建表不会代替这些操作。

本工具只处理已有的私有 SQLite 主库。每次处理该库的全部身份及会话。一个身份对应一个文件时，对所有待切换文件逐一执行，直到全部通过才启动目标宿主。事务只覆盖单个文件。不要并行运行两代客户端。

## 交接步骤

1. 确认目标版本、私有库绝对路径和对应的文件根。停止所有调度器、C/Qt 宿主、管理器和后台写者。由切换程序独占整套数据和启动权，直到目标宿主接管。保留可核验的成套备份，包括 SQLite 已提交的 WAL 内容、文件检查点和动作日志。
2. 在任何写入前用 `status` 核对模式及数量。按原主体、会话、模型和动作号核对未结效果、设备读回、W13 未发布输入。工具只检查日程回执及可选的 `dunlin_file_inputs`。它不读取外部动作日志、账号或硬件。未知效果须单独核对，不能重发。
3. `TOOL` 指向本轮可信工具，`DB` 为已确认的私有库绝对路径。以下两段用于不同时间的交接。每步非零都停止，不启动目标宿主。

降至 `.1`，保留 `prepare-downgrade` 的计数供以后核对。

```sh
"$TOOL" status "$DB" &&
"$TOOL" prepare-downgrade --all-identities "$DB" &&
"$TOOL" check-legacy "$DB"
```

升级时再次停写、备份和核对，在新版任何恢复或建表入口前执行。

```sh
"$TOOL" status "$DB" &&
"$TOOL" restore-upgrade --all-identities "$DB" &&
"$TOOL" check-current "$DB"
```

4. 在启动脚本里把相应的 `check-legacy` 或 `check-current` 作为切换放行条件。检查返回后工具会释放锁，外层仍须保证交接期间没有其他启动者。检查不会启动应用、恢复文件、结算回执或批准任何动作。没有准备过的库也须显式执行准备，避免检查完后又写入 4。原版程序自身没有新入口，绕过检查直接打开仍有原风险。
5. 恢复后按原日程详情、暂停列表和历史回执核对。启用仍需通过现有受保护入口单独确认，原时间已过的项可能在**启用后**到期。不要用取消、删除、手写状态或重送输入来实现迁移。

## 状态和故障

| 输出 | 含义 |
| --- | --- |
| `mode=current`、`paused` | 工作树正常模式及实际状态 4 的条数。原生状态值依次为活动 1、耗尽 2、取消 3、暂停 4 |
| `mode=legacy`、`held` | 已准备好用 `.1` 表示状态。受保护暂停项与真实耗尽项都读作 2，扫描不返回、准入拒绝，`.1` 不能编辑耗尽项，可以按准确版本取消 |
| `converted`、`skipped` | 本次改变状态的行数，以及本次兼容期间旧端已改动或移除的标记数。首次恢复输出本轮跳过数，之后清零。相同方向重试转移数为零 |
| `running`、`unpublished`、`unknown` | 运行中的投递数、是否有未发布输入、已记录的未知效果数。前两者非零阻止迁移及切换检查。未知效果保持原值，不能据此认定执行成功 |

同一兼容周期内，准备时的 `converted` 应等于升级前的 `held + skipped`。全部标记已经失效时，恢复仍需执行以解除兼容期写入限制。状态检查只返回统计，不打印身份、路径、标题、正文、规则或底层 SQL 错误。

| 返回值或错误分类 | 操作 |
| --- | --- |
| 0 | 命令完成。只有匹配目标版本的切换检查能作为日程格式放行依据 |
| 64 | 参数错误。写命令必须明确指定 `--all-identities` |
| 1，`open`、`lease`、`busy`、`setup`、`journal` | 核对绝对路径、属主、独占权和日志。拒绝新建、链接、非普通文件和不可写迁移。不要删除锁文件或关掉日志 |
| 1，`mode`、`pending` | 检查版本和方向。运行中或未发布时由原版本在原租约下按[文件投递恢复契约](agent-sdk-consumer.md)核对处理。切勿为迁移伪造完成或清空数据 |
| 1，`schema`、`integrity`、`metadata`、`record`、`mixed`、`marker` | 库、记录或迁移依据不可信。停写并保留现场，核对配对备份及实际效果。不要猜测哪些 2 原来是暂停 |
| 1，`write`、`verify`、`commit`、`rollback`、`close`，或进程丢失 | 保留所有数据库旁文件。再次运行 `status` 核实冷开结果，如有可用原状态，排除故障后重试同方向，再做切换检查。不能仅凭最后一行输出推断提交结果 |

## 事务和边界

- 使用 SQLite 3.34 及以上、标准表定义、正常磁盘日志、完整同步和 `BEGIN EXCLUSIVE`。检查命令启用 `query_only`，允许 SQLite 在冷开时处理热日志和 WAL 共享索引。`status` 只是查询快照。两个切换检查和两个迁移命令还会按顺序尝试现有的 `identities.lock` 和 `desktop.lock`，支持桌面 `Identities/<id>` 子目录。独立 SDK 的宿主租约仍由调用方提供。
- 初次准备在主库建立 `dunlin_schedule_compat_v1` 及 `dunlin_schedule_compat_paused_v1`。每条暂停项保存身份、会话、编号、修订、目标时间和覆盖完整原记录的摘要，不另存明文指令。只将其状态从 4 改成 2，原修订和时间不变。未改动的真正耗尽项没有标记。
- 兼容期间的三个触发器拒绝写入旧版不认识的状态。取消、删除、改键、字段实际变化或同键重新插入会在旧端原事务内使对应标记失效。包括相同版本、相同内容和相同 rowid 的替换。事务回滚保留原标记。原值写回不影响恢复。
- 升级先校验表、触发器、计数、回执、身份及每条存活标记的内容摘要和状态。只撤下本工具逐字核对过的兼容触发器。准确命中的 2 改回 4，再复核、清空标记、提交。保留空标记表及正常模式记录用于识别重试。任一拒写、静默跳过、意外触发器写入或额外外键级联都使迁移失败。两代宿主均须维持正常的 SQLite 触发器与事务语义。
- 存储层按既有接口把时间规则视为不透明字段，实际启用仍由宿主校验。工具不具备业务权限，不管理动作审批，也不会调用投递。摘要用于检查一致性。拥有整库任意写权限者可同时伪造元数据、记录或移除全部迁移依据，仍需可信私有目录、备份和外层发布控制。

## 独立构建与复跑

在仓库根运行，批次号必须未使用。脚本为两代存储独立编译 C11 和 C++11 消费端，构建本机工具并对隔离合成库实测。普通版工具位于 `.tmp/q21-compat/<批次>/bin/schedule-compat`。故障注入版 `fault` 仅供测试。可在末尾再传匹配的 Command 和桌面测试动态库以验证真实 CLI 暂停及服务读回。

```sh
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin /bin/bash tests/q21-schedule-compat/run.sh mac21 plain
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin /bin/bash tests/q21-schedule-compat/run.sh mac22 sanitize
```

macOS 使用本机 SQLite，从发布提交 `d8e8a11dab8b6a7a9281b3894d27ae69e92affbc` 提取旧存储并与固定包头比对。Ubuntu ARM64 由主线程在已隔离的对应来宾内运行下列命令，每台执行本机的一行。来宾仅需[最小输入清单](../reports/q21/compat/linux-inputs.sha256)中的相对路径及已就绪的 GCC、G++、ar、Python 3、Bash 和校验工具，不需要 Git 或网络。

```sh
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin /bin/bash tests/q21-schedule-compat/run.sh bionic21 plain
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin /bin/bash tests/q21-schedule-compat/run.sh noble21 plain
```

来宾直接链接固定包的 `libdunlin-embedded-agent.a`，两版都链接同一份 `.1` 的 `libsqlite3.a`。默认固定包位于 `dist/dunlin-agent-20261220.1/sdk`，可在 `env -i` 后传入 `Q21_FIXED_SDK=/绝对路径/sdk` 指向已核验副本。日志、命令及摘要在 `reports/q21/compat/<批次>/`。原探针预期保留一行未经准备时的 `INCOMPATIBLE`，C 和 C++ 各一次。应逐项核对后续兼容路径、最终 `PASS entire migration suite` 及 `exit_code=0`。详见[本轮报告](../reports/q21/compat/REPORT.md)。
