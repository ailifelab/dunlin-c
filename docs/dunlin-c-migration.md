# Dunlin C 当前命名与目录

用户已撤销旧名称兼容要求。当前源码、公开接口、配置和构建产物统一采用新命名，
不创建旧路径别名或额外兼容二进制。

| 组件 | 名称 | 目录 |
| --- | --- | --- |
| 总体项目 | Dunlin C | 当前仓库根目录 |
| 轻量核心 | Dunlin Compact | `dunlin-compact/` |
| 命令行外壳 | Dunlin Command | `dunlin-command/` |
| 多端客户端 | Dunlin Copilot | `dunlin-copilot/<platform>/` |

C 公共头文件位于 `include/dunlin/`；轻量运行时头文件位于
`include/dunlin/compact/`。独立扩展模块继续放在 `modules/`，
桌面 C 编排放在 `desktop/`。macOS 工程为
`dunlin-copilot/macos/DunlinCopilot.xcodeproj`。

当前版本入口为根目录 `CURRENT-VERSION.json`。仅保留 v5.1 设计目录。
变更前的源码快照与历史验收材料移出活动工作区，位置记录在
`reports/v51-current/cleanup.json`；它们仅用于回溯，不代表当前版本通过验证。
用户模型密钥不进入源码快照、测试资料或发布包。

固定 DSH 对照版本仍为 `dsh-v0.2.1-rc.3`，commit
`1f81c047fc48fa190a683e469daa699857e9afe8`。固定第三方来源与本项目组件命名是不同事项，
不能通过改写第三方版本或预期轨迹来制造兼容性证据。
