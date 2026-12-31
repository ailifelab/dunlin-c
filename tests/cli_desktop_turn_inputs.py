"""用一次性项目和回环接收端核对每轮实际发送的引用。"""
import hashlib
import http.server
import json
from pathlib import Path
import tempfile
import threading
import time

from cli_desktop_controls import encode, invoke, running_owner
from cli_desktop_dialog import terminal
from cli_desktop_saved_permissions import prepare_chats
from cli_desktop_workspace_plus import ws_apply


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.headers.get("Authorization") is None
        self.server.calls.append(body["messages"][-1]["content"])
        msg = dict(role="assistant", content="已收到")
        if body.get("stream"):
            first = encode(dict(choices=[dict(index=0, delta=msg, finish_reason=None)]))
            last = encode(dict(choices=[dict(index=0, delta={}, finish_reason="stop")]))
            result = b"data: " + first + b"\n\ndata: " + last + b"\n\ndata: [DONE]\n\n"
        else:
            result = encode(dict(choices=[dict(index=0, message=msg, finish_reason="stop")]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(result)))
        self.end_headers()
        self.wfile.write(result)


def exercise(base, peer, owner=running_owner):
    peer.calls = []
    root, work, _, call = prepare_chats(base, peer)
    path = work / "source.txt"
    sha = hashlib.sha256(path.read_bytes()).hexdigest()
    ws_apply(root, "--revision", "1", "project-set", "proj", "pin", path.name, sha)
    path.write_text("after-edit-仅在确认后附带")
    new = hashlib.sha256(path.read_bytes()).hexdigest()
    valid = ("--reference", path.name, new)

    def wait(cmd, expected="completed"):
        row = call(*cmd)["data"]
        task = row["id"]
        deadline = time.monotonic() + 18
        while time.monotonic() < deadline:
            row = call("status", task)["data"]
            if row["state"] not in ("queued", "running", "waiting_credential"):
                assert row["state"] == expected, row
                return task
            time.sleep(.04)
        raise AssertionError(row)

    with owner(base, root):
        plain = ("followup", "agent", "no-refs", "只提交正文")
        wait(plain)
        print("default project request", len(peer.calls), "contains edited file",
              any(path.read_text() in str(message) for message in peer.calls), flush=True)
        assert peer.calls == [plain[-1]], "未选择的项目文件进入了本轮模型请求"
        start = ("--terminal-approval", "start", "local", "wire", "new-chat", "新对话", "proj")
        wait(start)
        assert peer.calls[-1] == "新对话"
        print("PASS default sends only the prompt on a pinned project, followup and start", flush=True)
        for args in [valid+valid+plain, valid+("status", "task"),
                     ("--reference", path.name, sha[:63], *plain),
                     ("--reference", "../outside", new, *plain), valid+start[:-1],
                     ("--reinclude", "0", new, *plain),
                     ("--reinclude", "1", new, "--reinclude", "2", sha, *plain),
                     ("--reinclude", "1", new, *start)]:
            call(*args, code=64)
        invoke(root, *valid, *plain, code=64)
        assert not call(*valid, *plain, code=1)["ok"]
        stale = ("--reference", path.name, sha, "followup", "agent", "stale", "取消传送")
        wait(stale, "failed")
        wait(("--reference", "other.txt", new, "followup", "request", "missing", "未固定"), "failed")
        assert peer.calls == [plain[-1], "新对话"]
        cmd = valid+("followup", "agent", "chosen", "引用当前版本")
        chosen = wait(cmd)
        assert "dunlin_project_references" in peer.calls[-1] and path.read_text() in peer.calls[-1]
        assert call(*cmd)["data"]["id"] == chosen
        assert not call(*cmd[3:], code=1)["ok"]
        print("PASS explicit selection and version, no model request on stale or unpinned, request conflicts", flush=True)
        wait(valid+("--terminal-approval", "start", "local", "wire", "new-chosen", "随新对话发送", "proj"))
        assert path.read_text() in peer.calls[-1]
        wait(("followup", "agent", "next", "下一轮"))
        assert len(peer.calls) == 5 and peer.calls[-1] == "下一轮"
        wait(("--reinclude", "91", new, "followup", "request", "stale-rec", "查找原文"), "failed")
        assert len(peer.calls) == 5
        print("PASS per-turn scope, new task selection, no silent fallback from missing source", flush=True)
    with owner(base, root):
        assert call(*cmd)["data"]["id"] == chosen
        assert call("request", "chosen")["data"]["id"] == chosen
        assert len(peer.calls) == 5
        print("PASS restart deduplication including the exact attachments to this turn", flush=True)

        with terminal(root, *valid, "chat", "agent") as (_, run):
            assert b"next message" in run()
            run(text="/status")
            assert len(peer.calls) == 5
            assert "已收到".encode() in run(text="选择本轮文件")
            assert len(peer.calls) == 6 and path.read_text() in peer.calls[-1]
            assert "已收到".encode() in run(text="再次发送")
            assert peer.calls[6:] == ["再次发送"]
        with terminal(root, *valid, "chat", "agent") as (_, run):
            run()
            run(text="/clear-input")
            assert "已收到".encode() in run(text="清除选择")
            assert peer.calls[7:] == ["清除选择"]
        print("PASS interactive chat consumes the selection once and supports clearing before send", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dl-turn-") as folder:
        with http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                exercise(Path(folder).resolve(), server)
            finally:
                server.shutdown()
