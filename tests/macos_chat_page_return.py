"""Check rendered messages when returning to chat through the native toolbar."""
import ctypes as C
import os
import re
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


def seed(sdk, root, *, rich=False):
    identities = sdk.lib.dc_identity_open(os.fsencode(root / "data"))
    assert identities
    try:
        identity, = (row for row in sdk.take(sdk.lib.dc_identity_request(
            identities, b'{"op":"list"}'))["data"] if row["selected"])
    finally:
        sdk.lib.dc_identity_close(identities)
    data = Path(identity["directory"]).resolve()
    assert data.is_relative_to(root / "data")
    sdk.lib.dc_bind_identity.argtypes = [C.c_void_p, C.c_char_p]
    sdk.lib.dc_bind_identity.restype = C.c_int
    sdk.lib.dc_transcript_restore.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p]
    sdk.lib.dc_transcript_restore.restype = C.c_int
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        owner = identity["id"].encode()
        assert sdk.lib.dc_bind_identity(store, owner)
        work = root / "work"
        work.mkdir()
        sdk.get(store, "config.save", revision=0, providers=[], models=[
            dict(id="owned", name="Owned fixture", model="owned", endpoint="http://127.0.0.1:1/v1",
                 authentication="none", protocolName="chat", maxOutput=512)])
        sdk.get(store, "projects.create", id="owned-project", name="Owned fixture", path=str(work),
                model="owned", policy="noTools", instructions="", context=[])
        # 两套记录共用定位标记和长度。额外的格式与链接必须经过受限网页渲染器。
        reply = "This reply contains several rendered lines. " * 16
        if rich:
            reply += "**formatted reply** [reference](https://example.invalid/)"
        for chat, count in (("owned-long", 60), ("owned-short", 2)):
            messages = [dict(role="user" if line % 2 == 0 else "assistant",
                content=f"{chat} message {line:03d}" + ("\n\n" + reply if line % 2 else "")) for line in range(count)]
            assert sdk.lib.dc_transcript_restore(store, chat.encode(), owner, wire(dict(title=chat, messages=messages)))
        sdk.get(store, "chats.update", id="owned-long", field="project", value="owned-project")
    finally:
        sdk.lib.dc_close(store)


