# Windows 适配

Dunlin C 的 Windows 适配从可移植 C11 内核和最小平台层开始。根目录
`CMakeLists.txt` 构建 `DunlinC::Kernel`、`DunlinC::Platform`、
`DunlinC::Protocol`、`DunlinC::Agent` 及确定性测试。CLI 和完整桌面 preset 仍在
适配中，不能由这些库目标推断为已支持。

## 当前矩阵

| 层 | Windows 状态 | 说明 |
|---|---|---|
| C11 kernel 与公开 kernel ABI | Windows 11 ARM64 原生构建与测试通过 | 不依赖 POSIX、json-c 或 curl；固定 Cordis 轨迹字节一致 |
| 最小平台层 | Windows 11 ARM64 原生构建与测试通过 | CNG 随机源、GetTickCount64 单调时钟；Windows 链接 bcrypt |
| Agent loop / 模型协议 / Runtime | 部分完成并原生测试 | Agent 工具闭环、Chat/Responses/Anthropic/Ollama/Gemini、libcurl 与 json-c 已构建；Windows preset/config 尚缺 |
| CLI | 未适配 | 仍依赖 `termios`、`unistd`、`sigaction` 和 libedit |
| 会话与本地工具 | 部分完成并原生测试 | Win32 私有字节存储、JSON 会话适配、列表、精确 argv、Job Object、超时与输出上限已通过；JSON 工具绑定和取消回调仍缺 |
| 实时语音与视频 | 待办 | 暂不设计；未来 DSH 有稳定实现时优先参考其媒体生命周期和协议边界 |

## Windows ARM64 构建

在安装了带 ARM64 C++/C 工具的 Visual Studio Build Tools 和 CMake 后，从
“ARM64 Native Tools Command Prompt”运行：

```bat
cmake -S . -B build\windows-arm64 -A ARM64 -DBUILD_TESTING=ON ^
  -DCMAKE_TOOLCHAIN_FILE=C:\BuildTools\VC\vcpkg\scripts\buildsystems\vcpkg.cmake ^
  -DVCPKG_TARGET_TRIPLET=arm64-windows
cmake --build build\windows-arm64 --config Release
ctest --test-dir build\windows-arm64 -C Release --output-on-failure
build\windows-arm64\Release\dunlin_kernel_test.exe --trace > build\windows-arm64\kernel.trace
fc /b build\windows-arm64\kernel.trace tests\cordis\expected.trace
```

最后一项验证固定 Cordis 轨迹字节一致。Windows 文本重定向若改变换行，`fc /b`
会真实失败；不得因此改写固定期望轨迹，应先确认程序输出和重定向模式。

## 后续平台服务

完整 Runtime 适配还需要实现并验证：Windows preset/config、JSON 工具绑定、
子进程取消、控制台输入及信号替代。HTTP/TLS、会话与 Agent Loop 已有确定性原生
证据；真实模型兼容仍须单列。DSH 上层能力应继续通过现有 C API
和服务边界接入，不应把 Windows 条件分支扩散进微内核。

安全随机数现由内部 `ah_os_random` 平台缝提供：Windows 使用系统 CNG，POSIX
继续完整读取 `/dev/urandom`。随机源失败会终止标识生成，不回退到时间戳或伪随机数。

单调毫秒时钟现由 `ah_os_now_ms` 提供：Windows 使用 `GetTickCount64`，POSIX 使用
`CLOCK_MONOTONIC`。既有 `ah_linux_now_ms` 符号保留为兼容包装；Runtime 与 CLI 的
新内部调用不再依赖 Linux 命名。

2026-11-07 在 Parallels Desktop 的 Windows 11 ARM64
`10.0.26300.9711` 中安装微软官方 Visual Studio Build Tools 17.14.44、原生 ARM64
MSVC 19.44.35229、Windows SDK 10.0.26100 和 CMake 3.31.6。最小 kernel/platform
干净构建、三个 CTest 与固定 Cordis 字节轨迹均通过。具体失败修复与证据见
`../reports/dunlin-windows-native/README.md`（本地记录）。
后续 Runtime/协议/会话/Agent 增量证据见
`../reports/dunlin-windows-runtime.md`（本地记录）。CLI、完整
preset 和真实模型仍未纳入 Windows 通过范围。

Windows 会话后端的路径、ACL、锁、原子替换、故障注入和恢复契约见
[`windows-session-design.md`](windows-session-design.md)。在这些条件通过原生测试前，
不能以普通 `fopen`/`rename` 替换现有 POSIX 后端并宣称兼容。
第一阶段无 json-c 的 Win32 字节存储实现位于 `dunlin-compact/platform/windows/store.c`，原生证据见
`../reports/dunlin-windows-store/README.md`（本地记录）。
