"""只使用已构建的 macOS Command，从空目录验收到重开后的工具回执。"""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import pty
import re
import secrets
import select
import subprocess
import sys
import tempfile
import threading


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


class LocalChat(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        # 回环只负责确定性回复，实际文件必须由 Command 读取。
        peer = self.server
        assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert payload["model"] == "wire"
        messages = payload["messages"]
        turn = len(peer.calls)
        peer.calls.append(messages[-1]["role"])
        reason = "stop"
        reply = dict(role="assistant", content="收到第一轮")
        if turn == 0:
            assert messages[-1]["content"] == "开始验收"
        elif turn in (1, 3):
            assert peer.marker not in json.dumps(messages)
            tools = {t["function"]["name"] for t in payload["tools"]}
            if turn == 1:
                assert any(m.get("content") == "收到第一轮" for m in messages)
                assert "shell" in tools and "read_file" not in tools
                name, args = "shell", {"command": "cat sample.txt"}
            else:
                assert "read_file" in tools and "shell" not in tools
                name, args = "read_file", {"path": "sample.txt"}
            print("offered", name, "tools", len(tools))
            call = dict(id="project-read", type="function",
                        function=dict(name=name, arguments=json.dumps(args)))
            if payload.get("stream"):
                call["index"] = 0
            reply = dict(role="assistant", content=None, tool_calls=[call])
            reason = "tool_calls"
        else:
            assert turn in (2, 4) and messages[-1]["tool_call_id"] == "project-read"
            assert peer.marker in messages[-1]["content"]
            reply["content"] = peer.marker
        if payload.get("stream"):
            chunks = [dict(index=0, delta=reply, finish_reason=None), dict(index=0, delta={}, finish_reason=reason)]
            body = b"".join(b"data: " + encode(dict(choices=[c])) + b"\n\n" for c in chunks) + b"data: [DONE]\n\n"
        else:
            body = encode(dict(choices=[dict(index=0, message=reply, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if payload.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def exercise(exe, base, peer):
    home, root, work = (base / part for part in ("home", "data", "project"))
    for path in (home, root, work):
        path.mkdir(mode=0o700)
    sample = work / "sample.txt"
    sample.write_text(peer.marker)
    env = dict(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(base) + "/", PATH="/usr/bin:/bin:/usr/sbin:/sbin",
               XDG_CONFIG_HOME=str(home), XDG_DATA_HOME=str(home), XDG_CACHE_HOME=str(home),
               NO_PROXY="127.0.0.1,localhost", no_proxy="127.0.0.1,localhost", LANG="en_US.UTF-8")
    prefix = [exe, "--desktop-data", root, "--identity", "local"]

    def call(*args):
        p = subprocess.run([*prefix, "--json", *args], env=env, cwd=base,
                           input=b"", capture_output=True, timeout=30)
        assert p.returncode == 0, (args[0], p.returncode, p.stdout[:170], p.stderr[:170])
        return json.loads(p.stdout)

    @contextmanager
    def owner():
        # 只关停本例创建的独立写者，不接管任何已运行客户端。
        with subprocess.Popen([*prefix, "owner"], cwd=base, env=env, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                assert select.select([proc.stdout], [], [], 15)[0]
                assert proc.stdout.readline().strip() == b"Desktop Command owner ready."
                yield
            finally:
                if proc.poll() is None:
                    proc.terminate()
                proc.wait(timeout=15)

    assert call("identity-init")["identity"] == "local"
    call("--revision", "0", "provider-add", "lab", "验收", "chat", f"http://127.0.0.1:{peer.server_port}/v1")
    call("--revision", "1", "model-add", "lab", "sample", "wire", "本地模型", "1024")
    call("project-add", "demo", "验收项目", str(work))
    assert call("projects")["projects"][0]["id"] == "demo"
    print("PASS empty desktop, identity, provider, model and project through CLI only")
    with owner():
        # 没有图形端审批人时，省略终端审批的项目任务必须在触达模型前被拒绝。
        denied = call("start", "lab", "wire", "no-review", "开始验收", "demo")["data"]["id"]
        assert call("wait", denied, "15")["data"]["state"] == "failed"
        failure = call("status", denied)["data"]
        assert "explicit terminal approval" in failure.get("text", ""), failure
        assert not peer.calls and not call("sessions")["chats"]
        print("PASS denied without approval channel, no HTTP or chat, status:", failure["text"])
        first = ("--terminal-approval", "start", "lab", "wire", "boot-1", "开始验收", "demo")
        task = call(*first)["data"]["id"]
        one = call("wait", task, "15")["data"]
        assert one["state"] == "completed", (call("status", task), peer.calls)
        chat = one["chat_id"]
        assert call(*first)["data"]["id"] == task and peer.calls == ["user"]
    assert call("permissions", chat)["mode"] == "request"
    assert call("messages", chat)["messages"][-1]["content"] == "收到第一轮"
    print("PASS standalone owner, project start, duplicate request ID, offline messages and request policy")
    with owner():
        second = ("--chat-permissions", "followup", chat, "boot-2", "读取 sample.txt")
        task = call(*second)["data"]["id"]
        two = call("wait", task, "15")["data"]
        assert two["state"] == "completed" and two["chat_id"] == chat, (call("status", task), peer.calls)
        assert call(*second)["data"]["id"] == task
    actions = call("actions", chat)["actions"]
    assert [(a["name"], a["stage"], a["outcome"]) for a in actions] == [("shell", "committed", "completed")]
    assert peer.calls == ["user", "user", "tool"]
    assert call("messages", chat)["messages"][-1]["content"] == peer.marker
    assert list(work.iterdir()) == [sample] and sample.read_text() == peer.marker
    print("PASS owner restart, same chat, single actual read, one receipt, three HTTP requests, no repeated effect")

    # 只确认由测试程序自己发起的固定配置变更。此时写者已退出，不能响应模型审批。
    revision = call("projects")["projects"][0]["revision"]
    cmd = ["--revision", str(revision), "project-set", "demo", "policy", "readOnly"]
    digest = call(*cmd, "preview")["digest"]
    assert re.fullmatch("[a-f0-9]{64}", digest)
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([*prefix, "--json", *cmd, "confirm", digest], cwd=base,
                              env=env, stdin=slave, stdout=subprocess.PIPE, stderr=slave) as proc:
            try:
                display = b""
                while b"[y/N]" not in display:
                    assert len(display) < 4096 and select.select([master], [], [], 10)[0], display[:250]
                    display += os.read(master, 1024)
                assert b"Policy ask" in display and os.fsencode(work) in display, display[:300]
                os.write(master, b"yes\n")
                output, _ = proc.communicate(timeout=12)
                assert proc.returncode == 0 and json.loads(output)["identity"] == "local"
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)
    assert call("projects")["projects"][0]["policy"] == "readOnly"
    with owner():
        task = call("--terminal-approval", "start", "lab", "wire", "boot-3", "只读检查", "demo")["data"]["id"]
        three = call("wait", task, "15")["data"]
        assert three["state"] == "completed" and three["chat_id"] != chat, (call("status", task), peer.calls)
    other = three["chat_id"]
    actions = call("actions", other)["actions"]
    assert [(a["name"], a["stage"], a["outcome"]) for a in actions] == [("read_file", "committed", "completed")]
    assert peer.calls == ["user", "user", "tool", "user", "tool"]
    assert call("messages", other)["messages"][-1]["content"] == peer.marker
    assert list(work.iterdir()) == [sample] and sample.read_text() == peer.marker
    print("PASS policy changed through CLI, readOnly new chat, real read_file receipt, same random marker, no writes")


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__ or len(sys.argv) != 2:
        raise SystemExit("需要 macOS、断言和已签名的 Command 路径")
    with tempfile.TemporaryDirectory(prefix="dcboot-") as tmp, HTTPServer(("127.0.0.1", 0), LocalChat) as peer:
        peer.calls, peer.marker = [], secrets.token_hex(16)
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(Path(sys.argv[1]).resolve(strict=True), Path(tmp).resolve(), peer)
        finally:
            peer.shutdown()
            thread.join()
