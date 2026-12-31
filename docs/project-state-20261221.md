# 项目现状总结（2026-12-21 清理后基线）

本文件是清理后的唯一现状基线。历史会话、工具记录、验收回执与旧报告已归档，
不再作为后续开发输入；需要回溯时从归档目录恢复，不得写回工作区。

## 一、归档与清理（2026-12-21）

- 归档目录：`../dunlin-c-archive-20261221`
  - `reports-20261221.tar.gz`，SHA-256 `42637c87def3a5806ebfa6dbc2107da779c68e377e819bf2d9a9aa67d566736d`
  - `validation-20261221.tar.gz`，SHA-256 `5fb0b3fe63beb32b8fdf7286a8c4989d44cd80312a0a8f5e91f7d83739aeb8f2`
  - 归档前台账 SHA-256：见 `pre-archive.sha256`
- 已清理：`.tmp/`、`build/`、`work/`、Xcode DerivedData `DunlinCopilot-*`
- 已清理：`reports/` 下全部非 Git 跟踪的历史证据（保留 6 个 Git 跟踪文件）
- 未清理：真实用户数据、凭据、`.private/`、`dist/` 发布与 SDK 交付件、`docs/`、源码与测试

## 二、当前架构（保留既有设计）

三层：`dunlin-compact`（C11 核心）、`dunlin-command`（跨平台 CLI 外壳）、
`dunlin-copilot`（各平台原生 UI）。`desktop/` 为共享桌面服务编排，
`modules/` 为可复用 C 组件，`include/dunlin/` 为公共接口。
平台适配进 `dunlin-compact/platform/`，宿主注入数据根、身份、凭据、时钟与审批。

## 三、工具面收敛决策（用户 2026-12-21 确认）

1. 不保留 `apply_patch`；文件编辑的并发/冲突保护（`expected_sha256`）转移到 shell 执行层。
2. `goal`、`todo`、`schedule` 属于“用户体系”的任务目标，保留为封装的用户域能力。
3. `read_image`、`web_search`、`run_code`/`workflow`/`agent_*` 直接参考 DSH 设计。
4. 其余能由命令行/文件系统完成的工具不再单独封装；最终工具面以 `docs/tool-surface-20261221.md` 裁决表为准。
5. 当前实施状态：裁决表已生成，尚未删除旧工具；`xcrun`/`xcode-select` 已在 macOS 沙箱命令层前置拒绝并给出纠错提示。

## 四、当前验证状态

- `validation/requirements.json` 已重置为新基线，并已登记 `MACOS-CONTINUATION-TRIM-20261221`
  （原生续接本地整回合裁剪修复，单元回归通过）；其余功能仍按 `docs/development-checklist-20261221.md` 逐项重新登记。
- 2026-12-21 已提交：`65bc9f4` 冻结工作区；`8f6b07a` 修复原生续接裁剪与沙箱 xcrun 指导、设置保留未知键、版本标识同步。
- `validation/dsh-behavior.json` 保留（DSH 固定 rc.3 的 622 个引用映射，全部 unverified）。
- 固定 DSH 基线：`dsh-v0.2.1-rc.3`，commit `1f81c047fc48fa190a683e469daa699857e9afe8`。

## 五、冻结符号（改动前须写 freeze-exception 并等待确认）

- `desktop/desktop.c`：`provisional_output_cap()`、`settled_output_cap()`
- `dunlin-compact/plugins/agent/loop.c`：`recoverable_failure()`、轮询 break 段
- `dunlin-compact/runtime/runtime.c`：`dunlin_permission_authorize()`
- `modules/identity/identity.c`：epoch 与租约逻辑

## 六、仍保留的已知限制

AI 音视频通话 TODO、聊天检索本地语义检索禁用、长回答两次续写后截断、
家庭路由未实现、ROS2/蓝牙插件无运行时、macOS 命令整树快照的边界、
命令子进程脱离进程组后代可能存活。详见 `docs/release-scope.md` 与 `docs/macos-open-items.md`。
