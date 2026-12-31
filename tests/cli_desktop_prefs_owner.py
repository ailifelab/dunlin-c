"""在隔离身份中验证 Command 外部任务固定逐次审批。参数为 CLI SDK。"""
from contextlib import closing
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import data, encode, invoke, running_owner, sdk
from cli_desktop_prefs import review, show
from desktop_fixture_sqlite import isolated_sqlite


class TextOnly(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        # 仅接收本测试发送的文本，不提议工具，不返回任何审批信号。
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.headers.get("Authorization") is None
        assert body["model"] == "wire"
        assert body["messages"][-1]["content"] == "ping"
        self.server.hits += 1
        answer = dict(role="assistant", content="pong")
        if body.get("stream"):
            reply = (b"data: " + encode(dict(choices=[dict(index=0, delta=answer, finish_reason=None)])) +
                     b"\n\ndata: " + encode(dict(choices=[dict(index=0, delta={}, finish_reason="stop")])) +
                     b"\n\ndata: [DONE]\n\n")
        else:
            reply = encode(dict(choices=[dict(index=0, message=answer, finish_reason="stop")]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


def exercise(base, server):
    root, work = base / "id", base / "work"
    root.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_DATA_HOME=str(base),
                      XDG_CONFIG_HOME=str(base), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")

    def call(*args):
        return invoke(root, "--json", "--identity", "local", *args)

    call("identity-init")
    call("--revision", "0", "provider-add", "local", "回环", "chat", "http://127.0.0.1:%d/v1" % server.server_port)
    call("--revision", "1", "model-add", "local", "saved", "wire", "模型", "256")
    call("project-add", "proj", "项目", str(work))
    if sys.platform == "darwin":
        (root / "settings.json").write_bytes(encode(dict(profileID="saved", showReasoning=False, theme="light",
                                                        general=dict(defaultPermissionMode="full-access"))))
    catalog = sdk.dc_identity_open(os.fsencode(root))
    store = sdk.dc_open(os.fsencode(root))
    assert catalog and store
    try:
        assert sdk.dc_add_chat(store, b"native", b"native", os.fsencode(work))
        data(sdk.dc_workspace_request(store, encode(dict(op="chats.update", id="native", field="model", value="saved"))))
        if sys.platform == "linux":
            data(sdk.dc_workspace_request(store, encode(dict(op="permissions.select", chat="native", mode="full-access"))))
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    with running_owner(base, root):
        assert call("permissions", "native")["mode"] == "full-access"
        task = call("--terminal-approval", "start", "local", "wire", "newtask", "ping", "proj")["data"]["id"]
        result = call("wait", task, "15")["data"]
        assert result["state"] == "completed", result
        chat = result["chat_id"]
        mode = call("permissions", chat)["mode"]
        print("owner project start, local=full-access, external=%s, text requests=%d" % (mode, server.hits))
        assert mode == "request", "external project inherited local mode"
    assert call("permissions", chat)["mode"] == "request"
    assert call("permissions", "native")["mode"] == "full-access"
    assert server.hits == 1 and not list(work.iterdir())
    print("PASS persistent request mode on an external chat, local chat unchanged, no side effects")
    with running_owner(base, root):
        task = call("start", "local", "wire", "plain", "ping")["data"]["id"]
        plain = call("wait", task, "15")["data"]
        assert plain["state"] == "completed"
        unbound = plain["chat_id"]
        assert call("permissions", unbound)["mode"] == "request"
        assert show(root)["settings"]["default-permission"] == "full-access"
        task = call("--chat-permissions", "followup", "native", "before", "ping", "ask")["data"]["id"]
        assert call("wait", task, "15")["data"]["state"] == "completed"
    assert server.hits == 3
    assert review(root, show(root), "default-permission", "agent")["settings"]["default-permission"] == "agent"
    expected = "agent" if sys.platform == "darwin" else "full-access"
    with running_owner(base, root):
        for name in (chat, unbound):
            assert call("permissions", name)["mode"] == "request"
        assert call("permissions", "native")["mode"] == expected
        task = call("--chat-permissions", "followup", "native", "after", "ping", "ask")["data"]["id"]
        assert call("wait", task, "15")["data"]["state"] == "completed"
    # 只在本测试独占的数据目录内读取持久化结果，验证每次实际发送时的生效值。
    with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as db:
        rows = db.execute("SELECT chat,snapshot FROM run_records ORDER BY rowid").fetchall()
        actual = [(name, json.loads(snapshot)["_permission_mode"]) for name, snapshot in rows]
        assert actual == [(chat, "request"), (unbound, "request"), ("native", "full-access"), ("native", expected)], actual
        saved = dict(db.execute("SELECT chat,mode FROM chat_permission_modes"))
        assert saved[chat] == saved[unbound] == "request"
        assert db.execute("SELECT COUNT(*) FROM tool_records").fetchone() == (0,)
    assert server.hits == 4 and not list(work.iterdir())
    print("PASS project and ordinary external starts pinned to request, local followup snapshots full-access ->",
          expected, "across a default change, four text requests, zero tool records")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pref-owner-") as tmp:
        with http.server.HTTPServer(("127.0.0.1", 0), TextOnly) as peer:
            peer.hits = 0
            thread = threading.Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                exercise(Path(tmp).resolve(), peer)
            finally:
                peer.shutdown()
                thread.join()
