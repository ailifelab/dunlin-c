"""离线核对实窗批次。保留告警对照与每次标准错误，不以进程退出代替窗口验收。"""
import re
import sys
from pathlib import Path


def verify(folder):
    assert __debug__
    before = (folder / "trace1.log").read_text()
    after = (folder / "trace2.log").read_text()
    warning = "reentrant operation in its NSTableView delegate"
    assert warning in before and warning in (folder / "prior-unified.log").read_text()
    assert before.count("NSTableRowHeightData _cacheRowSpansInRange:heightProvider:") >= 2
    for frame in ("NSTableView _updateTableViewSize", "_keepTopRowStableAtLeastOnce",
                  "OutlineListCoordinator.diffRows", "NSTableView endUpdates"):
        assert frame in before, frame
    for run in (before, after):
        assert "Breakpoint 1:" in run and "exited with status = 0" in run
    assert (folder / "trace1.lldb").read_bytes() == (folder / "trace2.lldb").read_bytes()
    print("PASS original nested row measurement, equal LLDB breakpoints")
    batch = (folder / "windows1.log").read_text()
    runs = re.findall(r"^WINDOW (\d+) (\d+) outline rows (\d+) warnings \[\] exit 0$", batch, re.M)
    assert len(runs) == len({pid for _, pid, _ in runs}) == 20
    assert "PASS 20 actual windows" in batch
    logs = [after, (folder / "after-unified.log").read_text(), (folder / "active1/app.log").read_text()]
    for expected, (index, _, count) in enumerate(runs, 1):
        assert int(index) == expected
        tree = (folder / "debug1" / (index + ".ax")).read_text()
        assert tree.count("AXRow") == int(count) >= 140
        assert all(k in tree for k in ("AXWindow", "AXOutline", "chat.row.gui-wlong2 ", "project.list", "agents.open"))
        logs.append((folder / "debug1" / (index + ".log")).read_text())
    for text in logs:
        assert "reentrant operation" not in text and "Publishing changes from within view updates" not in text
    print("PASS 20 real windows, raw output and unified log")
    for tag, marker in (("button", "win-wman3"), ("timeline", "trajectory.open  运行轨迹 1"),
                        ("return", "conversation.chat  聊天 1"), ("selection", "已保留原始记录"),
                        ("agent", "协作资源"), ("back", "已保留原始记录")):
        tree = (folder / "active1" / (tag + ".ax")).read_text()
        assert marker in tree and "AXWindow" in tree
    assert "PASS active window" in (folder / "active1.log").read_text()
    print("PASS sidebar interactions and return")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
