"""从终端发起本地模拟任务，实际核验已保存的权限与逐次复审的区别。"""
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

from cli_desktop_controls import cli, data, encode, invoke, running_owner, sdk


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.headers.get("Authorization") is None
        peer = self.server
        last = body["messages"][-1]
        peer.calls.append(last["role"])
        if last["role"] == "user":
            command, name = last["content"].split()
            if command == "write":
                shell = "printf 'test-owned' > " + name
            else:
                assert command == "read"
                shell = "ls ."
            call = dict(type="function", id="known%d" % len(peer.calls),
                        function=dict(name="shell", arguments=json.dumps(dict(command=shell))))
            if body.get("stream"):
                call["index"] = 0
            msg = dict(role="assistant", content=None, tool_calls=[call])
            reason = "tool_calls"
        else:
            assert last["role"] == "tool"
            msg = dict(role="assistant", content="end")
            reason = "stop"
        if body.get("stream"):
            first = encode(dict(choices=[dict(index=0, delta=msg, finish_reason=None)]))
            last = encode(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
            result = b"data: " + first + b"\n\ndata: " + last + b"\n\ndata: [DONE]\n\n"
        else:
            result = encode(dict(choices=[dict(index=0, message=msg, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(result)))
        self.end_headers()
        self.wfile.write(result)


def reject(root, task, name):
    # 审批回路只能拒绝。直接完成的文件效果只能来自所测的权限规则。
    master, slave = pty.openpty()
    try:
        cmd = [cli, "--desktop-data", str(root), "--identity", "local", "review", task]
        # 此处逐字核对英文拒绝回执。仅固定本次复审的语言，不改桌面偏好或其他子进程。
        env = dict(os.environ, DUNLIN_LANGUAGE="en") if sys.platform == "darwin" else None
        with subprocess.Popen(cmd, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE, env=env) as p:
            try:
                display = b""
                while b"[y/N]" not in display:
                    assert select.select([master], [], [], 8)[0]
                    display += os.read(master, 4096)
                assert b"shell" in display and name.encode() in display
                os.write(master, b"no\n")
                code = p.wait(timeout=10)
                while select.select([master], [], [], 0)[0]:
                    display += os.read(master, 4096)
                assert code == 1 and b"Tool request declined in terminal" in display, (code, display[-150:])
                row = invoke(root, "status", task)["data"]
                assert row["state"] == "failed" and row["diagnostic"]["status"] == "denied", row
                assert row["diagnostic"]["approvalObserved"] and row["text"] == "Native turn status: denied", row
                actions = invoke(root, "actions", row["chat_id"])["actions"]
                assert any(a["name"] == "shell" and "denied" in (a.get("outcome"), a["stage"]) for a in actions)
            finally:
                if p.poll() is None:
                    p.terminate()
    finally:
        os.close(master)
        os.close(slave)


def prepare_chats(base, peer):
    root = base / "profiles"
    work = base / "work"
    root.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    (work / "source.txt").write_text("owned")
    os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_DATA_HOME=str(base),
                      XDG_CONFIG_HOME=str(base), no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")

    def call(*args, **kwargs):
        return invoke(root, "--identity", "local", "--json", *args, **kwargs)
    call("identity-init")
    url = "http://127.0.0.1:%s/v1" % peer.server_port
    call("--revision", "0", "provider-add", "local", "本机", "chat", url)
    call("--revision", "1", "model-add", "local", "saved", "wire", "测试模型", "256")
    call("project-add", "proj", "临时项目", str(work))
    modes = ("request", "agent", "full-access")
    for chat in modes:
        call("--revision", "1", "session-add", chat, "会话 " + chat, "proj")
    catalog = sdk.dc_identity_open(os.fsencode(root))
    db = sdk.dc_open(os.fsencode(root))
    assert catalog and db
    try:
        for chat in modes:
            data(sdk.dc_workspace_request(db, encode(dict(op="chats.update", id=chat, field="model", value="saved"))))
            data(sdk.dc_workspace_request(db, encode(dict(op="permissions.set", chat=chat, mode=chat))))
    finally:
        sdk.dc_close(db)
        sdk.dc_identity_close(catalog)
    return root, work, modes, call


def exercise(base, peer, running_owner=running_owner):
    root, work, modes, call = prepare_chats(base, peer)
    saved = "--chat-permissions"
    forced = "--terminal-approval"
    for invalid in [(saved, "start", "local", "wire", "id", "body", "proj"),
                    (saved, forced, "followup", "agent", "id", "x", "ask"),
                    (saved, "--ptc-only", "followup", "agent", "id", "x", "ask"),
                    (saved, "followup", "agent", "id", "x", "none")]:
        call(*invalid, code=64)
    invoke(root, saved, "followup", "agent", "id", "body", code=64)

    def wait(task, needs_prompt):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            row = call("status", task)["data"]
            state = row["state"]
            if state not in ("queued", "running", "waiting_credential"):
                assert state == ("waiting_approval" if needs_prompt else "completed"), row
                return
            time.sleep(.05)
        raise AssertionError(row)

    tasks = {}
    with running_owner(base, root):
        for chat in modes:
            assert call("permissions", chat)["mode"] == chat
            task = call(saved, "followup", chat, "read-" + chat, "read source.txt")["data"]["id"]
            wait(task, False)
            for explicit in (False, True):
                token = ("forced-" if explicit else "policy-") + chat
                name = token + ".txt"
                cmd = [forced if explicit else saved, "followup", chat, token, "write " + name, "ask"]
                task = call(*cmd)["data"]["id"]
                # Linux 下普通 shell 命令在帮我批准档仍保守逐次复核（与既有
                # desktop_permission_modes 断言一致）；macOS 和完全访问自动写入，
                # 显式 --terminal-approval 在完全访问也会强制复核。
                agent_reviews = sys.platform.startswith("linux")
                needs_prompt = explicit or chat == "request" or (chat == "agent" and agent_reviews)
                tasks[token] = (task, "failed" if needs_prompt else "completed")
                wait(task, needs_prompt)
                if needs_prompt:
                    assert not (work / name).exists()
                    reject(root, task, name)
                    assert not (work / name).exists()
                else:
                    assert (work / name).read_text() == "test-owned"
                assert call(*cmd)["data"]["id"] == task
                cmd[0] = saved if explicit else forced
                assert not call(*cmd, code=1)["ok"]
                assert call("permissions", chat)["mode"] == chat
                print("PASS", chat, token, "denied" if needs_prompt else "written without review", flush=True)
    count = len(peer.calls)
    with running_owner(base, root):
        for key, (task, expected) in tasks.items():
            result = call("request", key)["data"]
            assert result["id"] == task and result["state"] == expected
            if expected == "failed":
                assert result["diagnostic"]["status"] == "denied"
        assert len(peer.calls) == count
    expected_files = {"source.txt", "policy-full-access.txt"}
    if not sys.platform.startswith("linux"):
        expected_files.add("policy-agent.txt")
    assert {p.name for p in work.iterdir()} == expected_files
    print("PASS restart, persisted policy and request fingerprint, no extra effects or prompts")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dl-perm-") as tmp:
        with http.server.HTTPServer(("127.0.0.1", 0), Peer) as peer:
            peer.calls = []
            threading.Thread(target=peer.serve_forever, daemon=True).start()
            try:
                exercise(Path(tmp).resolve(), peer)
            finally:
                peer.shutdown()
