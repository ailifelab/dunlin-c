"""同一套命令走独立合成夹具、隔离 Secret Service 或免密本机回环。"""
import contextlib
import http.server
import json
import os
from pathlib import Path
import pty
import re
import select
import subprocess
import sys
import tempfile
import termios
import threading
import time

from cli_desktop_controls import cli, sdk, encode, data, invoke


class Local(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append((request.get("model"), self.headers.get("Authorization") == self.server.expected))
        msg = dict(role="assistant", content="ok")
        status = self.server.status
        if status != 200:
            answer = encode(dict(error=dict(message="untrusted-text-not-for-terminal")))
        elif request.get("stream"):
            choice = dict(index=0, delta=msg, finish_reason="stop")
            answer = b"data: " + encode(dict(choices=[choice])) + b"\n\ndata: [DONE]\n\n"
        else:
            answer = encode(dict(choices=[dict(index=0, message=msg, finish_reason="stop")]))
        self.send_response(status)
        self.send_header("Content-Type", "text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(answer)))
        self.end_headers()
        self.wfile.write(answer)


def key(n):
    return "synthetic-private-%d" % n


def safe(raw):
    for text in (b"synthetic-private-", b"credentialID", b"credentialRevision", b"untrusted-text-not-for-terminal"):
        assert text not in raw, "private text in output"


def terminal(root, revision, args, secret, expected=0, fault="", change=None):
    cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", "--revision", str(revision), *args]
    master, slave = pty.openpty()
    old = termios.tcgetattr(slave)
    try:
        with subprocess.Popen(cmd, stdin=slave, stdout=subprocess.PIPE, stderr=slave, cwd=root.parent,
                              env=dict(os.environ, DUNLIN_TEST_VAULT_FAULT=fault)) as p:
            try:
                screen = b""
                while b"hidden, Enter to save" not in screen:
                    if not select.select([master], [], [], 5)[0]:
                        raise AssertionError(("no prompt", p.poll(), len(screen)))
                    screen += os.read(master, 4096)
                assert b"127.0.0.1" in screen and not termios.tcgetattr(slave)[3] & termios.ECHO
                if change:
                    change()
                os.write(master, secret.encode() + b"\n")
                response = p.communicate(timeout=12)[0]
                while select.select([master], [], [], 0)[0]:
                    screen += os.read(master, 4096)
                safe(screen + response)
                assert termios.tcgetattr(slave) == old, "terminal wasn't restored"
                assert p.returncode == expected, (args[0], fault, p.returncode, response[:200])
                return json.loads(response)
            finally:
                if p.poll() is None:
                    p.terminate()
    finally:
        os.close(master)
        os.close(slave)


def delete_trial_key(root, revision, url, confirm):
    # 只核销本临时根、本次回环服务和新建的合成条目。不能用于任意现存身份。
    assert root.name == "profiles" and root.parent.name.startswith(("dl-key-", "dl-bridge-"))
    current = data(sdk.dc_read_view(os.fsencode(root), encode(dict(op="config.list"))))
    assert current["revision"] == revision and len(current["providers"]) == 1
    item = current["providers"][0]
    assert item["id"] == "p" and item["endpoint"] == url and url.startswith("http://127.0.0.1:")
    assert re.fullmatch(r"ck[a-f0-9]{32}", item["credentialID"])
    assert all(m["credentialID"] == item["credentialID"] and m["providerID"] == "p" for m in current["models"])
    cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", "--revision", str(revision),
           "provider-key-delete", "p"]
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(cmd, stdin=slave, stdout=subprocess.PIPE, stderr=slave, cwd=root.parent) as p:
            try:
                screen = b""
                while b"[y/N]" not in screen:
                    assert select.select([master], [], [], 6)[0], (p.poll(), len(screen))
                    screen += os.read(master, 4096)
                assert b"Delete the saved API key" in screen and url.encode() in screen
                os.write(master, b"yes\n" if confirm else b"no\n")
                stdout = p.communicate(timeout=15)[0]
                safe(screen + stdout)
                assert p.returncode == (0 if confirm else 1), stdout[:220]
                assert json.loads(stdout).get("deleted", False) is confirm
            finally:
                if p.poll() is None:
                    p.terminate()
    finally:
        os.close(master)
        os.close(slave)


@contextlib.contextmanager
def owner(root):
    # 隔离的 Secret Service 总线必须传给新进程，才能验证重启后实际读回。
    with subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "local", "owner"], cwd=root.parent,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as p:
        try:
            assert select.select([p.stdout], [], [], 10)[0]
            assert p.stdout.readline().strip() == b"Desktop Command owner ready.", p.poll()
            yield
        finally:
            if p.poll() is None:
                p.terminate()
            p.wait(timeout=10)
            safe(p.stdout.read() + p.stderr.read())


