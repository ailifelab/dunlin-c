"""Exercise ordinary chat workspace binding against the production GTK client."""
from contextlib import contextmanager
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

import pyatspi
from native_backend import visible, wait_for, walk


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.path == "/v1/chat/completions" and request["model"] == "fixture"
        assert not self.headers.get("Authorization")
        self.server.requests.append(request)
        messages = request["messages"]
        latest = next(row["content"] for row in reversed(messages) if row["role"] == "user")
        markers = {"READ FIRST": "FIRST_SELECTED_FOLDER", "READ SECOND": "SECOND_SELECTED_FOLDER"}
        if latest in markers and messages[-1]["role"] == "user":
            marker = markers[latest]
            if latest == "READ SECOND":
                self.server.entered.set()
                assert self.server.release.wait(12)
            delta = dict(role="assistant", tool_calls=[dict(index=0, id=marker, type="function",
                         function=dict(name="shell", arguments=json.dumps(dict(command="ls -la"))))])
            stop = "tool_calls"
        else:
            if latest in markers:
                assert messages[-1]["role"] == "tool" and markers[latest] in messages[-1]["content"]
                reply = markers[latest] + " verified"
            else:
                tools = {tool["function"]["name"] for tool in request.get("tools", [])}
                if self.server.temporary_access:
                    # 与共享服务用例保持一致。未绑定项目时只有默认目录和逐次请求路径的接口。
                    assert tools == {"read_file", "write_file", "request_directory_access",
                                     "list_files", "web_fetch"}, tools
                    prompts = [m["content"] for m in messages if m["role"] == "system"]
                    assert any("no project binding" in p for p in prompts), prompts
                    assert not any(folder in p for p in prompts for folder in self.server.folders)
                else:
                    # 无 shell 的普通聊天保留唯一只读/文件入口；不再隐藏旧名字。
                    assert tools == {"read_file", "write_file", "request_directory_access",
                                     "list_files", "web_fetch"}, tools
                    assert not tools.intersection({"read", "glob", "grep", "exec", "shell",
                                                   "inspect_environment"}), tools
                reply = "Unbound response: " + latest
            delta = dict(role="assistant", content=reply)
            stop = "stop"
        body = ("data: " + json.dumps(dict(choices=[dict(index=0, delta=delta, finish_reason=stop)]))
                + "\n\ndata: [DONE]\n\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Peer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def seed(sdk_path, data, endpoint, first, second):
    sdk = C.CDLL(str(sdk_path))
    pointer, string = C.c_void_p, C.c_char_p
    for name, args, result in (
        ("dc_open", [string], pointer), ("dc_close", [pointer], None), ("dc_free", [pointer], None),
        ("dc_workspace_request", [pointer, string], pointer),
        ("dc_add_chat", [pointer, string, string, string], C.c_int),
    ):
        function = getattr(sdk, name)
        function.argtypes, function.restype = args, result
    handle = sdk.dc_open(os.fsencode(data))
    assert handle

    def request(op, **fields):
        result = sdk.dc_workspace_request(handle, json.dumps(dict(op=op, **fields)).encode())
        assert result
        try:
            decoded = json.loads(C.string_at(result))
            assert decoded["ok"], decoded
        finally:
            sdk.dc_free(result)

    try:
        profile = dict(id="owned", name="Owned model", model="fixture", endpoint=endpoint,
                       protocolName="chat", maxOutput=256, authentication="none")
        request("config.save", revision=0, models=[profile], providers=[])
        request("projects.create", id="p", name="Owned project", path=str(second),
                instructions="", model="owned", policy="readOnly", context=[])
        assert sdk.dc_add_chat(handle, b"legacy", b"Legacy owned chat", os.fsencode(first))
        assert sdk.dc_add_chat(handle, b"project", b"Owned project chat", os.fsencode(second))
        # 收敛面默认只暴露 shell；测试绑定/切换/清空工作区的真实文件读取用完全访问
        # 避免审批弹窗干扰，工作区范围仍由 shell 沙箱与路径校验约束。
        request("permissions.set", chat="legacy", mode="full-access")
    finally:
        sdk.dc_close(handle)
    (data / "linux-settings.ini").write_text("[interface]\ndefault-model=owned\n")


@contextmanager
def launch(executable, root, data):
    environment = dict(os.environ, HOME=str(root), XDG_DATA_HOME=str(root / "local"),
                       XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"),
                       GDK_BACKEND="x11", NO_AT_BRIDGE="0", GTK_MODULES="gail:atk-bridge")
    process = subprocess.Popen([str(executable), "--data-dir", str(data)], env=environment)
    try:
        yield UI(process)
    finally:
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


class UI:
    def __init__(self, process):
        self.process = process
        self.app = wait_for(lambda: next((app for app in pyatspi.Registry.getDesktop(0)
                                          if app.get_process_id() == process.pid), None),
                            process, "owned application")

    def wait(self, check, label):
        try:
            return wait_for(check, self.process, label)
        except RuntimeError:
            print([(item.getRoleName(), item.name) for item in walk(self.app) if visible(item)][-115:])
            raise

    def item(self, name, role=None, owner=None):
        return next((item for item in walk(owner or self.app) if visible(item) and item.name == name
                     and (not role or item.getRoleName() == role)), None)

    def click(self, name, role="push button", owner=None):
        def ready():
            item = self.item(name, role, owner)
            return item if item and item.getState().contains(pyatspi.STATE_SENSITIVE) else None
        item = self.wait(ready, name)
        box = item.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
        assert box.width > 0 and box.height > 0, name
        subprocess.check_call(["xdotool", "mousemove", str(box.x + box.width // 2),
                               str(box.y + box.height // 2), "click", "1"])

    def editor(self):
        def find():
            for item in walk(self.app):
                state = item.getState()
                if (item.getRoleName() == "text" and visible(item) and state.contains(pyatspi.STATE_EDITABLE)
                        and state.contains(pyatspi.STATE_SENSITIVE)):
                    return item
        return self.wait(find, "editable text")

    def type(self, text):
        item = self.editor()
        assert item.queryEditableText().setTextContents(text)
        assert item.queryText().getText(0, -1) == text

    def choose(self, action, folder=None):
        self.click(action)
        title = "选择本对话的工作目录"
        dialog = self.wait(lambda: self.item(title), title)
        if folder is None:
            self.click("取消", owner=dialog)
            self.wait(lambda: not self.item(title) or None, "close chooser")
            return
        self.click("Home", "label", dialog)
        self.click(folder.name, "table cell", dialog)
        self.click("选择目录", owner=dialog)
        self.wait(lambda: self.item("确认关联", "push button"), "workspace review")


def records(path):
    with sqlite3.connect((path / "conversations.sqlite").as_uri() + "?mode=ro", uri=True) as db:
        return {row[0]: row[1:] for row in db.execute(
            "SELECT c.id,c.workspace,c.state,p.project,p.model,p.draft "
            "FROM chats c JOIN chat_properties p ON c.id=p.chat")}


def main(executable, sdk, mode):
    assert mode in ("baseline", "current", "temporary-access")
    with tempfile.TemporaryDirectory(prefix="gtk-optional-workspace-") as tmp, \
            Peer(("127.0.0.1", 0), Model) as peer:
        root = Path(tmp)
        data, first, second = (root / name for name in ("state", "First owned folder", "Second owned folder"))
        for path in (data, first, second):
            path.mkdir(mode=0o700)
        # 绑定目录用各自唯一的文件名验证模型看到的是所选根，不依赖 cat 审批别名。
        (first / "FIRST_SELECTED_FOLDER.txt").write_text("owned first")
        (second / "SECOND_SELECTED_FOLDER.txt").write_text("owned second")
        seed(sdk, data, "http://127.0.0.1:{}/v1".format(peer.server_port), first, second)
        peer.entered, peer.release, peer.requests = threading.Event(), threading.Event(), []
        peer.temporary_access = mode == "temporary-access"
        peer.folders = (str(first), str(second))
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        original = records(data)
        try:
            with launch(executable, root, data) as ui:
                ui.click("新聊天")
                chat = ui.wait(lambda: next(iter(records(data).keys() - original.keys()), None), "new chat ID")

                def row():
                    return records(data)[chat]

                if mode == "baseline":
                    assert Path(row()[0]) == data / "Chat Workspace", row()
                    assert not ui.item("设置工作区…") and not ui.item("清除工作区…")
                    print("REPRODUCED Build 86 new ordinary chat creates a private folder and lacks composer controls")
                    return
                assert row() == ("", None, "", "owned", ""), row()
                ui.type("FIRST NO FOLDER")
                ui.click("发送")
                ui.wait(lambda: ui.item("Unbound response: FIRST NO FOLDER"), "first unbound reply")
                ui.wait(lambda: row()[1] and "Unbound response: FIRST NO FOLDER" in row()[1] or None, "committed history")
                ui.type("UNSENT WORKSPACE DRAFT")
                ui.choose("设置工作区…")
                assert not row()[0]
                ui.choose("设置工作区…", first)
                ui.click("取消")
                ui.wait(lambda: not ui.item("确认关联") or None, "cancel review")
                assert not row()[0]
                ui.choose("设置工作区…", first)
                ui.click("确认关联")
                ui.wait(lambda: row()[0] == str(first) or None, "first path persisted")
                assert ui.editor().queryText().getText(0, -1) == "UNSENT WORKSPACE DRAFT"
                ui.type("READ FIRST")
                ui.click("发送")
                ui.wait(lambda: ui.item("FIRST_SELECTED_FOLDER verified"), "first selected folder read")
                ui.choose("更改工作区…", second)
                ui.click("确认关联")
                ui.wait(lambda: row()[0] == str(second) or None, "second path persisted")
                assert row()[2:4] == ("", "owned"), row()
                ui.type("READ SECOND")
                ui.click("发送")
                try:
                    assert peer.entered.wait(8), "actual loopback model was not started"
                    clear = ui.wait(lambda: ui.item("清除工作区…"), "clear control while busy")
                    assert not clear.getState().contains(pyatspi.STATE_SENSITIVE)
                    assert row()[0] == str(second)
                finally:
                    peer.release.set()
                ui.wait(lambda: ui.item("SECOND_SELECTED_FOLDER verified"), "second selected folder read")
                ui.type("DRAFT THROUGH CLEAR")
                ui.click("清除工作区…")
                ui.click("取消")
                ui.wait(lambda: not ui.item("确认清除") or None, "cancel clear")
                assert row()[0] == str(second)
                ui.click("清除工作区…")
                ui.click("确认清除")
                ui.wait(lambda: not row()[0] or None, "unbound path after clear")
                assert ui.editor().queryText().getText(0, -1) == "DRAFT THROUGH CLEAR"
                ui.type("AFTER CLEAR")
                ui.click("发送")
                ui.wait(lambda: ui.item("Unbound response: AFTER CLEAR"), "unbound after clear")
                ui.wait(lambda: "Unbound response: AFTER CLEAR" in row()[1] or None, "committed follow-up")
                ui.type("COLD DRAFT")
                ui.wait(lambda: row()[4] == "COLD DRAFT" or None, "draft committed")
                before_restart = row()
                assert {key: records(data)[key] for key in original} == original
                assert len(peer.requests) == 6, len(peer.requests)
                print("PASS actual GTK create, cancel, bind, root-scoped reads, change, busy guard, clear, and continued chat")
            with launch(executable, root, data) as ui:
                # 当前客户端以首条输入生成标题。重启后按这个标题打开原会话，不能误点新建按钮。
                ui.click("FIRST NO FOLDER", "table cell")
                ui.wait(lambda: ui.item("设置工作区…"), "unbound control after cold reopen")
                assert records(data)[chat] == before_restart
                assert ui.editor().queryText().getText(0, -1) == "COLD DRAFT"
                assert len(peer.requests) == 6
                print("PASS native cold reopen kept the same ordinary chat, draft, model, messages and empty binding")
        finally:
            peer.release.set()
            peer.shutdown()


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), sys.argv[3])
