"""在独立身份中检查技能、MCP 和无模型审批的交互管理。参数顺序为 CLI SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import pty
import select
import ssl
import subprocess
import sys
import tempfile
import termios
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import cli, sdk, data, take, encode
from desktop_fixture_sqlite import isolated_sqlite
from desktop_manifest_digest import file_manifest

for name, args in (
        ("dc_messages", [C.c_void_p, C.c_char_p]),
        ("dc_run", [C.c_void_p, C.c_char_p, C.c_char_p, C.c_char_p, C.c_void_p]),
        ("dc_catalog_call", [C.c_void_p, C.c_char_p, C.c_void_p])):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, C.c_void_p

private = [b"PRIVATE_", b"private-route", b"example.invalid", b"127.0.0.1", b"UNTRUSTED_",
           b"inputSchema", b"outputSchema", b"credentialID", b"localPath", b"SKILL_BODY",
           b"synthetic-bearer-", b"Authorization:", b"\x1b["]
zero = "0" * 64


def digest(value):
    return hashlib.sha256(value).hexdigest()


def clean(text):
    for marker in private:
        assert marker not in text, "private material in CLI response or terminal"


@contextmanager
def owner(root):
    catalog = sdk.dc_identity_open(os.fsencode(root))
    store = sdk.dc_open(os.fsencode(root))
    assert catalog and store
    try:
        yield store, catalog
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def request(store, op, **args):
    return data(sdk.dc_workspace_request(store, encode(dict(op=op, **args))))


def command(root, *args, **kwargs):
    identity = kwargs.pop("identity", "local")
    rev = kwargs.pop("rev", None)
    want = kwargs.pop("code", 0)
    body = kwargs.pop("body", None)
    reply = kwargs.pop("answer", None)
    replace = kwargs.pop("replace", None)
    secret = kwargs.pop("secret", None)
    change = kwargs.pop("change", None)
    fault = kwargs.pop("fault", "")
    assert not kwargs
    cmd = [cli, "--json", "--desktop-data", str(root)]
    if identity is not None:
        cmd += ["--identity", identity]
    if rev is not None:
        cmd += ["--revision", str(rev)]
    if body is not None:
        cmd += ["--stdin"]
    cmd.extend(map(str, args))
    env = dict(os.environ, DUNLIN_TOOLS_FAULT=fault)
    if reply is None and secret is None:
        p = subprocess.run(cmd, cwd=root.parent, env=env, input=body or b"yes\n",
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=25)
        out, terminal = p.stdout, p.stderr
        assert not terminal, (args[0], p.returncode, len(terminal))
    else:
        # 只回应明确的管理动作，绝不进入模型任务或工具审批通道。
        assert body is None and (secret is None or reply is None)
        marker = b"[y/N]" if secret is None else b"hidden, Enter to save"
        answer = (reply if secret is None else secret).encode() + b"\n"
        terminal = b""
        master, slave = pty.openpty()
        old = termios.tcgetattr(slave)
        try:
            with subprocess.Popen(cmd, cwd=root.parent, env=env, stdin=slave,
                                  stdout=subprocess.PIPE, stderr=slave) as p:
                try:
                    deadline = time.monotonic() + 18
                    while marker not in terminal:
                        if p.poll() is not None:
                            result = p.stdout.read(512)
                            clean(result)
                            raise AssertionError((args[0], "missing confirmation", p.returncode, result))
                        assert time.monotonic() < deadline, (args[0], "terminal timeout")
                        if select.select([master], [], [], 0.2)[0]:
                            terminal += os.read(master, 16384)
                    clean(terminal)
                    assert ("Identity " + identity + ", " + args[0]).encode() in terminal
                    if args[0] == "skill-draft-propose":
                        assert b"Send the selected user text and final answer" in terminal
                    if secret is not None:
                        assert not (termios.tcgetattr(slave)[3] & termios.ECHO)
                    if change:
                        change()
                    os.write(master, answer)
                    if replace is not None:
                        assert args[0] == "skill-draft-propose"
                        while terminal.count(marker) < 2:
                            if p.poll() is not None:
                                result = p.stdout.read(512)
                                clean(result)
                                raise AssertionError(("missing proposal review", p.returncode, result))
                            assert time.monotonic() < deadline
                            if select.select([master], [], [], 0.2)[0]:
                                terminal += os.read(master, 16384)
                        clean(terminal)
                        assert b"Replace this private draft" in terminal and b"No installation" in terminal
                        os.write(master, replace.encode() + b"\n")
                    out = p.communicate(timeout=25)[0]
                    while select.select([master], [], [], 0)[0]:
                        terminal += os.read(master, 16384)
                    assert old == termios.tcgetattr(slave), "terminal was not restored"
                    assert terminal.count(marker) == (2 if replace is not None else 1)
                finally:
                    if p.poll() is None:
                        p.kill()
                        p.wait()
        finally:
            os.close(master)
            os.close(slave)
    clean(out + terminal)
    assert p.returncode == want, (args[0], p.returncode, want, out[:270])
    assert len(out.splitlines()) == 1
    obj = json.loads(out)
    assert isinstance(obj, dict)
    if want:
        assert obj["status"] == "error" and isinstance(obj["text"], str), args[0]
    else:
        assert obj["identity"] == identity
    return obj


def confirm(root, *args, **kw):
    return command(root, *args, answer="yes", **kw)


def base_case(folder):
    root = folder / "profiles"
    root.mkdir(mode=0o700)
    command(root, "identity-init")
    return root


def basic(folder):
    root = base_case(folder)
    help_text = subprocess.check_output([cli, "--json", "help"], cwd=folder)
    assert b"skill-list" in help_text and b"mcp-enable" in help_text
    assert command(root, "skill-list") == dict(identity="local", scope="global", scopeID="", skills=[])
    assert command(root, "mcp-list") == dict(identity="local", servers=[], revision=1)
    for name in ("mcp-list", "skill-list"):
        command(root, name, identity=None, code=64)
        command(root, name, rev=1, code=64)
        command(root, name, identity="other", code=69)
        command(root, name, body=b"PRIVATE_bytes", code=64)
        command(root, "--permissions", "request", name, code=64)
    for args in (("skill-run", "PRIVATE_argv"), ("skill-list", "other"), ("skill-show",),
                 ("skill-select", "chat", "q"), ("skill-import", "."), ("mcp-call", "PRIVATE_argv"),
                 ("mcp-tools",), ("mcp-list", "extra"), ("mcp-remove", "name"),
                 ("mcp-key", "tools", "PRIVATE_argv"), ("mcp-save", "PRIVATE_op")):
        command(root, *args, code=64)
    with owner(root):
        assert not command(root, "skill-list")["skills"]
        assert not command(root, "mcp-list")["servers"]
        confirm(root, "mcp-add", "test", "http", "https://example.invalid/mcp", "none", rev=1, code=69)
    assert not command(root, "mcp-list")["servers"]
    print("PASS help, fixed arguments, identity and option isolation, concurrent readers and single writer")


def local_skill(folder, name):
    skill = folder / name
    skill.mkdir(mode=0o700)
    (skill / "SKILL.md").write_text(
        "---\nname: " + name + "\nversion: 1.0.0\ndescription: PRIVATE_description\n---\nSKILL_BODY\n",
        encoding="utf-8")
    (skill / "PRIVATE_resource.txt").write_text("PRIVATE_material\n")
    return skill


def skills(folder):
    root = base_case(folder)
    work = folder / "work"
    work.mkdir(mode=0o700)
    with owner(root) as (store, _):
        request(store, "projects.create", id="p", name="Example", path=str(work),
                model="", instructions="", policy="ask", context=[])
        assert sdk.dc_add_chat(store, b"q", b"Example", os.fsencode(work))
    skill = local_skill(folder, "one")
    second = local_skill(folder, "two")
    command(root, "skill-import", skill, code=64)
    command(root, "skill-import", skill, answer="n", code=1)
    assert not command(root, "skill-list")["skills"]
    (skill / "link").symlink_to(second)
    confirm(root, "skill-import", skill, code=1)
    (skill / "link").unlink()
    manifest = skill / "SKILL.md"
    original = manifest.read_text()
    confirm(root, "skill-import", skill, change=lambda: manifest.write_text(original.replace("one", "new")), code=69)
    assert not command(root, "skill-list")["skills"]
    manifest.write_text(original)
    added = confirm(root, "skill-import", skill)
    assert added["source"] == "local:" + digest(os.fsencode(skill.resolve()))
    assert added["digest"] == file_manifest(skill)[1] and not added["skill"]["enabled"]
    ref = (added["source"], "one")
    moved = folder / "moved"
    skill.rename(moved)
    skill.symlink_to(second)
    command(root, "skill-update", *ref, code=1)
    assert len(command(root, "skill-list")["skills"]) == 1
    skill.unlink()
    moved.rename(skill)
    detail = command(root, "skill-show", *ref)["skill"]
    assert detail["version"] == "1.0.0" and detail["versions"] == [
        dict(version="1.0.0", digest=added["digest"], resourceCount=2, local=True,
             quarantined=False, bodyBytes=(skill / "SKILL.md").stat().st_size)]
    command(root, "skill-remove", *ref, "1.0.0", added["digest"], code=64)
    assert confirm(root, "skill-import", skill) == added
    command(root, "skill-enable", *ref, "1.0.0", code=64)
    command(root, "skill-enable", *ref, "1.0.0", answer="no", code=1)
    command(root, "skill-enable", *ref, "9", code=1)
    assert confirm(root, "skill-enable", *ref, "1.0.0")["skill"]["enabled"]
    assert command(root, "skill-show", *ref, "project", "p")["skill"]["origin"] == "global"
    confirm(root, "skill-disable", *ref, "project", "p")
    assert not command(root, "skill-show", *ref, "chat", "q")["skill"]["enabled"]
    confirm(root, "skill-enable", *ref, "1.0.0", "chat", "q")
    (skill / "PRIVATE_resource.txt").write_text("changed\n")
    confirm(root, "skill-update", *ref, code=1)
    manifest.write_text(manifest.read_text().replace("1.0.0", "2.0.0"))
    new = confirm(root, "skill-update", *ref)
    assert new["version"] == "2.0.0" and new["skill"]["version"] == "1.0.0"
    assert new["digest"] == file_manifest(skill)[1]
    version = confirm(root, "skill-version", *ref, "2.0.0", "project", "p")["skill"]
    assert version["version"] == "2.0.0" and not version["enabled"] and version["scopeMode"] == "disable"
    version = confirm(root, "skill-version", *ref, "2.0.0")["skill"]
    assert version["version"] == "2.0.0" and version["enabled"]
    assert confirm(root, "skill-version", *ref, "1.0.0")["skill"]["enabled"]
    other = confirm(root, "skill-import", second)
    pair = (other["source"], other["package"])
    command(root, "skill-select", "project", "p", *ref, "2.0.0", *pair, "absent", code=1)
    assert not command(root, "skill-show", *ref, "project", "p")["skill"]["enabled"]
    applied = confirm(root, "skill-select", "project", "p", *ref, "2.0.0", *pair, "1.0.0")
    assert all(r["enabled"] and r["origin"] == "project" for r in applied["skills"])
    assert command(root, "skill-show", *ref, "chat", "q")["skill"]["version"] == "1.0.0"
    inherited = confirm(root, "skill-inherit", *ref, "chat", "q")["skill"]
    assert inherited["version"] == "2.0.0" and inherited["scopeMode"] == "inherit"
    previous = command(root, "skill-show", *ref)
    manifest.write_text(manifest.read_text().replace("name: one", "name: renamed"))
    renamed = confirm(root, "skill-update", *ref)
    assert renamed["package"] == "renamed" and renamed["previousPackage"] == "one"
    assert not renamed["skill"]["enabled"] and command(root, "skill-show", *ref) == previous
    with owner(root) as (store, _):
        rows = request(store, "skills.list", scope="chat", scopeID="q")
        assert rows[0]["selected"]["digest"] == inherited["digest"] and rows[0]["origin"] == "project"
        assert rows[0]["selected"]["body"].endswith("SKILL_BODY\n")
        assert command(root, "skill-show", *ref)["skill"]["versionCount"] == 2
        confirm(root, "skill-disable", *ref, code=69)
    # Python 的 SQLite 关闭最后一个连接会删掉宿主保留的 WAL 文件。
    # 由宿主持有原连接，在独立进程注入隔离状态，再冷读 CLI 与 SDK 的同一结果。
    with owner(root) as (store, _):
        with closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
            db.execute("UPDATE skill_versions SET quarantined=1 WHERE package=? AND version=?", ("one", "1.0.0"))
            db.commit()
        quarantined = request(store, "skills.list", scope="global", scopeID="")[0]
        assert quarantined["blocked"] and not quarantined["enabled"]
    blocked = command(root, "skill-show", *ref)["skill"]
    assert blocked["blocked"] and not blocked["enabled"]
    command(root, "skill-enable", *ref, "1.0.0", code=1)
    command(root, "skill-version", *ref, "1.0.0", code=1)
    print("PASS immutable local import, links, versions, G/P/C pins, multi-select, inheritance, quarantine and SDK readback")


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        host = self.server
        host.requests.append(self.path)
        payload = host.archives.get(self.path)
        if payload is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        host = self.server
        method = body.get("method")
        host.received.append((self.path, method, self.headers.get("Authorization") is not None))
        if host.reject or (host.expected and self.headers.get("Authorization") != host.expected):
            self.send_error(401, "UNTRUSTED_denied")
            return
        if method == "notifications/initialized":
            self.send_response(202)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if method is None:
            host.models.append(body)
            message = dict(role="assistant", content=host.answer)
            finish = "stop"
            if host.action and body["messages"][-1]["role"] == "user":
                name, arguments = host.action
                fn = dict(name=name, arguments=json.dumps(arguments))
                message = dict(role="assistant", content=None, tool_calls=[
                    dict(id="owned-request", type="function", function=fn)])
                finish = "tool_calls"
            response = dict(choices=[dict(index=0, message=message, finish_reason=finish)])
        elif method == "initialize":
            result = dict(protocolVersion="2025-11-25", capabilities=dict(tools={}, resources={}),
                          serverInfo=dict(name="UNTRUSTED_server", version="1"))
        elif method == "tools/list":
            result = dict(tools=[dict(name=s, description="UNTRUSTED_description",
                                      inputSchema=dict(type="object", title="UNTRUSTED_schema"))
                                 for s in host.tool_names])
        else:
            self.send_error(405)
            return
        if method:
            response = dict(jsonrpc="2.0", id=body["id"], result=result)
        payload = encode(response)
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


@contextmanager
def loopback(tls_folder=None):
    with http.server.HTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.received, peer.models = [], []
        peer.answer = "PRIVATE_answer"
        peer.action = None
        peer.tool_names = ("read", "save")
        peer.url = "http://127.0.0.1:%d" % peer.server_port
        peer.archives, peer.requests = {}, []
        if tls_folder:
            # 证书只签给本次回环服务。客户端照常核对信任链和主机名。
            key, cert, conf = (tls_folder / item for item in ("loop.key", "loop.crt", "loop.cnf"))
            conf.write_text("[req]\nprompt=no\ndistinguished_name=subject\nx509_extensions=ext\n"
                            "[subject]\nCN=localhost\n[ext]\nsubjectAltName=IP:127.0.0.1\n"
                            "basicConstraints=critical,CA:TRUE\n")
            subprocess.run(["openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes",
                            "-days", "1", "-config", str(conf), "-keyout", str(key), "-out", str(cert)],
                           cwd=tls_folder, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=25)
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(str(cert), str(key))
            peer.socket = context.wrap_socket(peer.socket, server_side=True)
            peer.url = "https://127.0.0.1:%d" % peer.server_port
            os.environ["SSL_CERT_FILE"] = str(cert)
        peer.reject = False
        peer.expected = None
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            yield peer
        finally:
            peer.shutdown()
            thread.join(timeout=5)
            assert not thread.is_alive()


def interrupted_turn(root, endpoint):
    # 独立子进程只运行到真实输入提交。异常退出后应由宿主按检查点阻止更改。
    event = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)

    class Hooks(C.Structure):
        _fields_ = [("user", C.c_void_p), ("event", event), ("approve", C.c_void_p), ("cancel", C.c_void_p)]

    @event
    def interrupt(_, topic, payload):
        if topic == b"chat.commit":
            os._exit(73)

    with owner(root) as (store, _):
        config = encode(dict(base_url=endpoint, model="owned", protocol="chat", stream=False, desktop_tools="noTools"))
        sdk.dc_run(store, b"busy", config, b"test crash", C.byref(Hooks(None, interrupt, None, None)))
        raise AssertionError("no commit")


def mcp(folder):
    root = base_case(folder)
    with loopback() as peer:
        url = peer.url + "/private-route"
        adding = ("mcp-add", "demo", "http", url, "none")
        for endpoint, mode in [(url, "bearer"), ("http://example.invalid/mcp", "none"),
                               (url + "?token=PRIVATE_test", "none"), ("https://a@a.test", "bearer"),
                               (url + "#value", "none"), (url, "unknown")]:
            command(root, "mcp-add", "demo", "http", endpoint, mode, rev=1, code=64)
        command(root, *adding, rev=1, code=64)
        command(root, *adding, rev=1, code=1, answer="no")
        command(root, *adding, rev=2, code=69)
        assert not peer.received
        saved = confirm(root, *adding, rev=1)
        assert saved == command(root, "mcp-list")
        row, = saved["servers"]
        assert row["serverName"] == "demo" and not row["enabled"] and "allowedTools" not in row
        assert row["toolCallTimeoutMs"] == 15000 and row["toolResultBytes"] == 16384
        assert row == command(root, "mcp-show", "demo")["server"]
        command(root, *adding, rev=2, code=1)
        command(root, "mcp-enable", "demo", rev=1, code=69)
        assert not confirm(root, "mcp-tools", rev=2)["tools"]
        command(root, "mcp-limits", "demo", 99, 4096, rev=2, code=64)
        command(root, "mcp-limits", "demo", 200, 4096, 2048, 512, 256, rev=2, code=64)
        command(root, "mcp-allow", "demo", "only", "read", "read", rev=2, code=64)
        command(root, "mcp-allow", "demo", "none", "extra", rev=2, code=64)
        confirm(root, "mcp-limits", "demo", 12000, 32768, 65536, 131072, 8192, rev=2)
        confirm(root, "mcp-allow", "demo", "only", "read", rev=3)
        live = confirm(root, "mcp-enable", "demo", rev=4)
        assert live["revision"] == 5 and live["servers"][0]["enabled"] and not peer.received
        command(root, "mcp-tools", rev=5, code=64)
        command(root, "mcp-tools", answer="n", rev=5, code=1)
        command(root, "mcp-tools", rev=4, code=69)
        assert not peer.received
        result = confirm(root, "mcp-tools", rev=5)
        expected = [("/private-route", name, False) for name in
                    ("initialize", "notifications/initialized", "tools/list")]
        assert peer.received == expected
        assert result["ready"] and result["servers"] == live["servers"]
        assert result["tools"][0] == dict(serverName="demo", name="read", alias="mcp__demo__read")
        assert [x["resourceOperation"] for x in result["tools"][1:]] == ["list", "templates", "read"]
        confirm(root, "mcp-allow", "demo", "only", "absent", rev=5)
        missing = confirm(root, "mcp-tools", rev=6, code=1)
        assert "unavailable tools" in missing["text"]
        diagnosis = confirm(root, "mcp-status", rev=6)
        assert not diagnosis["ready"] and "tools" not in diagnosis
        assert diagnosis["error"] == "mcp_selected_tool_missing"
        assert [x["name"] for x in diagnosis["candidates"]] == ["read", "save"]
        empty = confirm(root, "mcp-allow", "demo", "none", rev=6)
        assert empty["servers"][0]["allowedTools"] == []
        assert all("resourceOperation" in r for r in confirm(root, "mcp-tools", rev=7)["tools"])
        clear = confirm(root, "mcp-allow", "demo", "all", rev=7)
        assert "allowedTools" not in clear["servers"][0]
        assert len(confirm(root, "mcp-status", rev=8)["tools"]) == 5
        peer.reject = True
        denied = confirm(root, "mcp-tools", rev=8, code=1)
        assert "authentication" in denied["text"] and peer.received == expected * 5 + expected[:1]
        assert not peer.models
        confirm(root, "mcp-disable", "demo", rev=8)
        second = ("mcp-add", "other", "http", "https://example.invalid/new", "bearer")
        confirm(root, *second, rev=9)
        with owner(root) as (store, _):
            stored = request(store, "mcp.list")
            first, other = stored["servers"]
            assert first["url"] == url and first["toolCallTimeoutMs"] == 12000
            assert first["messageBytes"] == 65536 and first["catalogBytes"] == 131072
            assert first["toolResultBytes"] == 32768 and first["exposedBytes"] == 8192
            assert other["authentication"] == "bearer" and not other["enabled"]
            assert command(root, "mcp-list")["revision"] == 10
            confirm(root, "mcp-remove", "other", rev=10, code=69)
        # 终端确认前未拿写租约。另一写者提交后，原命令须拒绝旧版本。
        def competing_save():
            with owner(root) as (store, _):
                update = request(store, "mcp.list")
                update["servers"][1]["toolCallTimeoutMs"] = 555
                assert request(store, "mcp.save", **update)["revision"] == 11

        confirm(root, "mcp-remove", "demo", rev=10, change=competing_save, code=69)
        changed = confirm(root, "mcp-update", "demo", "http", url + "-next", "none", rev=11)
        assert not changed["servers"][0]["enabled"] and changed["servers"][1]["toolCallTimeoutMs"] == 555
        with owner(root) as (store, _):
            current = request(store, "mcp.list")
            assert current["servers"][0] == dict(first, url=url + "-next")
            assert current["servers"][1] == dict(other, toolCallTimeoutMs=555)
            assert sdk.dc_add_chat(store, b"busy", b"busy", b"")
        child = subprocess.run([sys.executable, "-IB", str(Path(__file__).resolve()), cli,
                                str(Path(sys.argv[2]).resolve()), "--crash", str(root), peer.url + "/v1"],
                               cwd=folder, timeout=15)
        assert child.returncode == 73
        assert command(root, "session", "busy")["session"]["active"]
        blocked = confirm(root, "mcp-remove", "demo", rev=12, code=1)
        assert "unfinished turn" in blocked["text"]
        assert command(root, "mcp-list") == changed
        with owner(root) as (store, _):
            pending = request(store, "recovery.inspect", chat="busy")
            assert pending["active"]
            ended = request(store, "recovery.abandon", chat="busy", stateHash=pending["stateHash"])
            assert not ended["active"]
        confirm(root, "mcp-remove", "demo", rev=12)
        assert confirm(root, "mcp-remove", "other", rev=13)["servers"] == []
        assert peer.received == expected * 5 + expected[:1]
    print("PASS MCP HTTP discovery, resource aliases, result limits, explicit empty selection, 401, pending turn and stale writes")

def stdio(folder):
    root = base_case(folder)
    trace = folder / "calls"
    server = folder / "owned-mcp"
    server.write_text("#!" + str(Path(sys.executable).resolve()) + "\n" + """
