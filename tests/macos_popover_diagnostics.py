"""检查本机实窗的进程或 LLDB 记录。窗口操作、进程匹配及日志覆盖须由调用方另行验证。"""
from pathlib import Path
import sys


# 系统日志里有些属性循环只标记为普通错误，不能只查 fault 或窗口递归断点。
SIGNALS = {
    "focus": ("Warning: -[NSWindow makeKeyWindow]", "_NSGlassEffectWindow"),
    "transaction": ("Invalid attempt to open a new transaction", "entangle context after pre-commit",
                    "Entangling fence requested", "cannot add handler"),
    "graph": ("Cycle detected through attribute", "AttributeGraph: cycle"),
    "layout": ("NSHostingView is being laid out reentrantly", "simultaneously satisfy constraints",
               "NSTableView delegate", "reentrant operation", "not legal to call -layoutSubtreeIfNeeded"),
    "state": ("Publishing changes from within view updates", "Modifying state during view update"),
}


def diagnostics(text):
    folded = text.casefold()
    return {kind for kind, phrases in SIGNALS.items() if any(p.casefold() in folded for p in phrases)}


def check(paths):
    failures = []
    observations = 0
    for path in paths:
        # 仅输出类别与文件内行号，诊断正文可能混有用户数据。
        with path.open(encoding="utf-8", errors="replace") as f:
            for line, message in enumerate(f, 1):
                observations += int(bool(message.strip()))
                hits = diagnostics(message)
                if hits:
                    failures.append((path.name, line, sorted(hits)))
    if not observations:
        print("UNVERIFIED", "未找到可检查的记录")
        return 2
    if failures:
        print("FAIL", len(failures), failures[:6])
        return 1
    print("PASS", len(paths), "logs, no popover focus, transaction, graph, layout or state diagnostics")
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("请传入实窗日志路径")
    raise SystemExit(check([Path(p) for p in sys.argv[1:]]))
