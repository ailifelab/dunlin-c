"""用本机模型协议和真实桌面任务服务核对附件发送与队首提交。"""
import http.server
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import tempfile
import threading
import time
from uuid import uuid4

from cli_desktop_controls import cli, encode, invoke, running_owner


class LocalPeer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        row = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append((self.path, self.headers.get("Authorization"), row))
        fail = self.server.fail
        response = dict(role="assistant", content="local-reply-%d" % len(self.server.calls))
        if fail:
            content = encode(dict(error=dict(message="LOCAL_FAILURE")))
        elif row.get("stream"):
            choice = dict(index=0, delta=response, finish_reason="stop")
            content = b"data: " + encode(dict(choices=[choice])) + b"\n\ndata: [DONE]\n\n"
        else:
            content = encode(dict(choices=[dict(index=0, message=response, finish_reason="stop")]))
        self.send_response(400 if fail else 200)
        self.send_header("Content-Type", "text/event-stream" if not fail and row.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(content)))
        self.end_headers()
        self.wfile.write(content)


def send_tty(root, *args, answer, expected, change=None):
    # 只确认临时根的合成文本附件发送至本机模型，禁止回答任何工具审批。
    master, slave = pty.openpty()
    try:
        cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", *args]
        with subprocess.Popen(cmd, stdin=slave, stderr=slave, stdout=subprocess.PIPE, cwd=root.parent) as proc:
            try:
                shown = b""
                while b"[y/N]" not in shown:
                    assert select.select([master], [], [], 8)[0], (shown, proc.poll())
                    shown += os.read(master, 4096)
                assert b"Upload this selection" in shown and b"profile" in shown and b"127.0.0.1" not in shown
                assert all(part in shown for part in (b"frozen-message", b"frozen.txt", b"frozen-bytes", b"sha256="))
                if change:
                    change()
                os.write(master, answer.encode() + b"\n")
                out, _ = proc.communicate(timeout=12)
                assert proc.returncode == expected, (args, out, proc.returncode)
                return json.loads(out)
            finally:
                if proc.poll() is None:
                    proc.terminate()
    finally:
        os.close(master)
        os.close(slave)