def exercise(base, server, mode, owner=owner):
    root = base / "profiles"
    root.mkdir(mode=0o700)
    slots = base / "slots"
    slots.mkdir(mode=0o700)
    os.environ.update(HOME=str(base), CFFIXED_USER_HOME=str(base), XDG_CONFIG_HOME=str(base), XDG_DATA_HOME=str(base),
                      NO_PROXY="127.0.0.1", no_proxy="127.0.0.1", DUNLIN_TEST_VAULT_ROOT=str(base))

    def call(*args, **kwargs):
        j = invoke(root, "--json", "--identity", "local", *args, **kwargs)
        safe(encode(j))
        return j

    def conf(rev, *args, **kw):
        return call("--revision", str(rev), *args, **kw)

    def current():
        return data(sdk.dc_read_view(os.fsencode(root), encode(dict(op="config.list"))))

    call("identity-init")
    url = "http://127.0.0.1:%d/v1" % server.server_port
    create = ["provider-connect", "p", "本机合成", "chat", url]
    conf(0, *create, code=64, stdin=key(1).encode())
    conf(0, "--stdin", *create, code=64, stdin=key(1).encode())
    assert current()["revision"] == 0
    terminal(root, 0, create, "", 1)
    terminal(root, 0, create, "\x03", 1)
    assert current()["revision"] == 0 and not server.calls
    print("PASS restricted secret channel, cancellation, restored terminal")
    if mode == "none":
        conf(0, "provider-add", *create[1:])
    else:
        receipt = terminal(root, 0, create, key(1))
        assert receipt == dict(identity="local", id="p", stored=True, revision=1)
        assert current()["providers"][0]["credentialRevision"] == 1
    conf(1, "model-add", "p", "m", "wire", "模型", "256")
    saved = current()
    model = saved["models"][0]
    assert conf(2, "provider-check", "p")["credential"] == ("not_required" if mode == "none" else "available")
    conf(2, "provider-rename", "p", "新名字")
    conf(3, "model-edit", "m", "name", "改名")
    conf(4, "provider-test", "p", code=64)
    conf(4, "provider-usage", "p", code=1)
    conf(3, "provider-check", "p", code=69)
    assert not server.calls
    assert current()["models"][0] == dict(model, name="改名")
    server.expected = None if mode == "none" else "Bearer " + key(1)

    def success(rev):
        server.status = 200
        before = len(server.calls)
        assert conf(rev, "provider-test", "p", "wire")["status"] == "passed"
        assert server.calls[before:] == [("wire", True)], server.calls[before:]
    success(4)
    unchanged = current()
    for error in (401, 403, 402, 429):
        server.status = error
        response = conf(4, "provider-test", "p", "wire", code=1)
        assert str(error) in response["text"], response
        assert all(ok for _, ok in server.calls)
        now = current()
        assert all(unchanged[k] == now[k] for k in ("providers", "models", "revision"))
    success(4)
    print("PASS rename, local probe, generated HTTP 401/403/402/429 and recovery with the same configuration")
    rev = 4
    change_key = ["provider-key", "p"]
    if mode != "none":
        def change():
            conf(4, "model-edit", "m", "name", "再次改名")
        terminal(root, 4, change_key, key(2), 69, change=change)
        rev = 5
        original = current()
        success(rev)
        if mode == "fixture":
            for point in ("locked", "save", "readback", "rejected"):
                terminal(root, rev, change_key, key(2), 1, point)
                assert len(list(slots.iterdir())) == 1
                assert current()["models"] == original["models"]
                success(rev)
            print("PASS writer changed, locked vault, failed save, lost readback, rejected configuration, old slot still usable")
        changed = terminal(root, rev, change_key, key(2), fault="lost-ack" if mode == "fixture" else "")
        assert not changed.get("previousKeyRetained"), changed
        if mode == "fixture":
            assert len(list(slots.iterdir())) == 1, "retired slot not collected"
        rev += 1
        new = current()
        assert new["models"][0]["credentialRevision"] == 2 and new["providers"][0]["credentialRevision"] == 2
        assert new["models"][0]["credentialID"] == new["providers"][0]["credentialID"]
        assert new["models"][0]["credentialID"] != model["credentialID"]
        server.expected = "Bearer " + key(2)
        success(rev)
        if mode == "fixture":
            terminal(root, rev, change_key, key(3), 1, "uncertain")
            rev += 1
            assert current()["revision"] == rev
            server.expected = "Bearer " + key(3)
            success(rev)
            print("PASS lost commit acknowledgement and missing follow-up read never remove the current slot")
    for i in range(2):
        with owner(root):
            if mode == "none":
                # 明确免鉴权的配置只读，不能沿用旧版本或挤占在线写者。
                conf(rev - 1, "provider-check", "p", code=69)
                assert conf(rev, "provider-check", "p") == dict(
                    identity="local", id="p", revision=rev, credential="not_required")
                conf(rev, "provider-rename", "p", "不可抢占", code=69)
            else:
                conf(rev, "provider-check", "p", code=69)
            task = call("start", "p", "wire", "separate%d" % i, "hello")["data"]["id"]
            start = time.monotonic()
            while True:
                state = call("status", task)["data"]["state"]
                if state == "completed":
                    break
                assert state in ("queued", "running", "waiting_credential") and time.monotonic() - start < 16, state
                time.sleep(.04)
    assert all(ok for _, ok in server.calls)
    for file in root.rglob("*"):
        if file.is_file():
            assert b"synthetic-private-" not in file.read_bytes()
    print("PASS independent owner restarts use saved route, no plaintext in desktop data; mode", mode)
    if mode != "none":
        delete_trial_key(root, rev, url, False)
        success(rev)
        delete_trial_key(root, rev, url, True)
        count = len(server.calls)
        conf(rev, "provider-check", "p", code=1)
        conf(rev, "provider-test", "p", "wire", code=1)
        assert len(server.calls) == count
        print("PASS declined deletion kept current key, explicit deletion verified by owner and local readback")


if __name__ == "__main__":
    mode = sys.argv[3] if len(sys.argv) == 4 else "none"
    if mode == "fixture":
        assert Path(cli).name == "dunlin-vault-fixture"
    elif mode == "secret":
        assert sys.platform.startswith("linux") and os.environ.get("DBUS_SESSION_BUS_ADDRESS")
        assert os.environ["Q21_ISOLATED_KEYRING"] == os.environ["DBUS_SESSION_BUS_ADDRESS"]
        assert Path(os.environ["HOME"]).resolve().parent == Path("/tmp")
    else:
        assert mode == "none"
    with tempfile.TemporaryDirectory(prefix="dl-key-") as temp, http.server.HTTPServer(("127.0.0.1", 0), Local) as local:
        local.calls, local.status = [], 200
        threading.Thread(target=local.serve_forever, daemon=True).start()
        try:
            exercise(Path(temp).resolve(), local, mode)
        finally:
            local.shutdown()
