"""对在线宿主实际插入一条用户消息，核对下一步的模型输入和持久历史。"""
import http.server
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import threading
import time
from uuid import uuid4

from cli_desktop_controls import cli, encode, invoke, running_owner


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        peer.calls.append((self.path, self.headers.get("Authorization"), body))
        step = len(peer.calls)
        reason = "stop"
        message = dict(role="assistant", content="Finished %d" % step)
        if step == 2:
            peer.started.set()
            if not peer.release.wait(timeout=25):
                self.send_error(408)
                return
            reason = "tool_calls"
            # 只读合成任务列表。测试中不答复任何提权或工具执行审批。
            tool = dict(type="function", id="inbox-step", function=dict(name="job_list", arguments="{}"))
            if body.get("stream"):
                tool["index"] = 0
            message = dict(role="assistant", content=None, tool_calls=[tool])
        if body.get("stream"):
            one = encode(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
            two = encode(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
            content = b"data: " + one + b"\n\ndata: " + two + b"\n\ndata: [DONE]\n\n"
        else:
            content = encode(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(content)))
        self.end_headers()
        self.wfile.write(content)


def withdraw(root, chat, row, expected=0, choice="n"):
    master, slave = pty.openpty()
    try:
        args = [cli, "--desktop-data", str(root), "--identity", "local", "--json",
                "queue-withdraw", chat, row["id"], row["receipt"], row["version"]]
        with subprocess.Popen(args, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as child:
            try:
                prompt = b""
                while b"[y/N]" not in prompt:
                    assert select.select([master], [], [], 8)[0], (prompt, child.poll())
                    prompt += os.read(master, 4096)
                assert b"Withdraw" in prompt and row["id"].encode() in prompt
                os.write(master, (choice + "\n").encode())
                stdout, _ = child.communicate(timeout=8)
                assert child.returncode == expected, (stdout, child.returncode)
                return json.loads(stdout)
            finally:
                if child.poll() is None:
                    child.terminate()
    finally:
        os.close(master)
        os.close(slave)


def exercise(base, peer, running_owner=running_owner):
    root = base / "profiles"
    root.mkdir(mode=0o700)
    os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_DATA_HOME=str(base),
                      XDG_CONFIG_HOME=str(base), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")

    def call(*args, **kwargs):
        return invoke(root, "--identity", "local", "--json", *args, **kwargs)

    def done(request):
        deadline = time.monotonic() + 15
        assert request["ok"], request
        while time.monotonic() < deadline:
            row = call("status", request["data"]["id"])["data"]
            if row["state"] in ("queued", "running", "waiting_credential"):
                time.sleep(.04)
                continue
            assert row["state"] == "completed", row
            return row["chat_id"]
        raise AssertionError(row)

    url = "http://127.0.0.1:%s/v1" % peer.server_port
    call("identity-init")
    call("--revision", "0", "provider-add", "local", "本地", "chat", url)
    call("--revision", "1", "model-add", "local", "profile", "wire", "测试模型", "512")
    with running_owner(base, root):
        chat = done(call("start", "local", "wire", "inbox", "initial-message"))
    tag = call("draft", chat)["etag"]
    call("--stdin", "draft-save", chat, tag, stdin=b"later-message")
    call("queue-live", chat, code=69)
    msg, note = str(uuid4()), str(uuid4())
    with running_owner(base, root):
        assert not call("queue-live", chat)["available"]
        call("--stdin", "queue-insert", chat, msg, "0" * 64, stdin=b"too-early", code=1)
        action = call("--terminal-approval", "followup", chat, "run", "main-message", "ask")
        try:
            assert peer.started.wait(10), call("status", action["data"]["id"])
            active = call("queue-live", chat)
            assert active["available"] and len(active["run"]) == 64, active
            run = active["run"]
            print("PASS observed a live run with the model request held open", flush=True)
            item = call("--stdin", "queue-post", chat, note, stdin=b"later-message")
            assert item["state"] == "pending" and item["insertRequested"] is False
            assert "later-message" not in str(item)
            assert call("draft", chat)["draft"] == "later-message"
            revised = call("--stdin", "queue-revise", chat, note, item["receipt"],
                           item["version"], stdin=b"retained")
            assert revised["receipt"] == item["receipt"] and revised["version"] != item["version"]
            call("--stdin", "queue-revise", chat, note, item["receipt"], item["version"],
                 stdin=b"stale", code=1)
            call("--stdin", "queue-insert", chat, msg, "0" * 64, stdin=b"bad-run", code=1)
            call("--stdin", "queue-insert", "missing", msg, run, stdin=b"bad-chat", code=1)
            command = ["--stdin", "queue-insert", chat, msg, run]
            accepted = call(*command, stdin=b"interim-observation")
            assert accepted["state"] == "pending" and accepted["insertRequested"]
            assert call(*command, stdin=b"interim-observation") == accepted
            call(*command, stdin=b"bad-duplicate", code=1)
            assert call("queue-list", chat)["count"] == 2
            print("PASS queue while busy, stale edit, wrong chat, wrong run and idempotent insertion", flush=True)
        finally:
            peer.release.set()
        assert done(action) == chat
        assert len(peer.calls) == 3, len(peer.calls)
        assert all(p == "/v1/chat/completions" and auth is None for p, auth, _ in peer.calls)
        messages = peer.calls[2][2]["messages"]
        visible = [m.get("content") for m in messages if m["role"] == "user"]
        assert visible == ["initial-message", "main-message", "interim-observation"], visible
        assert any(m["role"] == "tool" for m in messages)
        assert all("retained" not in str(m) for m in messages)
        assert not call("queue-live", chat)["available"]
        assert call(*command, stdin=b"interim-observation")["state"] == "committed"
        call("--stdin", "queue-insert", chat, str(uuid4()), run, stdin=b"too-late", code=1)
        assert call("queue-list", chat)["count"] == 1
        assert call("draft", chat)["draft"] == "later-message"
        print("PASS one interim observation reached the next model step, late offer rejected", flush=True)
    with running_owner(base, root):
        assert not call("queue-live", chat)["available"]
        assert call(*command, stdin=b"interim-observation")["state"] == "committed"
        if sys.platform == "darwin":
            denied = subprocess.run([cli, "--desktop-data", str(root), "--identity", "local",
                                     "queue-withdraw", chat, item["id"], item["receipt"], item["version"]],
                                    stdin=subprocess.DEVNULL, capture_output=True, timeout=8)
            assert denied.returncode == 64 and b"terminal" in denied.stderr, denied
        withdraw(root, chat, item, 1, "yes")
        withdraw(root, chat, revised, 1)
        assert call("queue-list", chat)["count"] == 1
        assert withdraw(root, chat, revised, 0, "yes")["state"] == "withdrawn"
        assert withdraw(root, chat, revised, 0, "yes")["state"] == "withdrawn"
        assert call("queue-list", chat)["count"] == 0
        users = [r["content"] for r in call("messages", chat)["messages"] if r["role"] == "user"]
        assert users == visible and len(peer.calls) == 3
        print("PASS restart, no duplicate delivery, stale withdrawal, decline and exact withdrawal")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dl-inbox-") as temporary:
        with http.server.HTTPServer(("127.0.0.1", 0), Peer) as endpoint:
            endpoint.calls = []
            endpoint.started = threading.Event()
            endpoint.release = threading.Event()
            thread = threading.Thread(target=endpoint.serve_forever, daemon=True)
            thread.start()
            try:
                exercise(Path(temporary).resolve(), endpoint)
            finally:
                endpoint.release.set()
                endpoint.shutdown()
                thread.join(timeout=3)
