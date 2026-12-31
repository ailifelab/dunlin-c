# Dunlin Command

The command-line shell of **Dunlin C**. Sources live in `src/` and use Dunlin Compact. Build from the repository root using the existing Make/CMake entry points. The executable is `dunlin`; the product component is Dunlin Command.

The macOS Xcode application includes Command at `Dunlin Copilot.app/Contents/MacOS/dunlin`.
Use `--desktop-data <identity data root>` for the shared project and session model.
Command can run this mode independently. Start `owner` in one terminal and
submit project work with `--terminal-approval start` in another. When Copilot
holds the write lease, Command can connect to it instead. See the
[standalone walkthrough](../docs/cli.md#macos-从空目录开始).

## Command 与 Copilot 验收顺序

共享功能先在 C 层实现，用独立 Command 验收输入、权限、工具回执、实际效果和故障恢复。再用 Copilot 窗口核对同样的结果与交互。两个入口共用 C 服务，原生窗口交互单独验收。

在仓库根运行 `python3 -B tests/macos_command_bootstrap.py "$APP/Contents/MacOS/dunlin"`，其中 `APP` 为现有签名应用路径。用例从空目录开始，使用本机回环响应，检查独立写者、项目审批、重启续聊、请求去重和真实文件读取，不要求打开窗口或配置个人模型。

### 隔离或替换单个可疑文件

从项目根目录的交互终端运行 `python3 scripts/remediate-file.py <目标文件>`。指定 `--replace-with <替换源>` 可放入经过核对的文件。每次操作显示目标、内容摘要、风险和一次性确认码。仅在识别了可疑文件并核实替换来源后确认。原文件保留在目标同目录的独立隔离目录中。此入口由操作者直接调用，需要 Python 3，不授予模型额外权限。