import json, os, sys
assert sys.argv[1:] == ['--local']
assert not os.environ.get('HOME')
assert os.environ.get('ELECTRON_RUN_AS_NODE') == '1'
for raw in sys.stdin:
    q = json.loads(raw)
    method = q['method']
    with open('calls','a') as out:
        print(method, file=out)
    if method == 'notifications/initialized':
        continue
    if method == 'initialize':
        result = dict(protocolVersion='2025-11-25',capabilities=dict(tools={}),serverInfo=dict(name='owned',version='1'))
    elif method == 'tools/list':
        result = dict(tools=[dict(name='local_check',inputSchema=dict(type='object'),description='UNTRUSTED_')])
    else:
        raise RuntimeError(method)
    print(json.dumps(dict(jsonrpc='2.0',id=q['id'],result=result)),flush=True)
""")
    server.chmod(0o700)
    add = ("mcp-add", "localpeer", "stdio")
    for bad in [("relative", folder), (server, ".."), ("/bin/sh", folder, "-c", "echo args"),
                (server, folder, "--token=PRIVATE_secret"), (server, folder, "a\nb"),
                (server, folder, "--access-token=PRIVATE_key"), (server, folder, "-cprint(1)")]:
        command(root, *add, *bad, rev=1, code=64)
    server.chmod(0o777)
    command(root, *add, server, folder, rev=1, code=64)
    server.chmod(0o700)
    saved = confirm(root, *add, server, folder, "--local", rev=1)
    old = saved["servers"][0]["configurationHash"]
    command(root, "mcp-enable", "localpeer", rev=2, code=64)
    command(root, "mcp-enable", "localpeer", zero, rev=2, code=64)
    enabled = confirm(root, "mcp-enable", "localpeer", old, rev=2)
    current = enabled["servers"][0]["configurationHash"]
    assert current != old
    command(root, "mcp-tools", old, rev=3, code=64)
    command(root, "mcp-tools", current, rev=3, code=64)
    command(root, "mcp-tools", current, rev=3, answer="no", code=1)
    assert not trace.exists()
    result = confirm(root, "mcp-tools", current, rev=3)
    assert result["tools"] == [dict(name="local_check", alias="mcp__localpeer__local_check", serverName="localpeer")]
    expected = ["initialize", "notifications/initialized", "tools/list"]
    assert trace.read_text().splitlines() == expected
    source = server.read_text()
    confirm(root, "mcp-tools", current, rev=3,
            change=lambda: server.write_text(source.replace("local_check", "local_OTHER")), code=69)
    assert trace.read_text().splitlines() == expected
    server.write_text(source)

    def replace():
        original = server.read_text()
        server.rename(folder / "previous")
        server.write_text(original)
        server.chmod(0o700)

    confirm(root, "mcp-tools", current, rev=3, change=replace, code=69)
    assert trace.read_text().splitlines() == expected
    for key, bad in (("LD_PRELOAD", "PRIVATE_library"), ("PATH", ".:/usr/bin"),
                     ("HOME", ".."), ("ELECTRON_RUN_AS_NODE", "other"), ("LANG", "C\n")):
        command(root, "mcp-env", "localpeer", "set", key, bad, rev=3, code=64)
    saved = confirm(root, "mcp-env", "localpeer", "set", "TMPDIR", folder, rev=3)
    assert not saved["servers"][0]["enabled"]
    with owner(root) as (db, _):
        row, = request(db, "mcp.list")["servers"]
        assert row["env"] == dict(ELECTRON_RUN_AS_NODE="1", TMPDIR=str(folder))
    cleared = confirm(root, "mcp-env", "localpeer", "unset", "TMPDIR", rev=4)
    assert cleared["servers"][0]["configurationHash"] == old
    confirm(root, "mcp-enable", "localpeer", old, rev=5)
    server.rename(folder / "missing")
    confirm(root, "mcp-disable", "localpeer", rev=6)
    confirm(root, "mcp-remove", "localpeer", rev=7)
    assert command(root, "mcp-list")["servers"] == []
    print("PASS saved stdio connector, configuration hash, rejected launch inputs, no ambient HOME or tool calls, replacement blocked")


def keys(folder):
    root = base_case(folder)
    endpoint = "https://example.invalid/private-route"
    confirm(root, "mcp-add", "secure", "http", endpoint, "bearer", rev=1)
    store = ("mcp-key", "secure", endpoint)
    clear = ("mcp-key-clear", "secure", endpoint)
    command(root, *store, rev=2, code=64)
    command(root, *store, "PRIVATE_argv", rev=2, code=64)
    command(root, *store, body=b"PRIVATE_pipe", rev=2, code=64)
    command(root, *store, rev=1, code=69)
    command(root, *clear, rev=2, code=64)
    command(root, *clear, rev=2, answer="n", code=1)
    command(root, "mcp-key", "secure", endpoint + "-changed", rev=2, code=1)
    # 到达凭据库之前就取消。普通 CLI 路径绝不对系统凭据库做成功存取测试。
    for entry in ("", "\x03", "a" * 4097):
        command(root, *store, rev=2, secret=entry, code=1)

    def reroute():
        confirm(root, "mcp-update", "secure", "http", endpoint + "-new", "bearer", rev=2)

    command(root, *store, rev=2, secret="synthetic-bearer-1", change=reroute, code=69)
    with owner(root) as (db, _):
        row, = request(db, "mcp.list")["servers"]
        assert row == dict(serverName="secure", transport="streamable-http", enabled=False,
                           authentication="bearer", url=endpoint + "-new")
    assert b"synthetic-bearer" not in (root / "conversations.sqlite").read_bytes()
    print("PASS key entry only on a real terminal, echo restoration, cancellation, endpoint and revision race rejection")

def catalog(folder):
    from desktop_catalog_bundle_fixture import create_artifact, signed, signer
    root = base_case(folder)
    entry, archive = create_artifact("https://example.invalid/blobs", "owned-book")
    entry["displayName"] = "PRIVATE_display"
    with owner(root) as (db, _):
        def publish(op, **kw):
            return data(sdk.dc_catalog_call(db, encode(dict(op=op, id="owned", **kw)), None))
        publish("catalog.add", title="PRIVATE_source", url="https://example.invalid/index", publicKey=signer.public)
        publish("catalog.verify", envelope=signed(1, [entry]))
        command(root, "skill-catalog", identity="other", code=69)
        live = command(root, "skill-catalog")["sources"]
        command(root, "skill-plan", "owned", "owned-book", "1.0.0", code=69)
    listing = command(root, "skill-catalog")["sources"]
    assert live == listing
    source, = [s for s in listing if s["id"] == "owned"]
    item, = source["entries"]
    version, = item["versions"]
    assert item["packageId"] == "owned-book" and version["digest"] == digest(archive)
    assert source["enabled"] and source["revision"] == 1 and version["installable"] and not version["installed"]
    ref = ("owned", "owned-book", "1.0.0")
    plan = command(root, "skill-plan", *ref)
    assert plan["items"] == [dict(kind="skill", package=ref[1], version=ref[2],
                                  digest=digest(archive), manifestDigest=version["manifestDigest"])]
    command(root, "skill-install", *ref, plan["planDigest"], code=64)
    confirm(root, "skill-install", *ref, zero, code=69)
    install = ("skill-install-file", *ref, digest(archive), "confirm-install")
    command(root, *install, code=64)
    command(root, *install[:-1], body=archive, code=64)
    command(root, *install, body=archive + b"\x00", code=64)
    command(root, *install, body=b"x" * 1048577, code=64)
    command(root, *install, body=archive + b" ", code=69)
    changed = archive.replace(b"owned-book", b"other-book")
    command(root, *install[:-2], digest(changed), "confirm-install", body=changed, code=69)
    assert command(root, "skill-list")["skills"] == []
    saved = command(root, *install, body=archive)
    assert saved["archiveDigest"] == digest(archive) and not saved["skill"]["enabled"]
    assert saved["source"] == "catalog:owned" and saved["package"] == ref[1]
    # 所有包已本地验证。复用路径不下载任何文件。
    source, = [s for s in command(root, "skill-catalog")["sources"] if s["id"] == "owned"]
    assert source["entries"][0]["versions"][0]["installed"]
    reused = confirm(root, "skill-install", *ref, plan["planDigest"])
    assert reused["items"][0]["reused"] and reused["skill"] == saved["skill"]
    assert confirm(root, "skill-enable", saved["source"], *ref[1:])["skill"]["enabled"]
    print("PASS signed catalog, plan pin, offline archive verification and verified reuse without reactivation")

def draft_fixture(folder, root, peer):
    work = folder / "work"
    work.mkdir(mode=0o700)
    with owner(root) as (db, _):
        assert sdk.dc_add_chat(db, b"source", b"PRIVATE_title", os.fsencode(work))
        config = encode(dict(base_url=peer.url + "/v1", model="seed", protocol="chat",
                             stream=False, desktop_tools="noTools", desktop_auth="none"))
        result = take(sdk.dc_run(db, b"source", config, b"PRIVATE_turn_input", None))
        assert result["status"] == "completed" and len(peer.models) == 1 and not peer.models[0].get("tools")
        last = take(sdk.dc_messages(db, b"source"))[-1]
        assert last["content"] == "PRIVATE_answer"
    return ("skill-draft-create", "source", last["sequence"], last["sourceHash"])


def drafts(folder):
    root = base_case(folder)
    with loopback() as peer:
        create = draft_fixture(folder, root, peer)
    assert command(root, "skill-suggest", "source")["available"] is False
    command(root, *create[:-1], zero, code=1)
    command(root, *create, zero, code=1)
    assert command(root, "skill-draft-list", "all")["items"] == []
    new = command(root, *create)
    draft, rev = new["id"], new["revision"]
    assert new["chat"] == "source" and new["end"] == create[2] and not new["approved"]
    assert command(root, "skill-draft-show", draft) == new
    command(root, "skill-draft-list", "all", "-1", code=64)
    command(root, "skill-draft-list", "all", "0", code=64)
    assert not command(root, "skill-draft-list", "other")["items"]
    assert command(root, "skill-draft-list", "source")["items"][0]["chatAvailable"]
    assert command(root, *create) == new
    command(root, "skill-draft-discard", draft, rev=rev, code=64)
    command(root, "skill-draft-discard", draft, rev=rev, answer="n", code=1)
    command(root, "skill-draft-discard", draft, rev=rev+1, code=69)
    assert confirm(root, "skill-draft-discard", draft, rev=rev)["discarded"]
    command(root, "skill-draft-show", draft, code=1)
    again = command(root, *create)
    assert again["id"] == draft and again["revision"] > rev
    rev = again["revision"]
    fields = dict(title="Owned review", applicability="PRIVATE_scope", steps=["PRIVATE_step"],
                  checks=["PRIVATE_check"], redactions=["PRIVATE_redaction"])
    raw = encode(fields)
    change = ("skill-draft-update", draft, "confirm-update")
    approve = ("skill-draft-approve", draft, "confirm-install")
    for malformed in (raw + b"\0", b"\xff", raw + b"{}", raw + b"x" * 32769, b"[]",
                      encode(dict(fields, op="skills.bind")), encode(dict(fields, checks=[42])),
                      encode(dict(fields, steps=["a\x00b"])), b'{"title":"other",' + raw[1:]):
        command(root, *change, rev=rev, body=malformed, code=64)
    command(root, *change, body=raw, code=64)
    command(root, *change, rev=rev, code=64)
    command(root, *change[:-1], rev=rev, body=raw, code=64)
    with owner(root) as (db, _):
        assert command(root, "skill-draft-show", draft) == again
        command(root, *change, rev=rev, body=raw, code=69)
        assert request(db, "skills.drafts.get", id=draft)["title"] == ""
    edited = command(root, *change, rev=rev, body=raw + b"\n")
    assert edited["stepCount"] == edited["checkCount"] == edited["redactionCount"] == 1
    assert edited["revision"] == rev + 1
    command(root, *change, rev=rev, body=raw, code=69)
    rev += 1
    command(root, *approve, rev=rev, body=encode(dict(fields, title="other")), code=69)
    command(root, *approve[:-1], rev=rev, body=raw, code=64)
    assert command(root, "skill-list")["skills"] == []
    installed = command(root, *approve, rev=rev, body=raw)
    assert installed["source"] == "learned:" + draft and not installed["skill"]["enabled"]
    command(root, *change, rev=rev, body=raw, code=69)
    command(root, "skill-draft-discard", draft, rev=rev, code=69)
    public = dict(title="Shared check", applicability="Owned fixture", steps=["Check"], checks=["Verify"])
    preview = ("skill-share-preview", draft)
    command(root, *preview, rev=rev, body=raw, code=64)
    with owner(root):
        review = command(root, *preview, rev=rev, body=encode(public))
        assert review["stepCount"] == review["checkCount"] == 1
        export = ("skill-share-export", draft, review["reviewDigest"], "confirm-export")
        command(root, *export, rev=rev, body=encode(dict(public, title="Changed")), code=69)
        package = command(root, *export, rev=rev, body=encode(public))["package"]
    assert package == dict(format="dunlin.reviewed-skill.v1", digest=review["digest"], content=public)
    assert draft.encode() not in encode(package)
    recipient = folder / "recipient"
    recipient.mkdir(mode=0o700)
    other = base_case(recipient)
    portable = encode(package)
    command(other, "skill-shared-preview", body=encode(dict(package, origin=draft)), code=64)
    command(other, "skill-shared-preview", body=encode(dict(package, digest=zero)), code=1)
    assert command(other, "skill-shared-preview", body=portable)["digest"] == package["digest"]
    command(other, "skill-shared-import", zero, "confirm-import", body=portable, code=69)
    command(other, "skill-shared-import", package["digest"], body=portable, code=64)
    assert command(other, "skill-list")["skills"] == []
    imported = command(other, "skill-shared-import", package["digest"], "confirm-import", body=portable)
    assert imported["source"] == "shared:" + package["digest"] and not imported["skill"]["enabled"]
    assert not command(other, "skill-draft-list")["items"]
    ref = tuple(installed[k] for k in ("source", "package", "version"))
    assert confirm(root, "skill-enable", *ref)["skill"]["enabled"]
    command(root, "skill-remove", *ref, zero, code=69)
    command(root, "skill-remove", *ref, installed["digest"], answer="n", code=1)
    assert confirm(root, "skill-remove", *ref, installed["digest"])["removed"]
    shown = command(root, "skill-draft-show", draft)
    assert shown["approved"] and not shown["installed"]
    assert command(root, "skill-list")["skills"] == []
    with owner(root) as (db, _):
        stored = request(db, "skills.drafts.get", id=draft)
        assert all(stored[k] == value for k, value in fields.items())
        assert stored["approved"] and not stored["installed"]
    print("PASS completed turn, draft isolation, discard, exact manual review, portable share and learned uninstall")


def proposal(folder):
    root = base_case(folder)
    with loopback() as peer:
        create = draft_fixture(folder, root, peer)
        draft = command(root, *create)
        with owner(root) as (db, _):
            model = dict(id="proposer", name="Owned", endpoint=peer.url + "/v1", model="owned-proposal",
                         maxOutput=2048, protocolName="chat", systemPrompt="PRIVATE_PROMPT", authentication="none")
            version = request(db, "config.save", revision=0, models=[model], providers=[])["revision"]
        propose = ("skill-draft-propose", draft["id"], "proposer", version)
        rev = draft["revision"]
        command(root, *propose, rev=rev, answer="no", code=1)
        command(root, *propose, rev=rev, code=64)
        command(root, *propose[:-1], version+1, rev=rev, code=69)
        assert len(peer.models) == 1
        peer.answer = '{"op":"skills.drafts.approve"}'
        confirm(root, *propose, rev=rev, code=1)
        assert len(peer.models) == 2
        fields = dict(title="PRIVATE_suggestion", applicability="PRIVATE_scope", steps=["PRIVATE_step"],
                      checks=["PRIVATE_check"], redactions=["PRIVATE_redacted"])
        peer.answer = json.dumps(fields)
        confirm(root, *propose, rev=rev, replace="no", code=1)
        assert command(root, "skill-draft-show", draft["id"]) == draft
        saved = confirm(root, *propose, rev=rev, replace="yes")
        assert not saved["approved"] and saved["revision"] == rev+1 and saved["stepCount"] == 1
        assert len(peer.models) == 4
        for request_data in peer.models[1:]:
            assert request_data["model"] == "owned-proposal" and not request_data.get("tools")
            assert b"PRIVATE_PROMPT" not in encode(request_data)
            system, user = request_data["messages"]
            assert system["role"] == "system" and user["role"] == "user"
            assert json.loads(user["content"]) == dict(user="PRIVATE_turn_input", assistant="PRIVATE_answer")
        with owner(root) as (db, _):
            current = request(db, "skills.drafts.get", id=draft["id"])
            assert all(current[k] == v for k, v in fields.items()) and not current["approved"]
        assert not command(root, "skill-list")["skills"]
    print("PASS one saved model call per consent, no tools, rejection, private draft replacement only on second consent")

def vault_guard():
    # 必须是替换了两端符号的独立夹具，绝不向普通 CLI 交付有效的测试密钥。
    binary = Path(cli)
    if (binary.name != "dunlin-tools-vault" or binary.parents[1].name != "q21-tools"
            or b"DUNLIN_TOOLS_FIXTURE_ONLY_V1" not in binary.read_bytes()):
        raise ValueError("dedicated tools vault fixture required")
    os.environ["DUNLIN_TOOLS_FIXTURE_ONLY_V1"] = "synthetic"


def vault_tls(folder):
    vault_guard()
    root = base_case(folder)
    with loopback(folder) as peer:
        url = peer.url + "/mcp"
        confirm(root, "mcp-add", "secure", "http", url, "bearer", rev=1)
        confirm(root, "mcp-enable", "secure", rev=2)
        unavailable = confirm(root, "mcp-tools", rev=3, code=1)
        assert "credential unavailable" in unavailable["text"] and not peer.received
        peer.expected = "Bearer synthetic-bearer-1"
        command(root, "mcp-key", "secure", url, rev=3, secret="synthetic-bearer-1")
        certificate = os.environ.pop("SSL_CERT_FILE")
        failure = confirm(root, "mcp-tools", rev=3, code=1)
        assert "TLS" in failure["text"] and not peer.received
        os.environ["SSL_CERT_FILE"] = certificate
        result = confirm(root, "mcp-tools", rev=3)
        assert result["ready"] and len(result["tools"]) == 5
        assert peer.received == [("/mcp", name, True) for name in
                                 ("initialize", "notifications/initialized", "tools/list")]
        assert not confirm(root, "mcp-key-clear", "secure", url, rev=3)["stored"]
        unavailable = confirm(root, "mcp-tools", rev=3, code=1)
        assert "credential unavailable" in unavailable["text"] and len(peer.received) == 3
    print("PASS TLS refusal without trust, exact synthetic bearer on discovery only, absent key blocks new connections")


def vault(folder):
    vault_guard()
    root = base_case(folder)
    url = "https://example.invalid/private-route"
    key = ("mcp-key", "secure", url)
    clear = ("mcp-key-clear", "secure", url)
    home = Path(os.environ["HOME"])

    def record(endpoint):
        identity = os.fsencode(root)
        binding = str(len(identity)).encode() + b":" + identity + b"/secure/" + endpoint.encode()
        return home / ("fixture-" + digest(binding))

    first = record(url)
    other = record(url + "-new")
    saved = confirm(root, "mcp-add", "secure", "http", url, "bearer", rev=1)
    command(root, *key, rev=2, secret="bad value", code=1)
    command(root, *key, rev=2, secret="synthetic-bearer-1", fault="save", code=1)
    assert not first.exists()
    result = command(root, *key, rev=2, secret="synthetic-bearer-1")
    assert result == dict(identity="local", serverName="secure", revision=2, stored=True)
    assert first.read_bytes() == b"1"
    assert command(root, "mcp-list") == saved
    command(root, *key, rev=2, secret="synthetic-bearer-2", fault="save", code=1)
    assert first.read_bytes() == b"1"
    command(root, *key, rev=2, secret="synthetic-bearer-2", fault="mismatch", code=1)
    assert first.read_bytes() == b"2"
    command(root, *key, rev=2, secret="synthetic-bearer-1", fault="load", code=1)
    assert first.read_bytes() == b"1"
    assert command(root, *key, rev=2, secret="synthetic-bearer-2")["stored"]
    assert first.read_bytes() == b"2"
    confirm(root, "mcp-update", "secure", "http", url + "-new", "bearer", rev=2)
    command(root, *clear, rev=3, code=1)
    assert first.read_bytes() == b"2" and not other.exists()
    command(root, *key[:-1], url + "-new", rev=3, secret="synthetic-bearer-1")
    assert first.read_bytes() == b"2" and other.read_bytes() == b"1"
    assert not confirm(root, *clear[:-1], url + "-new", rev=3)["stored"]
    assert not other.exists() and first.read_bytes() == b"2"
    confirm(root, "mcp-remove", "secure", rev=3)
    assert first.read_bytes() == b"2"
    confirm(root, "mcp-add", "secure", "http", url, "bearer", rev=4)
    assert not confirm(root, *clear, rev=5)["stored"] and not first.exists()
    assert not list(home.glob("fixture-*"))
    for path in root.glob("conversations.sqlite*"):
        assert b"synthetic-bearer-" not in path.read_bytes()
    print("PASS isolated system vault stand-in, bound service and exact endpoint, rotation, readback faults and deletion")


def identity_race(folder):
    root = base_case(folder)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    # 管道仍打开时，错误身份也必须立即返回。否则进程会先读任意输入，再校验身份。
    with subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "other", "--stdin", "--json",
                           "skill-shared-preview"], cwd=folder, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            assert child.wait(timeout=4) == 69
            out, err = child.communicate()
            assert json.loads(out)["status"] == "error" and not err
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()

    def switch():
        with owner(root) as (_, catalog):
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other",
                                                                      kind="person", name="Other", members=[]))))
            entry = next(r for r in rows if r["id"] == "other")
            other = sdk.dc_open(os.fsencode(entry["directory"]))
            assert other
            try:
                assert sdk.dc_bind_identity(other, b"other")
                data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=entry["epoch"]))))
            finally:
                sdk.dc_close(other)

    endpoint = "https://example.invalid/private-route"
    confirm(root, "mcp-add", "owned", "http", endpoint, "none", rev=1, change=switch, code=69)
    command(root, "mcp-list", code=69)
    assert not command(root, "mcp-list", identity="other")["servers"]
    assert not command(root, "skill-list", identity="other")["skills"]
    with owner(root) as (db, _):
        assert request(db, "mcp.list") == dict(revision=1, servers=[])
    print("PASS wrong identity rejected before EOF, identity switch during confirmation left both stores untouched")


def dependency_install(root, peer):
    from desktop_catalog_bundle_fixture import create_artifact, signed, signer
    url = peer.url
    dep, dep_archive = create_artifact(url, "dependency")
    main, main_archive = create_artifact(url, "root", [dict(packageId="dependency", version="1.0.0")])
    with owner(root) as (db, _):
        for request_data in (dict(op="catalog.add", id="owned", title="PRIVATE_graph",
                                  url="https://example.invalid/index", publicKey=signer.public),
                             dict(op="catalog.verify", id="owned", envelope=signed(1, [dep, main]))):
            data(sdk.dc_catalog_call(db, encode(request_data), None))
    review = command(root, "skill-plan", "owned", "root", "1.0.0")
    assert [v["package"] for v in review["items"]] == ["dependency", "root"]
    offline = command(root, "skill-install-file", "owned", "root", "1.0.0", digest(main_archive),
                      "confirm-install", body=main_archive, code=1)
    assert "skill-plan" in offline["text"] and not peer.requests
    peer.archives = {"/dependency": dep_archive, "/root": main_archive + b" "}
    install = ("skill-install", "owned", "root", "1.0.0", review["planDigest"])
    assert "digest mismatch" in confirm(root, *install, code=1)["text"]
    assert not command(root, "skill-list")["skills"]
    assert peer.requests == ["/dependency", "/root"]
    # 伪造归档触发摘要失败，整批缓存必须清掉。单纯下载中断才复用先前核验的依赖。
    cache = root / "catalog-downloads"
    assert not list(cache.glob(review["planDigest"] + "-*"))
    peer.requests.clear()
    peer.archives["/root"] = None
    assert "download failed" in confirm(root, *install, code=1)["text"]
    assert peer.requests == ["/dependency", "/root"]
    assert not command(root, "skill-list")["skills"]
    checkpoint, = list(cache.glob(review["planDigest"] + "-*"))
    assert checkpoint.read_bytes() == dep_archive
    peer.archives["/root"] = main_archive
    result = confirm(root, *install)
    assert peer.requests == ["/dependency", "/root", "/root"]
    assert not list(cache.glob(review["planDigest"] + "-*"))
    assert len(result["items"]) == 2 and not any(v["reused"] for v in result["items"])
    installed = command(root, "skill-list")["skills"]
    assert len(installed) == 2 and not any(r["enabled"] for r in installed)


def dependencies(folder):
    root = base_case(folder)
    with loopback(folder) as peer:
        dependency_install(root, peer)
    ref = ("catalog:owned", "root", "1.0.0")
    blocked = confirm(root, "skill-enable", *ref)["skill"]
    assert blocked["scopeMode"] == "enable" and not blocked["enabled"]
    assert blocked["dependencyIssue"] == dict(package="dependency", version="1.0.0")
    confirm(root, "skill-enable", "catalog:owned", "dependency", "1.0.0")
    ready = command(root, "skill-show", *ref[:2])["skill"]
    assert ready["enabled"] and "dependencyIssue" not in ready
    confirm(root, "skill-disable", "catalog:owned", "dependency")
    assert not command(root, "skill-show", *ref[:2])["skill"]["enabled"]
    print("PASS signed dependency order, activation blocked until exact dependency enabled, disables propagate")

def effective(folder):
    root = base_case(folder)
    work = folder / "work"
    work.mkdir(mode=0o700)
    saved = confirm(root, "skill-import", local_skill(folder, "owned"))
    ref = saved["source"], saved["package"], saved["version"]
    confirm(root, "skill-enable", *ref)
    with loopback() as peer:
        confirm(root, "mcp-add", "owned", "http", peer.url + "/mcp", "none", rev=1)
        confirm(root, "mcp-allow", "owned", "only", "read", rev=2)
        confirm(root, "mcp-enable", "owned", rev=3)
        config = encode(dict(base_url=peer.url + "/v1", model="fixture", protocol="chat",
                             desktop_tools="ask", stream=False))
        with owner(root) as (db, _):
            assert sdk.dc_add_chat(db, b"source", b"owned", os.fsencode(work))
            # 使用既有只读技能资源入口，不挂自动批准回调。
            peer.action = "read_skill_resource", dict(source=ref[0], package=ref[1], path="PRIVATE_resource.txt")
            result = take(sdk.dc_run(db, b"source", config, b"Inspect the synthetic skill resource", None))
            assert result["status"] == "completed"
            first, followup = peer.models
            names = [entry["function"]["name"] for entry in first["tools"]]
            assert "read_skill_resource" in names and "mcp__owned__read" in names and "mcp__owned__save" not in names
            assert b"SKILL_BODY" in encode(first["messages"])
            assert followup["messages"][-1]["content"] == "PRIVATE_material\n"
            suggestion = command(root, "skill-suggest", "source")
            assert suggestion["available"] and suggestion["sourceHash"] == digest(peer.answer.encode())
        args = ("skill-draft-create", "source", suggestion["sequence"], suggestion["sourceHash"])
        command(root, *args, zero, code=1)
        draft = command(root, *args, suggestion["turnHash"])
        assert draft["turnHash"] == suggestion["turnHash"] and draft["toolCalls"] == 1
        assert not command(root, "skill-suggest", "source")["available"]

        # 连接器发现和技能启用都不能代替执行授权。此处只提供拒绝回调。
        reject = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_char_p, C.c_char_p)
        denials = []

        @reject
        def deny(_, name, arguments):
            denials.append((name, json.loads(arguments)))
            return 0

        class Hooks(C.Structure):
            _fields_ = [("user", C.c_void_p), ("event", C.c_void_p), ("decision", reject), ("cancel", C.c_void_p)]

        with owner(root) as (db, _):
            assert sdk.dc_add_chat(db, b"deny", b"owned", os.fsencode(work))
            peer.action = "mcp__owned__read", {}
            result = take(sdk.dc_run(db, b"deny", config, b"Request a synthetic read", C.byref(Hooks(None, None, deny, None))))
            assert result["status"] == "denied" and denials == [(b"mcp__owned__read", {})]
            assert all(method != "tools/call" for _, method, _ in peer.received)
        confirm(root, "mcp-disable", "owned", rev=4)
        confirm(root, "skill-disable", *ref[:2])
        count = len(peer.received)
        with owner(root) as (db, _):
            assert sdk.dc_add_chat(db, b"off", b"owned", os.fsencode(work))
            peer.action = None
            assert take(sdk.dc_run(db, b"off", config, b"No tools requested", None))["status"] == "completed"
            assert len(peer.received) == count+1 and not peer.received[-1][1]
            assert b"SKILL_BODY" not in encode(peer.models[-1]) and b"mcp__owned__" not in encode(peer.models[-1])
    print("PASS CLI to SDK turn, enabled skill and immutable resource, accepted exact suggestion, MCP denied with zero calls, disabled isolation")

def names(folder):
    root = base_case(folder)
    with loopback() as peer:
        peer.tool_names = ("read", "Authorization: Bearer synthetic-bearer-1", "https://example.invalid/private-route")
        confirm(root, "mcp-add", "owned", "http", peer.url + "/mcp", "none", rev=1)
        confirm(root, "mcp-enable", "owned", rev=2)
        result = confirm(root, "mcp-tools", rev=3)
        exposed = [v for v in result["tools"] if "resourceOperation" not in v]
        assert len(exposed) == 3 and exposed[0]["name"] == "read"
        assert all("name" not in v and v["nameRedacted"] for v in exposed[1:])
        with owner(root) as (db, _):
            saved = request(db, "mcp.list")
            saved["servers"][0]["allowedTools"] = list(peer.tool_names) + ["absent"]
            request(db, "mcp.save", **saved)
        server = command(root, "mcp-list")["servers"][0]
        assert server["allowedTools"] == ["read", "absent"] and server["redactedToolCount"] == 2
        missing = confirm(root, "mcp-status", rev=4)
        assert not missing["ready"] and len(missing["candidates"]) == 3
        assert all(v.get("nameRedacted") for v in missing["candidates"][1:])
        confirm(root, "mcp-allow", "owned", "only", "read", rev=4)
        assert confirm(root, "mcp-tools", rev=5)["tools"][0]["name"] == "read"
    print("PASS unsafe remote names excluded from saved, active and candidate projections, explicit selection remains possible")

def exercise(case):
    with tempfile.TemporaryDirectory(prefix="cli-tools-") as temporary:
        folder = Path(temporary).resolve()
        home = folder / "home"
        home.mkdir(mode=0o700)
        original = os.environ.copy()
        try:
            os.environ.clear()
            os.environ.update(HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_DATA_HOME=str(home),
                              XDG_CACHE_HOME=str(home), XDG_CONFIG_HOME=str(home), TMPDIR=str(folder),
                              PATH=original["PATH"], NO_PROXY="127.0.0.1,localhost,::1",
                              LANG="en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8",
                              PYTHONDONTWRITEBYTECODE="1")
            for key in ("ASAN_OPTIONS", "UBSAN_OPTIONS", "DYLD_LIBRARY_PATH", "LD_LIBRARY_PATH"):
                if key in original:
                    os.environ[key] = original[key]
            case(folder)
        finally:
            os.environ.clear()
            os.environ.update(original)


if __name__ == "__main__":
    if sys.argv[3:4] == ["--crash"]:
        interrupted_turn(Path(sys.argv[4]), sys.argv[5])
    if sys.argv[3:] in (["vault"], ["vault_tls"]):
        exercise(vault if sys.argv[3] == "vault" else vault_tls)
        sys.exit(0)
    cases = {fn.__name__: fn for fn in (basic, skills, mcp, stdio, keys, catalog, drafts, proposal, identity_race, dependencies, effective, names)}
    for case in sys.argv[3:] or cases:
        exercise(cases[case])
