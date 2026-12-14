"""Run chat navigation, tool activity and stopped schedule removal in the native app."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
import time

from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        step = self.server.calls
        self.server.calls += 1
        reply = dict(role="assistant", content="Owned tools settled")
        if step < 2:
            reply = dict(role="assistant", tool_calls=[dict(id=f"owned-{step}", type="function",
                function=dict(name="shell", arguments=json.dumps(dict(command=f"sleep {6 + step}"))))])
        for tool in reply.get("tool_calls", []):
            tool["index"] = 0
        body = b"data: " + wire(dict(choices=[dict(index=0, delta=reply,
                    finish_reason="tool_calls" if step < 2 else "stop")])) + b"\n\ndata: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def seed(sdk, sdk_path, root, endpoint):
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
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    work = root / "work"
    work.mkdir()
    (work / "keep.txt").write_text("Owned file")
    try:
        assert sdk.lib.dc_bind_identity(store, identity["id"].encode())
        sdk.get(store, "config.save", revision=0, providers=[], models=[
            dict(id="fixture", name="Owned local", model="owned", endpoint=endpoint,
                 authentication="none", protocolName="chat", maxOutput=512)])
        for chat, title in [(b"tools", b"Owned Tool Activity"), (b"crash", b"Owned Interrupted Schedule")]:
            assert sdk.lib.dc_add_chat(store, chat, title, os.fsencode(work))
            sdk.get(store, "chats.update", id=chat.decode(), field="model", value="fixture")
        schedule = sdk.get(store, "schedule.create", chat="crash", title="Owned interrupted schedule",
                           prompt="Owned scheduled message", timing=dict(kind="every", seconds=3600))
    finally:
        sdk.lib.dc_close(store)
    configuration = dict(base_url=endpoint, model="owned", protocol="chat", stream=False,
                         desktop_tools="ask", desktop_profile_id="fixture", desktop_auth="none")
    stopped = subprocess.run([sys.executable, "-B", Path(__file__).with_name("macos_stopped_schedule_delete.py"),
        sdk_path, "--crash", data, wire(configuration).decode(), str(schedule["targetMs"])], timeout=20)
    assert stopped.returncode == 73
    return data / "conversations.sqlite"


def exercise(driver, evidence, db, root):
    def wait(label, predicate, timeout=12):
        deadline = time.monotonic() + timeout
        tree = ""
        while time.monotonic() < deadline:
            try:
                tree = driver("dump")
                if predicate(tree):
                    return tree
            except subprocess.CalledProcessError:
                pass
            time.sleep(.15)
        (evidence / "last.ax").write_text(tree + "\n")
        raise AssertionError(label)

    def show(*keys, absent=()):
        return wait(keys, lambda tree: all(key in tree for key in keys) and all(key not in tree for key in absent))

    def press(key):
        assert driver("press", key) == "0", key

    assert driver("front") == "0"
    show("chat.row.tools", "chat.row.crash")
    press("chat.row.tools")
    page = show("conversation.page", "chat.input")
    (evidence / "toolbar.ax").write_text(page + "\n")
    assert "AXToolbar" in driver("ancestor", "conversation.page")
    frames = [driver("frame", "conversation.page")]
    press("通话记录")
    show("还没有通话记录", absent=("chat.input",))
    frames.append(driver("frame", "conversation.page"))
    press("运行轨迹")
    show("trajectory.refresh", absent=("chat.input", "还没有通话记录"))
    frames.append(driver("frame", "conversation.page"))
    press("聊天")
    show("chat.input")
    assert len(set(frames + [driver("frame", "conversation.page")])) == 1, frames
    for button, title in [("chat.more", "聊天操作"), ("tools.open", "工具记录"), ("grants.open", "授权记录")]:
        assert driver("help", button) == title, button
    print("PASS native toolbar switches three pages at the same frame; icon help is registered", flush=True)

    press("chat.row.crash")
    show("chat.more")
    try:
        press("chat.more")
    except subprocess.TimeoutExpired:
        pass
    menu = show("删除聊天…")
    item = next(row.split()[0] for row in menu.splitlines() if " AXMenuItem " in row and "删除聊天…" in row)
    try:
        press("#" + item)
    except subprocess.TimeoutExpired:
        pass
    confirmation = show("chat.cleanup.confirm", "项目文件与已执行命令的效果会保留", "预计清理")
    (evidence / "delete-confirm.ax").write_text(confirmation + "\n")
    press("chat.cleanup.confirm")
    show("chat.row.tools", absent=("chat.row.crash", "chat.cleanup.confirm"))
    with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as connection:
        assert connection.execute("SELECT id FROM chats ORDER BY id").fetchall() == [("tools",)]
    assert (root / "work/keep.txt").read_text() == "Owned file"
    print("PASS native confirmation removes stopped scheduled chat and preserves workspace", flush=True)


    press("chat.row.tools")
    show("chat.input")
    prompt = "Run two harmless owned fixture sleeps."
    assert driver("set", "输入消息", prompt) == "0"
    show(prompt)
    press("chat.send")

    def running(command):
        return wait(command, lambda tree: any(command in row and "chat.tools.running" in row
                                               for row in tree.splitlines()))
    (evidence / "running-first.ax").write_text(running("sleep 6") + "\n")
    second = running("sleep 7")
    assert any(" AXDisclosureTriangle chat.result.tools " in row and "sleep 7" in row
               and " 0 help=" in row for row in second.splitlines()), second
    assert any("chat.currentActivity" in row and "sleep 7" in row for row in second.splitlines()), second
    (evidence / "running-second.ax").write_text(second + "\n")
    show("Owned tools settled", absent=("chat.tools.running",))
    print("PASS folded tool history updates through two real tool executions and clears on completion", flush=True)



def main():
    app, ax, evidence = (Path(arg).resolve() for arg in sys.argv[1:])
    build = Path(__file__).resolve().parents[1] / "build"
    assert app.name == "Dunlin Copilot.app" and app.is_relative_to(build)
    evidence.mkdir()
    executable = app / "Contents/MacOS/Dunlin Copilot"
    sdk_path = executable.with_name("Dunlin Copilot.debug.dylib")
    with TemporaryDirectory(prefix="chat-controls-", dir=app.parent.parent) as tmp, \
            http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        root = Path(tmp)
        for name in ("data", "home", "tmp"):
            (root / name).mkdir(mode=0o700)
        peer.calls = 0
        Thread(target=peer.serve_forever, daemon=True).start()
        try:
            db = seed(SDK(sdk_path), sdk_path, root, f"http://127.0.0.1:{peer.server_port}/v1")
            with open_app(executable, ax, root, evidence) as driver:
                exercise(driver, evidence, db, root)
            assert peer.calls == 3
        finally:
            print("Owned HTTP requests:", peer.calls, flush=True)
            peer.shutdown()


if __name__ == "__main__":
    main()
