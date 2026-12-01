"""Check shared chat titles and the native macOS sidebar with synthetic conversations."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import re
import signal
import sqlite3
import subprocess
import sys
import threading
import time

from desktop_context_summary_timeout import completion_stream
from desktop_provider_context_recovery import output
from desktop_skill_draft_management import SDK, wire


ORDINARY = "检查会议纪要和待办"
PROJECT = "汇总测试项目的发布记录"
OPENING = "帮我处理一件事"
NATIVE = "整理原生侧栏验收记录"
MODEL = "Owned sidebar model"
PROJECT_NAME = "Sidebar fixture project"
PLACEHOLDER = "新聊天"
ANSWER = "OWNED_SIDEBAR_REPLY"
FOLLOWUP = "列出验证结果"
FOLLOWUP_ANSWER = "OWNED_SIDEBAR_FOLLOWUP"


class LocalModel(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = next(message["content"] for message in reversed(request["messages"]) if message["role"] == "user")
        assert not self.headers.get("Authorization")
        if prompt == NATIVE:
            self.server.started.set()
            assert self.server.release.wait(12)
        reply = output(dict(content=FOLLOWUP_ANSWER if prompt == FOLLOWUP else ANSWER), 1)
        stream = request["stream"]
        data = completion_stream(reply) if stream else wire(reply)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
        self.send_header("Content-Length", len(data))
        self.end_headers()
        self.wfile.write(data)


def legacy(sdk, root):
    root.mkdir(mode=0o700)
    with sqlite3.connect(root / "conversations.sqlite") as connection:
        connection.execute("CREATE TABLE chats(id TEXT PRIMARY KEY,title TEXT NOT NULL,workspace TEXT NOT NULL,"
                           "state TEXT,updated INTEGER NOT NULL DEFAULT 0)")
        source = json.dumps(dict(active=False, messages=[
            dict(role="assistant", content="Assistant text"),
            dict(role="user", content="scheduled", _dunlin_schedule={}),
            dict(role="user", content="\t\n"),
            dict(role="user", content="internal projection", _dunlin_display="旧聊天的实际内容"),
            dict(role="user", content="Later input"),
        ]))
        connection.execute("CREATE TABLE chat_metadata(chat TEXT PRIMARY KEY,created INTEGER,named INTEGER NOT NULL DEFAULT 0)")
        for chat, title, text in (
            ("legacy", PLACEHOLDER, source), ("manual", "手动设置的名字", source),
            ("empty", "项目聊天", None),
            ("concat-auto", "旧聊天的实际内容 · Later input", source),
            ("concat-manual", "自定义 · 名称", source),
        ):
            connection.execute("INSERT INTO chats VALUES(?,?,?, ?,1700000000)", (chat, title, "", text))
        connection.executemany("INSERT INTO chat_metadata(chat,named) VALUES (?,?)",
                               [("concat-auto", 2), ("concat-manual", 1)])
    for _ in range(2):
        db = sdk.lib.dc_open(os.fsencode(root))
        assert db
        try:
            rows = catalog(sdk, db)
            assert rows["legacy"]["title"] == "旧聊天的实际内容"
            assert rows["manual"]["title"] == "手动设置的名字"
            assert rows["empty"]["title"] == "项目聊天"
            assert rows["concat-auto"]["title"] == "旧聊天的实际内容"
            assert rows["concat-manual"]["title"] == "自定义 · 名称"
            assert all("created" not in row for row in rows.values())
        finally:
            sdk.lib.dc_close(db)
    print("legacy: retained display text backfilled, timestamps unknown, custom and empty names preserved")


def catalog(sdk, db):
    return {row["id"]: row for row in sdk.take(sdk.lib.dc_chats(db))}


def seed(sdk, root, endpoint):
    data, home = root / "data", root / "home"
    old_path, new_path = root / "original-project-directory", root / "new-project-default"
    for directory in (data, home, old_path, new_path):
        directory.mkdir(mode=0o700)
    identity_catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert identity_catalog
    try:
        identities = sdk.take(sdk.lib.dc_identity_request(identity_catalog, b'{"op":"list"}'))["data"]
        identity = Path(next(row["directory"] for row in identities if row["selected"]))
    finally:
        sdk.lib.dc_identity_close(identity_catalog)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    profile = dict(id="owned-model", name=MODEL, model="owned-sidebar", endpoint=endpoint,
                   protocolName="chat", maxOutput=128, authentication="none")
    config = wire(dict(base_url=endpoint, model=profile["model"], protocol="chat",
                       stream=False, desktop_auth="none", desktop_tools="noTools"))

    def run(chat, prompt):
        result = sdk.take(sdk.lib.dc_run(store, chat, config, prompt.encode(), None))
        assert result["status"] == "completed", result

    try:
        sdk.get(store, "config.save", revision=0, models=[profile], providers=[])
        project = sdk.get(store, "projects.create", id="sidebar-project", path=str(old_path), name=PROJECT_NAME,
                          instructions="", model=profile["id"], policy="ask", context=[])
        before = int(time.time())
        assert sdk.lib.dc_add_chat(store, b"owned-ordinary", PLACEHOLDER.encode(), b"")
        assert sdk.lib.dc_add_chat(store, b"owned-project", "项目聊天".encode(), os.fsencode(old_path))
        assert sdk.lib.dc_add_chat(store, b"owned-long", PLACEHOLDER.encode(), b"")
        original = catalog(sdk, store)
        assert all(before <= row["created"] <= int(time.time()) for row in original.values())
        assert original["owned-ordinary"]["title"] == PLACEHOLDER
        run(b"owned-ordinary", "你好！")
        assert catalog(sdk, store)["owned-ordinary"]["title"] == PLACEHOLDER
        run(b"owned-ordinary", OPENING)
        run(b"owned-project", OPENING)
        run(b"owned-ordinary", "　" + ORDINARY + "\n\t")
        run(b"owned-project", PROJECT)
        rows = catalog(sdk, store)
        assert rows["owned-ordinary"]["title"] == ORDINARY
        assert rows["owned-project"]["title"] == PROJECT
        run(b"owned-ordinary", "标出每项任务的负责人")
        final_title = ORDINARY
        assert catalog(sdk, store)["owned-ordinary"]["title"] == final_title
        run(b"owned-ordinary", "第四条不参与起名")
        run(b"owned-long", "界" * 70)
        assert catalog(sdk, store)["owned-long"]["title"] == "界" * 28 + "…"
        assert sdk.lib.dc_rename_chat(store, b"owned-long", PLACEHOLDER.encode())
        run(b"owned-long", "The deliberately chosen placeholder remains")
        sdk.get(store, "projects.update", **dict(project, path=str(new_path), relink=True, expanded=True))
        rows = catalog(sdk, store)
        assert rows["owned-ordinary"]["title"] == final_title and not rows["owned-ordinary"]["workspace"]
        assert rows["owned-project"]["title"] == PROJECT and rows["owned-project"]["project"] == project["id"]
        assert rows["owned-project"]["workspace"] == str(old_path)
        assert rows["owned-long"]["title"] == PLACEHOLDER
        assert all(row["created"] == original[row["id"]]["created"] for row in rows.values())
    finally:
        sdk.lib.dc_close(store)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store
    try:
        run(b"owned-ordinary", "重启后仍保留前三条主题")
        run(b"owned-project", "列出发布后的跟进事项")
        run(b"owned-long", "重启后仍保留手动标题")
        rows = catalog(sdk, store)
        assert rows["owned-ordinary"]["title"] == final_title
        assert rows["owned-project"]["title"] == PROJECT
        assert rows["owned-long"]["title"] == PLACEHOLDER
        assert sdk.lib.dc_delete_chat(store, b"owned-long")
        assert sdk.lib.dc_add_chat(store, b"owned-long", PLACEHOLDER.encode(), b"")
        run(b"owned-long", "界" * 70)
        assert catalog(sdk, store)["owned-long"]["title"] == "界" * 28 + "…"
    finally:
        sdk.lib.dc_close(store)
    (identity / "settings.json").write_text(json.dumps(dict(
        profileID=profile["id"], defaultProfileID=profile["id"], theme="system", showReasoning=False)))
    print("shared: common opening diverges, third message freezes, custom title survives reopen, UTF-8 bound, dates and bindings")
    return data, home, old_path


def native(root, peer, app, ax_tool, data, home, old_path):
    subprocess.run(["open", "-n", "-a", app.parents[2], "--stdout", root / "app.log",
                    "--stderr", root / "app-stderr.log", "--env", f"HOME={home}",
                    "--env", f"TMPDIR={root}", "--args", "--data-dir", data], check=True)
    matches = subprocess.check_output(["pgrep", "-f", "^" + re.escape(f"{app} --data-dir {data}") + "$"],
                                      text=True).split()
    pid, = map(int, matches)

    def ax(*args):
        return subprocess.check_output([ax_tool, str(pid), *args], text=True, timeout=6).strip()

    def wait(*present, absent=()):
        deadline = time.monotonic() + 9
        snapshot = ""
        while time.monotonic() < deadline:
            os.kill(pid, 0)
            snapshot = ax("dump")
            if all(marker in snapshot for marker in present) and not any(marker in snapshot for marker in absent):
                return snapshot
            time.sleep(0.12)
        print(snapshot[:12000], flush=True)
        raise AssertionError((present, absent))

    def hover(chat_id, *markers):
        row = "chat.row." + chat_id
        wait(row)
        ax("hover", row)
        snapshot = wait("chat.hover.details", "创建时间", "项目", "目录", *markers)
        assert snapshot.count("chat.hover.details") == 1
        assert any(line.endswith(" AXWindow " + selected_window) for line in snapshot.splitlines())
        x, _, width, _ = map(float, ax("frame", row).split())
        panel_x, _, _, _ = map(float, ax("frame", "chat.hover.details").split())
        assert panel_x >= x + width - 1, (panel_x, x, width)

    try:
        time.sleep(.6)
        snapshot = wait("chat.new", "chat.row.owned-ordinary", "chat.row.owned-project")
        # The AX index can move when the panel appears; compare the main window's title.
        selected_window = next(line.split(" AXWindow ", 1)[1] for line in snapshot.splitlines()
                               if " AXWindow workspace-AppWindow-1 " in line)
        ax("hover", "chat.new")
        hover("owned-ordinary", "未归属项目", "未绑定目录")
        hover("owned-project", PROJECT_NAME, str(old_path))
        wait(absent=("未绑定目录", "未归属项目"))
        hover("owned-project", PROJECT_NAME, str(old_path))
        ax("hover", "chat.new")
        wait(absent=("chat.hover.details",))
        time.sleep(.6)
        assert "chat.hover.details" not in ax("dump")
        print("native: pointer opens the right-side details for both rows and dismisses on exit")
        assert ax("press", "chat.new") == "0"
        wait("chat.input", MODEL)
        assert ax("set", "输入消息", NATIVE) == "0"
        wait(NATIVE)
        assert ax("press", "chat.send") == "0"
        assert peer.started.wait(8)
        snapshot = wait("chat.stop")
        deadline = time.monotonic() + 8
        while not any(" chat.row." in line and NATIVE in line for line in snapshot.splitlines()):
            assert time.monotonic() < deadline, snapshot[:6000]
            time.sleep(.12)
            snapshot = ax("dump")
        peer.release.set()
        wait(ANSWER, "chat.send", absent=("chat.stop",))
        print("native: provisional title refreshed before the first model answer")
        assert ax("set", "输入消息", FOLLOWUP) == "0"
        wait(FOLLOWUP)
        assert ax("press", "chat.send") == "0"
        wait(FOLLOWUP_ANSWER, "chat.send", absent=("chat.stop",))
        assert any(" chat.row." in line and line.rstrip().endswith(NATIVE) for line in ax("dump").splitlines())
        print("native: second message preserved the single-phrase provisional title")
    finally:
        peer.release.set()
        try:
            os.kill(pid, signal.SIGTERM)
        except ProcessLookupError:
            pass


if __name__ == "__main__":
    app, library, ax_tool, root = map(Path, sys.argv[1:])
    root = root.resolve()
    sdk = SDK(library)
    for name, arguments, result in (
        ("dc_chats", [C.c_void_p], C.c_void_p),
        ("dc_rename_chat", [C.c_void_p, C.c_char_p, C.c_char_p], C.c_int),
    ):
        function = getattr(sdk.lib, name)
        function.argtypes, function.restype = arguments, result
    legacy(sdk, root / "legacy")
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), LocalModel) as server:
        server.started, server.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            data, home, old_path = seed(sdk, root, f"http://127.0.0.1:{server.server_port}/v1")
            native(root, server, app, ax_tool, data, home, old_path)
        finally:
            server.shutdown()
            thread.join()
