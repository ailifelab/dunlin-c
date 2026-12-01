# Dunlin Command

The command-line shell of **Dunlin C**. Sources live in `src/` and use Dunlin Compact. Build from the repository root using the existing Make/CMake entry points. The executable is `dunlin`; the product component is Dunlin Command.

The macOS Xcode application includes Command at `Dunlin Copilot.app/Contents/MacOS/dunlin`.
Use `--desktop-data <identity data root>` to connect it to the running desktop.
After closing the desktop, append `owner` to start the standalone owner explicitly.

### 隔离或替换单个可疑文件

从项目根目录的交互终端运行 `python3 scripts/remediate-file.py <目标文件>`。指定 `--replace-with <替换源>` 可放入经过核对的文件。每次操作显示目标、内容摘要、风险和一次性确认码。仅在识别了可疑文件并核实替换来源后确认。原文件保留在目标同目录的独立隔离目录中。此入口由操作者直接调用，需要 Python 3，不授予模型额外权限。