def exercise(base, server, running_owner=running_owner):
    root = base / "profiles"
    root.mkdir(mode=0o700)
    os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_DATA_HOME=str(base),
                      XDG_CONFIG_HOME=str(base), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")

    def call(*args, **kw):
        return invoke(root, "--json", "--identity", "local", *args, **kw)

    def finish(info, phase="completed"):
        assert info["ok"], info
        task = info["data"]["id"]
        limit = time.monotonic() + 18
        while True:
            row = call("status", task)["data"]
            if row["state"] not in ("queued", "running", "waiting_credential"):
                assert row["state"] == phase, row
                return row
            assert time.monotonic() < limit, row
            time.sleep(.04)

    def args(row, request):
        return ["queue-send", chat, request, row["id"], row["receipt"], row["version"]]

    def queued(body, *attachment):
        return call("--stdin", "queue-add", chat, str(uuid4()), *attachment, stdin=body)["items"][-1]

    def payload(i):
        path, auth, row = server.calls[i]
        assert not auth and path == "/v1/chat/completions"
        assert row["model"] == "wire" and not row.get("tools")
        assert "desktop_delivery" not in str(row)
        return json.dumps(row["messages"], ensure_ascii=False)

    call("identity-init")
    url = "http://127.0.0.1:%s/v1" % server.server_port
    call("--revision", "0", "provider-add", "test", "本地", "chat", url)
    call("--revision", "1", "model-add", "test", "profile", "wire", "本机模型", "256")
    with running_owner(base, root):
        first = finish(call("start", "test", "wire", "start1", "initial"))
        chat = first["chat_id"]
        assert first["id"] == call("request", "start1")["data"]["id"]
        assert call("request", "none", code=1)["data"]["error"] == "native_request_not_found"
    draft = call("draft", chat)
    call("--stdin", "draft-save", chat, draft["etag"], stdin=b"local-composer")
    one = queued(b"first-body")
    two = queued(b"second-body")
    selection = call("--stdin", "attachment-add", chat, "sample.txt", stdin=b"attached-clip")
    action = ["attachment-send", chat, "attach1", selection["revision"]]
    call("--stdin", *action, stdin=b"caption", code=69)
    invoke(root, *action, "caption", code=64)
    call("--stdin", *args(one, "extra"), stdin=b"unused", code=64)
    call(*action[:3], "bad", "caption", code=64)
    with running_owner(base, root):
        call(*action[:3], "0" * 64, "caption", code=1)
        call(*args(two, "later"), code=1)
        call(*args(one, "bad")[:-1], "0" * 64, code=1)
        assert call("queue-list", chat)["count"] == 2
        assert len(server.calls) == 1
        ordinary = finish(call("followup", chat, "ordinary", "ordinary"))
        assert ordinary["chat_id"] == chat and "attached-clip" not in payload(1)
        assert call("attachment-list", chat)["items"] == selection["items"]
        sent = finish(call("--stdin", *action, stdin=b"caption"))
        assert "caption" in payload(2) and "attached-clip" in payload(2)
        assert call("attachment-list", chat)["count"] == 0
        assert call("queue-list", chat)["count"] == 2
        call("--stdin", *action, stdin=b"caption", code=1)
        assert call("request", "attach1")["data"]["id"] == sent["id"]
        assert len(server.calls) == 3 and call("draft", chat)["draft"] == "local-composer"
        print("PASS explicit attachment selection, ordinary followup keeps draft, missing response lookup", flush=True)
        first_job = finish(call(*args(one, "queue1")))
        assert "first-body" in payload(3) and "second-body" not in payload(3) and "[queued]" not in payload(3)
        assert call("queue-list", chat)["items"] == [two]
        assert call("request", "queue1")["data"]["id"] == first_job["id"]
        assert not call(*args(two, "queue1"), code=1)["ok"]
        assert call("queue-list", chat)["items"] == [two]
    with running_owner(base, root):
        assert call("request", "queue1")["data"]["state"] == "completed"
        call(*args(one, "queue1"), code=1)
        finish(call(*args(two, "queue2")))
        assert "second-body" in payload(4)
        assert call("queue-list", chat)["count"] == 0 and len(server.calls) == 5
        assert call("draft", chat)["draft"] == "local-composer"
    print("PASS exact FIFO, stale receipt/version, request conflict, restart and no duplicate submission", flush=True)
    frozen = call("--stdin", "attachment-add", chat, "frozen.txt", stdin=b"frozen-bytes")
    item = queued(b"frozen-message", frozen["revision"])
    assert item["attachmentCount"] == 1
    with running_owner(base, root):
        send_tty(root, *args(item, "frozen1"), answer="n", expected=1)
        call(*args(item, "frozen1"), code=1)
        assert len(server.calls) == 5 and call("queue-list", chat)["count"] == 1
        finish(send_tty(root, *args(item, "frozen1"), answer="yes", expected=0))
        assert "frozen-message" in payload(5) and "frozen-bytes" in payload(5)
        assert call("queue-list", chat)["count"] == 0
    print("PASS frozen upload canceled and then confirmed to a local endpoint", flush=True)
    failed = queued(b"settled-once")
    server.fail = True
    with running_owner(base, root):
        finish(call(*args(failed, "failed")), "failed")
        assert "settled-once" in payload(6)
        assert call("queue-list", chat)["count"] == 0
    server.fail = False
    with running_owner(base, root):
        assert call("request", "failed")["data"]["state"] == "failed"
        call(*args(failed, "again"), code=1)
        assert len(server.calls) == 7
        rows = call("messages", chat)["messages"]
        assert sum("settled-once" in r["content"] for r in rows) == 1
    print("PASS 400 after user commit, history retained and no replay on restart", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dl-delivery-") as tmp:
        with http.server.HTTPServer(("127.0.0.1", 0), LocalPeer) as endpoint:
            endpoint.calls = []
            endpoint.fail = False
            thread = threading.Thread(target=endpoint.serve_forever, daemon=True)
            thread.start()
            try:
                exercise(Path(tmp).resolve(), endpoint)
            finally:
                endpoint.shutdown()
                thread.join(timeout=3)