def exercise(driver, evidence):
    def wait(label, predicate):
        until = time.monotonic() + 12
        error = None
        tree = ""
        while time.monotonic() < until:
            try:
                tree = driver("dump-frames")
                if predicate(tree):
                    return tree
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
                error = exc
                if isinstance(exc, subprocess.CalledProcessError) and exc.returncode == 6:
                    driver("front")
            time.sleep(.15)
        (evidence / "last.ax").write_text(tree + "\n")
        raise AssertionError(label) from error

    def press(control):
        assert driver("press", control) == "0", control

    def visible_rows(tree, chat):
        prefix = chat + " message "
        frames = []
        for row in tree.splitlines():
            match = re.search(r" \[ax-frame ([^\]]+)\]$", row)
            if match:
                frames.append((row, tuple(map(float, match[1].split()))))
        transcript = next((box for row, box in frames if " AXScrollArea chat.transcript " in row), None)
        if transcript is None:
            return {}
        _, top, _, height = transcript
        return {int(row.split(prefix, 1)[1][:3]): y - top for row, (_, y, _, h) in frames
                if " AXStaticText " in row and prefix in row and min(y + h, top + height) > max(y, top)}

    def view(chat, number):
        marker = f"{chat} message {number:03d}"
        return wait(marker, lambda tree: marker in tree and "chat.transcript" in tree
                    and number in visible_rows(tree, chat))

    def visit(control, marker):
        press(control)
        wait(marker, lambda tree: marker in tree and "chat.transcript" not in tree and "chat.input" not in tree)
        press("conversation.chat")

    assert driver("front") == "0"
    wait("owned chats", lambda tree: "chat.row.owned-long" in tree and "chat.row.owned-short" in tree)
    press("chat.row.owned-long")
    view("owned-long", 59)
    toolbar = ("tools.open", "chat.more", "conversation.page")
    positions = {control: driver("frame", control) for control in toolbar}
    for entry, marker, destination, result in [
        ("tools.open", "tools.refresh", "conversation.calls", "还没有通话记录"),
        ("inspector.fileHistory", "fileHistory.back", "trajectory.open", "trajectory.refresh"),
    ]:
        press(entry)
        wait(marker, lambda tree: marker in tree and all(control in tree for control in toolbar))
        assert all(driver("frame", control) == position for control, position in positions.items())
        press(destination)
        wait(result, lambda tree: result in tree and marker not in tree)
        press("conversation.chat")
        view("owned-long", 59)
    print("PASS tools and file history share toolbar positions and navigate directly between chat pages", flush=True)

    def height(control):
        return float(driver("frame", control).split()[-1])

    short_height = height("chat.input")
    transcript_height = height("chat.transcript")
    long_draft = "Several lines of draft text.\n" * 12
    assert driver("set", "输入消息", long_draft) == "0"
    wait("expanded composer", lambda tree: height("chat.input") > short_height)
    print("Native input height", short_height, "->", height("chat.input"),
          "short-draft transcript height", transcript_height, flush=True)
    assert driver("set", "输入消息", "") == "0"
    wait("compact composer", lambda tree: height("chat.input") == short_height)

    for chat, latest in [("owned-short", 1), ("owned-long", 59)]:
        press("chat.row." + chat)
        before = view(chat, latest)
        draft = "Unsent draft for " + chat
        assert driver("focus", "输入消息") == "0"
        assert driver("set", "输入消息", draft) == "0"
        wait(draft, lambda tree: any(draft in row and " AXTextArea chat.input " in row for row in tree.splitlines()))
        (evidence / (chat + "-initial.ax")).write_text(before + "\n")
        for control, label in [("trajectory.open", "trajectory.refresh"),
                               ("conversation.calls", "还没有通话记录")] * 2:
            visit(control, label)
            after = view(chat, latest)
            assert any(draft in row and " AXTextArea chat.input " in row for row in after.splitlines())
        print(chat, "latest message and unsent draft visible on every return", flush=True)

    # 经过长序列后重新确认专用窗口在前台。驱动逐阶段检查命中，不重发手势。
    assert driver("front") == "0"
    assert driver("scroll", "chat.transcript", "630") == "0"
    # 返回按钮可以早于惰性列表布局出现。须先看到同一条真实历史消息在连续两帧
    # 停稳，才有可供两次切页比较的基准坐标。
    previous = {}

    def settled_history(tree):
        nonlocal previous
        current = visible_rows(tree, "owned-long")
        settled = any(abs(y - previous[n]) < 1 for n, y in current.items() if n in previous)
        previous = current
        return ("chat.scroll.latest" in tree and "chat.transcript" in tree
                and current and 59 not in current and settled)

    tree = wait("history after scrolling", settled_history)
    rows = visible_rows(tree, "owned-long")
    assert rows and 59 not in rows, rows
    for control, label in [("trajectory.open", "trajectory.refresh"), ("conversation.calls", "还没有通话记录")]:
        visit(control, label)
        wait("same history position", lambda tree: "chat.scroll.latest" in tree and "chat.transcript" in tree
             and any(abs(offset - rows[number]) < 8 for number, offset in visible_rows(tree, "owned-long").items()
                     if number in rows))
    print("PASS scrolling back in history is preserved across both pages", flush=True)


def return_to_latest(driver, evidence, *, rich):
    # 回执与布局分别验收。按钮可能已经执行却向辅助功能报告失败，不能补点或忽略错误。
    assert driver("press", "chat.scroll.latest") == "0"
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        tree = driver("dump-frames")
        if "chat.scroll.latest" not in tree and "owned-long message 059" in tree and "chat.transcript" in tree:
            break
        time.sleep(.2)
    else:
        raise AssertionError("latest was not restored")
    rows = [(line, tuple(map(float, match[1].split()))) for line in tree.splitlines()
            if (match := re.search(r" \[ax-frame ([^\]]+)\]$", line))]
    _, top, _, height = next(rect for line, rect in rows if " AXScrollArea chat.transcript " in line)
    assert any(" AXStaticText " in line and "owned-long message 059" in line
               and min(top + height, y + h) > max(top, y) for line, (_, y, _, h) in rows)
    if rich:
        assert "formatted reply" in tree and "AXLink" in tree and "reference" in tree
    else:
        assert "chat.plain-reply" in tree and "AXWebArea" not in tree
    (evidence / "final.ax").write_text(tree + "\n")
    print("PASS explicit latest restores visible message 059", flush=True)


def main():
    app, ax, evidence = [Path(arg).resolve() for arg in sys.argv[1:4]]
    assert app.name == "Dunlin Copilot.app" and app.is_relative_to(Path(__file__).resolve().parents[1] / "build")
    assert sys.argv[4:] in ([], ["--rich"])
    rich = sys.argv[4:] == ["--rich"]
    os.environ["DUNLIN_AX_WINDOWS"] = "1"
    evidence.mkdir()
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk = SDK(executable.with_name("Dunlin Copilot.debug.dylib"))
    with TemporaryDirectory(prefix="chat-page-", dir=app.parent.parent) as temporary:
        root = Path(temporary)
        for name in ("data", "home", "tmp"):
            (root / name).mkdir(mode=0o700)
        seed(sdk, root, rich=rich)
        with open_app(executable, ax, root, evidence) as driver:
            exercise(driver, evidence)
            return_to_latest(driver, evidence, rich=rich)


if __name__ == "__main__":
    main()
