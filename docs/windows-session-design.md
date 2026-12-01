# Windows 会话存储后端契约

Windows 后端必须实现现有 `ah_session_service`，保持快照是真源、单写租约、原子替换
和保守恢复语义。它不是新的会话格式，也不在本阶段引入 append-only 真源。

## 路径和身份

- 配置入口仍接收 UTF-8；进入 Win32 文件 API 前使用 `MultiByteToWideChar` 严格转换，
  拒绝非法 UTF-8、NUL、设备路径和超长结果。
- 会话 ID 继续只允许 ASCII 字母、数字、`-`、`_`，最多 64 字节。文件名仍为
  `<id>.json`、`<id>.lock` 和 `.<id>.tmp`。
- 会话目录使用 `CreateFileW` 加 `FILE_FLAG_BACKUP_SEMANTICS` 打开；拒绝 reparse
  point。创建目录时使用当前用户可访问的私有 ACL；打开已有目录时验证所有者和 DACL，
  不能仅依赖隐藏属性或路径前缀。
- 字节存储在生命周期内保留验证后的目录句柄和 `FILE_ID_INFO`。每次租约、读取、
  保存或列表操作前重新打开配置路径并核对卷号与文件 ID；目录被改名且原路径出现
  替代目录时拒绝操作。最终文件仍再次拒绝 reparse point，不跟随 junction、symlink
  或云文件占位符逃逸到目录外。该身份检查依赖配置目录及其父目录受信任这一既有
  前提，不宣称提供对同一用户持续竞态改名的系统沙箱。

## 租约和读取

- `open` 用 `CreateFileW(..., shareMode=0, OPEN_ALWAYS)` 持有 `<id>.lock`，直到
  `close`。sharing violation 映射为 `AH_BUSY`，其他错误映射为 `AH_FAILED`。
- 锁文件必须是普通磁盘文件且不是 reparse point。不得删除后重建正在持有的锁文件。
- 快照读取打开一次句柄后检查类型和最大 32 MiB，再从同一句柄读取到底。原子替换后
  已打开句柄仍代表一次已提交版本；不读取 `.tmp`。
- 不存在快照返回新会话所需的 NULL state；格式、JSON 和大小错误返回失败。

## 保存和崩溃边界

1. 删除本租约遗留且未被占用的 `.<id>.tmp`，然后用 `CREATE_NEW` 建立临时文件。
2. 完整写入 JSON；短写继续，错误立即失败。
3. `FlushFileBuffers` 临时文件并关闭。
4. 使用支持替换且要求落盘的 Win32 原子替换操作替换 `<id>.json`。必须验证目标仍在
   同一受信目录，不能退化成“先删除旧文件再 rename”。
5. 替换成功后若无法证明目录元数据持久化，返回值与恢复说明必须明确这一 Windows
   语义差距；不能把“路径已经可见”和“掉电后必然持久”混为一谈。

替换前失败删除临时文件并保留旧快照。替换是否已发生无法确定时，上层必须按
`AH_UNKNOWN`/保守恢复处理，不能自动重复有副作用的工具。

## 列表和只读投影

- 列表只接受符合 ID 规则的普通 `.json` 文件，跳过锁、临时文件、目录和 reparse
  point。条目分配失败使整个列表失败，不能返回缺项清单。
- `dunlin_session_read_snapshot` 与 `dunlin_session_events` 使用同一只读快照校验，不获取
  写租约、不创建锁文件、不泄漏 `_dunlin_provider`。

## 验证矩阵

- 新建、保存、关闭、恢复、列表和只读投影。
- 同 ID 第二写者得到 busy；不同 ID 可独立打开。
- 非法 ID、reparse point、目录替换、锁替换、超限、空文件和坏 JSON。
- 每个写入/flush/replace 分界的故障注入，旧快照保持可恢复；替换后不重复工具效果。
- Windows 进程异常终止后锁释放和 pending 保守恢复。
- 与现有 v1/v2 会话 JSON 的跨平台样本互读；不改写旧格式。

该后端完成前，Windows Runtime、CLI 和 DSH extra-context/inbox 仍不能宣称具备可靠
持久化。extra context、异步 inbox 和 append-only 日志继续沿用
`dsh-next-architecture.md` 的 claim/ack 与迁移约束。
