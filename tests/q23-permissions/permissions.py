"""Q23，仅使用随包命令、独立测试库、私有数据和固定测试输入。"""
import contextlib
import ctypes as C
import hashlib
import http.server
import json
import os
import pathlib
import pty
import select
import subprocess
import sys
import tempfile
import threading
import time

Path = pathlib.Path
repo = Path(__file__).resolve().parents[2]
home = repo / ".tmp/q23-permissions"
os.umask(0o077)
assert sys.platform == "darwin" and sys.flags.isolated and __debug__
assert Path(tempfile.gettempdir()).resolve().is_relative_to(home)
assert Path(os.environ["HOME"]).resolve().is_relative_to(home)
lead = repo / "reports/q23/lead"
cli, lib = map(Path, sys.argv[1:3])
sys.path.insert(0, str(Path(__file__).resolve().parent))
from binaries import verify
verify(cli, lib)
assert cli.is_absolute() and cli.parts[-4:] == ("Dunlin Copilot.app", "Contents", "MacOS", "dunlin")
sys.path.insert(0, str(repo / "tests"))
import cli_desktop_controls as controls
import cli_desktop_grants as grants
import cli_desktop_saved_permissions as saved

engine = cli.parents[1] / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
sdk, P, S, I = controls.sdk, controls.P, controls.S, controls.I


def identity():
    result = {}
    for path in (cli, engine, lib, Path(__file__)):
        with path.open("rb") as stream:
            result[str(path)] = hashlib.file_digest(stream, "sha256").hexdigest()
    return result


def log(tag, *values):
    print(tag, json.dumps(values, ensure_ascii=False, default=str), flush=True)


@contextlib.contextmanager
def trace():
    original, check = subprocess.run, grants.Fixture.check

    def traced(cmd, **kw):
        r = original(cmd, **kw)
        if str(cmd[0]) == str(cli) and "--json" not in cmd[3:4]:
            log("CLI", cmd[3:], kw.get("input", b"").decode(), r.returncode,
                r.stdout.decode(), r.stderr.decode())
        return r

    def checked(self, args, actual, code, raw, stderr):
        log("GRANT", args, actual, code, raw.decode(), stderr.decode())
        return check(self, args, actual, code, raw, stderr)

    subprocess.run, grants.Fixture.check = traced, checked
    try:
        yield
    finally:
        subprocess.run, grants.Fixture.check = original, check


@contextlib.contextmanager
def local_peer(handler):
    with http.server.HTTPServer(("127.0.0.1", 0), handler) as peer:
        peer.calls = []
        peer.wires = []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            yield peer
        finally:
            peer.shutdown()
            thread.join(timeout=5)
            assert not thread.is_alive()


def baseline():
    with tempfile.TemporaryDirectory(prefix="p") as tmp, local_peer(saved.Peer) as peer:
        saved.exercise(Path(tmp).resolve(), peer)
        log("B07 POST roles", peer.calls)


def existing():
    grants.run_cases([grants.inputs, grants.records, grants.accounts, grants.shell, grants.batch, grants.cold])


def main():
    before = identity()
    log("BEGIN", sys.argv, before, time.time())
    try:
        with trace():
            cases[sys.argv[3]]()
        log("PASS", sys.argv[3])
    finally:
        after = identity()
        log("END", after, time.time())
        assert before == after


@contextlib.contextmanager
def run_peer(handler=saved.Peer):
    with tempfile.TemporaryDirectory(prefix="p") as tmp, local_peer(handler) as peer:
        base = Path(tmp).resolve()
        root, work, _, call = saved.prepare_chats(base, peer)
        yield base, root, work, call, peer


def wait_state(call, task, *states, seconds=12):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        row = call("status", task)["data"]
        if row["state"] in states:
            return row
        assert row["state"] in ("queued", "running", "waiting_credential", "waiting_approval"), row
        time.sleep(.1)
    raise AssertionError(row)


@contextlib.contextmanager
def review(root, task):
    master, slave = pty.openpty()
    cmd = [cli, "--desktop-data", str(root), "--identity", "local", "review", task]
    p = subprocess.Popen(cmd, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE)
    try:
        def read(until):
            buf = b""
            end = time.monotonic() + 8
            while until not in buf:
                assert time.monotonic() < end and p.poll() is None, (p.poll(), buf)
                if select.select([master], [], [], .2)[0]:
                    buf += os.read(master, 8192)
            log("PTY", task, buf.decode())
            return buf

        yield p, read, master
    finally:
        if p.poll() is None:
            p.terminate()
        output, _ = p.communicate(timeout=6)
        buf = b""
        try:
            while select.select([master], [], [], .01)[0]:
                buf += os.read(master, 8192)
        except OSError:
            pass
        log("PTY END", task, p.returncode, output.decode(), buf.decode())
        with contextlib.suppress(OSError):
            os.close(master)
        os.close(slave)


def timeout():
    with run_peer() as (base, root, work, call, peer), controls.running_owner(base, root):
        start = time.monotonic()
        task = call("--terminal-approval", "start", "local", "wire", "expires",
                    "write_file never.txt", "proj")["data"]["id"]
        state = wait_state(call, task, "waiting_approval")
        assert not (work / "never.txt").exists()
        controls.invoke(root, "review", task, code=64, stdin=b"no\n")
        assert wait_state(call, task, "waiting_approval")["chat_id"] == state["chat_id"]
        with review(root, task) as (p, read, master):
            assert b"never.txt" in read(b"[y/N]")
            assert p.wait(timeout=136) == 1
        row = wait_state(call, task, "failed")
        elapsed = time.monotonic() - start
        assert 119 <= elapsed < 141, elapsed
        assert row["diagnostic"]["approvalObserved"] and not (work / "never.txt").exists()
        record = next(root.rglob(task + ".json"))
        audit = json.loads(record.read_text())["terminal_review"]
        log("EXPIRED", audit, elapsed, peer.calls)
        assert audit["state"] == "expired" and "arguments" not in audit and peer.calls == ["user"]


def journal(root, task):
    obj = json.loads(next(root.rglob(task + ".json")).read_text())
    audit = obj.get("terminal_review")
    log("JOURNAL", task, audit)
    if audit:
        assert "arguments" not in audit
    return audit


def disconnect():
    with run_peer() as (base, root, work, call, peer), controls.running_owner(base, root):
        task = call("followup", "request", "no-client", "write_file nobody.txt", "ask")["data"]["id"]
        refused = wait_state(call, task, "failed")
        assert not journal(root, task) and not (work / "nobody.txt").exists(), refused
        task = call("--terminal-approval", "followup", "agent", "unplug",
                    "write_file unplug.txt", "ask")["data"]["id"]
        wait_state(call, task, "waiting_approval")
        with review(root, task) as (p, read, master):
            assert b"unplug.txt" in read(b"[y/N]")
            with review(root, task) as (other, refused_read, _):
                assert b"unavailable" in refused_read(b"terminal_review_taken")
                assert other.wait(timeout=5) == 1
            assert journal(root, task)["state"] == "presented"
            os.close(master)
            assert p.wait(timeout=8) == 1
        wait_state(call, task, "failed")
        assert journal(root, task)["state"] == "disconnected"
        assert not (work / "unplug.txt").exists()
        assert not call("grant-list", "agent", "active")["grants"]


def active():
    with run_peer() as (base, root, work, call, peer):
        f = grants.Fixture(base)
        f.root = root
        with controls.running_owner(base, root):
            first = call("--chat-permissions", "followup", "agent", "first-ok",
                         "write_file retained.txt")["data"]["id"]
            wait_state(call, first, "completed")
            assert (work / "retained.txt").read_text() == "test-owned"
            task = call("--terminal-approval", "followup", "agent", "cancel-next",
                        "write_file prevent.txt", "ask")["data"]["id"]
            wait_state(call, task, "waiting_approval")
            with review(root, task) as (p, read, _):
                assert b"prevent.txt" in read(b"[y/N]")
                entry, = f.call("grant-list", "agent", "active")["grants"]
                assert entry["status"] == "awaiting" and entry["tool"] == "write_file"
                key = entry["id"]
                assert f.call("grant-show", "agent", key) == dict(entry, identity="local")
                f.call("grant-revoke", "request", key, code=1)
                f.review("grant-revoke", "agent", key, word="cancel", code=1)
                assert p.poll() is None and not (work / "prevent.txt").exists()
                receipt = f.review("grant-revoke", "agent", key, word="revoke")
                assert receipt["state"] == "cancel_requested" and receipt["externalEffects"] == "not_reverted"
                assert p.wait(timeout=8) == 1
            stopped = wait_state(call, task, "cancelled", "failed")
            assert journal(root, task)["state"] == "cancelled"
            row = f.call("grant-show", "agent", key)
            assert not row["active"] and row["status"] == "interrupted" and row["executionStatus"] == "not_executed"
            assert row["riskClass"] == "workspace-write" and row["policySource"] == "host_envelope"
            assert stopped["state"] == "cancelled"
            assert f.call("grant-list", "@all", "active")["grants"] == []
            assert f.call("grant-revoke", "agent", key) == dict(row, state="already_inactive",
                                                                externalEffects="not_reverted")
            history = f.call("grant-list", "agent", "history")["grants"]
            assert history[0]["id"] == key
            log("EFFECT", stopped, history, sorted(p.name for p in work.iterdir()))
            call("actions", "agent")
        count = len(peer.calls)
        with controls.running_owner(base, root):
            assert f.call("grant-show", "agent", key) == row
            assert f.call("grant-revoke", "agent", key)["state"] == "already_inactive"
            assert call("request", "cancel-next")["data"]["state"] == stopped["state"]
            assert call("request", "first-ok")["data"]["state"] == "completed"
        assert not (work / "prevent.txt").exists() and (work / "retained.txt").read_text() == "test-owned"
        assert len(peer.calls) == count
        log("REOPEN", peer.calls, (work / "retained.txt").read_text(), "prevent.txt absent")


def terminal(f, mode="pair"):
    # 只为两个固定、不可执行的合成事件测试一次性回答。此宿主没有模型、工具、执行器或项目。
    class Options(C.Structure):
        _fields_ = [("journal", S), ("namespace", S), ("mcp", I), ("command", I)]

    for key, args, result in (
        ("dc_native_service_open_with_options", [S, C.POINTER(Options)], P),
        ("dc_native_service_review_begin", [P, S, S, S, C.c_uint], I),
        ("dc_native_service_review_poll", [P, S, I], I),
    ):
        fn = getattr(sdk, key)
        fn.argtypes, fn.restype = args, result
    ns = "q23perms-" + os.urandom(5).hex()
    opts = Options(b"Review", ns.encode(), 0, 1)
    with f.writer() as (_, store):
        grants.chats(store)
        service = sdk.dc_native_service_open_with_options(os.fsencode(f.root), C.byref(opts))
        assert service
        try:
            public = dict(models=[dict(id="m0", name="Demo", model="wire-0", providerID="p")],
                          providers=[dict(id="p", name="Provider", routeID="route")], projects=[])
            assert sdk.dc_native_service_catalog(service, controls.encode(public), 1)
            task = controls.invoke(f.root, "--identity", "local", "--terminal-approval",
                                   "followup", "a", "synthetic", "no executor", "ask")["data"]["id"]
            key = task.encode()
            assert controls.take(sdk.dc_native_service_take(service))["id"] == task
            assert sdk.dc_native_service_bind(service, key, b"a", b"m0", b"")
            first = b'{"path":"synthetic-one.txt"}'
            second = b'{"path":"synthetic-two.txt"}'
            if mode != "pair":
                # 控制审阅线程先观察截止时间，宿主下一次轮询稍晚。无接入者是对照组。
                assert mode in ("idle", "deadline", "cancel", "lost", "early_no")
                duration = 12000 if mode in ("cancel", "lost") else 1500
                start = time.monotonic()
                assert sdk.dc_native_service_review_begin(service, key, b"read_file", first, duration)
                if mode == "idle":
                    time.sleep(1.60)
                else:
                    with review(f.root, task) as (p, read, master):
                        assert first in read(b"[y/N]")
                        assert journal(f.root, task)["state"] == "presented"
                        if mode == "cancel":
                            assert controls.invoke(f.root, "cancel", task)["ok"]
                        elif mode == "lost":
                            os.close(master)
                        elif mode == "early_no":
                            # 先确认拒绝落盘，故意让服务端跨过时限再轮询，不应覆写该决定。
                            os.write(master, b"no\n")
                            until = start + duration / 1000
                            while time.monotonic() < until and journal(f.root, task)["state"] != "denied":
                                time.sleep(.03)
                            assert time.monotonic() < until
                            time.sleep(until - time.monotonic() + .1)
                            assert sdk.dc_native_service_review_poll(service, key, 0) == 0
                            assert sdk.dc_native_service_finish(service, key, b"failed", b"denied", 6, 0)
                        assert p.wait(timeout=6) == 1
                    time.sleep(.1)
                assert sdk.dc_native_service_review_poll(service, key, 0) == 0
                audit = journal(f.root, task)
                expected = {"cancel": "cancelled", "lost": "disconnected", "early_no": "denied"}.get(mode, "expired")
                log("B07 review end", mode, time.monotonic() - start, expected, audit)
                assert audit["state"] == expected, (expected, audit)
                return
            assert sdk.dc_native_service_review_begin(service, key, b"read_file", first, 12000)
            assert not sdk.dc_native_service_review_begin(service, key, b"read_file", second, 12000)

            def decision():
                until = time.monotonic() + 5
                while time.monotonic() < until:
                    result = sdk.dc_native_service_review_poll(service, key, 0)
                    if result != -1:
                        return result
                    time.sleep(.02)
                raise AssertionError("decision missing")

            with review(f.root, task) as (p, read, master):
                shown = read(b"[y/N]")
                assert b"read_file" in shown and first in shown and b"this exact call once?" in shown
                assert journal(f.root, task)["digest"] == hashlib.sha256(first).hexdigest()
                os.write(master, b"y\n")
                assert decision() == 1 and sdk.dc_native_service_review_poll(service, key, 0) == 0
                one = journal(f.root, task)
                assert one["state"] == "allowed"
                assert sdk.dc_native_service_review_begin(service, key, b"read_file", second, 12000)
                assert second in read(b"[y/N]")
                two = journal(f.root, task)
                assert two["id"] != one["id"] and two["digest"] == hashlib.sha256(second).hexdigest()
                assert sdk.dc_native_service_review_poll(service, key, 0) == -1
                os.write(master, b"\n")
                assert decision() == 0 and journal(f.root, task)["state"] == "denied"
                assert sdk.dc_native_service_finish(service, key, b"failed", b"denied", 6, 0)
                assert p.wait(timeout=6) == 1
            assert not sdk.dc_native_service_take(service)
        finally:
            sdk.dc_native_service_close(service)
            runtime = Path("/tmp", ns + "-" + str(os.geteuid()))
            if runtime.is_dir():
                runtime.rmdir()
    log("B07 single answer", one, two, "no dispatch")


assets = cli.parents[1] / "Resources/ExtensionAssets"
node = Path("/opt/homebrew/bin/node").resolve()


def verify_assets():
    for path in [assets / "compat/dsh/pin.json", node]:
        with path.open("rb") as stream:
            log("DSH INPUT", path, hashlib.file_digest(stream, "sha256").hexdigest())
    pin = json.loads((assets / "compat/dsh/pin.json").read_bytes())
    assert pin["commit"] == "1f81c047fc48fa190a683e469daa699857e9afe8"
    log("DSH PIN", pin["commit"], pin["dsh"], pin["cordis"])


def configure(root):
    sdk.dc_extensions_call.argtypes, sdk.dc_extensions_call.restype = [P, S, P], P
    catalog = sdk.dc_identity_open(os.fsencode(root))
    store = sdk.dc_open(os.fsencode(root))
    assert store and catalog
    try:
        for q in (dict(op="extensions.assets", path=str(assets)), dict(op="compat.enable", node=str(node))):
            answer = controls.take(sdk.dc_extensions_call(store, controls.encode(q), None))
            log("SETUP", q, answer.get("ok"), answer.get("error"))
            assert answer["ok"], answer
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


@contextlib.contextmanager
def ptc_owner(base, root):
    cmd = [cli, "--desktop-data", root, "--identity", "local", "--compat-assets", assets, "owner"]
    log("OWNER", cmd)
    p = subprocess.Popen(cmd, cwd=base, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert select.select([p.stdout], [], [], 10)[0]
        assert p.stdout.readline().strip() == b"Desktop Command owner ready."
        yield p
    finally:
        if p.poll() is None:
            p.terminate()
        out, err = p.communicate(timeout=10)
        log("OWNER END", p.returncode, out.decode(), err.decode())
        assert p.returncode == 0


class BusinessPeer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.headers.get("Authorization") is None
        messages = body["messages"]
        label = next(m["content"] for m in reversed(messages) if m["role"] == "user")
        last = messages[-1]
        names = sorted(t["function"]["name"] for t in body.get("tools", []))
        self.server.calls.append(label)
        self.server.wires.append((label, names, last))
        assert ("shell_session_run" in names) == (label == "shell-deny")
        log("POST", label, names, last)
        if label == "code-projection":
            assert names == ["run_code"] and last["role"] == "user"
            message = dict(role="assistant", content="only-code")
            finish = "stop"
        elif last["role"] == "user":
            if label == "shell-deny":
                tool, args = "shell_session_run", dict(command="builtin printf q23")
            elif label in ("code-read", "code-deny"):
                assert names == ["run_code"], names
                tool = "run_code"
                code = ("return await tools.read_file({path:'source.txt'})" if label == "code-read" else
                        "try {await tools.write_file({path:'nested.txt',text:'never',expected_sha256:'new'});"
                        "return 'unexpected'} catch(e){return e.status}")
                args = dict(description="Synthetic Q23", code=code)
            else:
                tool, target = label.split(" ")
                assert tool in ("write_file", "read_file") and tool in names
                assert target in ("gui-write.txt", "gui-deny.txt", "gui-stop.txt", "gui-full.txt", "source.txt")
                args = dict(path=target)
                if tool == "write_file":
                    args.update(text="private-fixture", expected_sha256="new")
            log("FIXED", tool, args)
            call = dict(type="function", id="case%d" % len(self.server.calls),
                        function=dict(name=tool, arguments=json.dumps(args)))
            if body.get("stream"):
                call["index"] = 0
            message = dict(role="assistant", content=None, tool_calls=[call])
            finish = "tool_calls"
        else:
            assert last["role"] == "tool"
            message = dict(role="assistant", content="finished")
            finish = "stop"
        if body.get("stream"):
            one = controls.encode(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
            two = controls.encode(dict(choices=[dict(index=0, delta={}, finish_reason=finish)]))
            payload = b"data: " + one + b"\n\ndata: " + two + b"\n\ndata: [DONE]\n\n"
        else:
            payload = controls.encode(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def verify_ptc(root, chat, peer, work):
    observed = [(k, json.loads(m["content"])["value"]) for k, names, m in peer.wires
                if k.startswith("code-") and m["role"] == "tool"]
    assert len(observed) == 2 and observed[-1] == ("code-deny", "denied"), observed
    assert observed[0][0] == "code-read" and "owned" in str(observed[0][1]), observed
    assert not (work / "nested.txt").exists()
    assert (work / "source.txt").read_text() == "owned"

    def query(op, **fields):
        data = controls.data(sdk.dc_read_view(os.fsencode(root), controls.encode(dict(op=op, chat=chat, **fields))))
        return data

    records = query("tools.list", query="run_code")["items"]
    assert len(records) == 2, records
    nested = [query("tools.detail", id=r["id"])["subcalls"] for r in records]
    log("PTC READBACK", chat, observed, nested)
    assert sorted(t[0]["status"] for t in nested if len(t) == 1) == ["completed", "denied"]


def ptc():
    verify_assets()
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        flags = ("--terminal-approval", "--ptc-only")
        start = ("start", "local", "wire", "q23-ptc", "code-read", "proj")
        call("--ptc-only", *start, code=64)
        with controls.running_owner(base, root):
            task = call(*flags, *start[:3], "no-engine", *start[4:])["data"]["id"]
            wait_state(call, task, "failed")
            assert not peer.calls
        configure(root)
        with ptc_owner(base, root):
            task = call(*flags, *start)["data"]["id"]
            chat = wait_state(call, task, "completed")["chat_id"]
            assert call(*flags, *start)["data"]["id"] == task
            assert call("--terminal-approval", *start, code=1)["data"]["error"] == "request_id_conflict"
            refused = call(*flags, "followup", chat, "q23-deny", "code-deny", "ask")["data"]["id"]
            wait_state(call, refused, "waiting_approval")
            with review(root, refused) as (p, read, master):
                prompt = read(b"[y/N]")
                assert b"write_file" in prompt and b"nested.txt" in prompt
                os.write(master, b"no\n")
                assert p.wait(timeout=12) == 0
            wait_state(call, refused, "completed")
            assert call("shell-status", chat) == dict(identity="local", chat=chat, enabled=False,
                                                       supported=grants.shell_host(cli))
        verify_ptc(root, chat, peer, work)
        assert peer.calls == ["code-read", "code-read", "code-deny", "code-deny"]


def swift(mode, base, root, port, env=None):
    tag = os.environ["Q23_HOST"]
    assert tag.isalnum()
    binary = home / tag / "probe"
    if mode in ("on", "off", "enabled", "disabled", "shell-deny", "close-agent", "close-request", "code"):
        binary = home / tag / "Shell Check.app/Contents/MacOS/check"
        assert grants.shell_host(binary)
    command = [binary, mode, root, str(port), assets, base / "signal"]
    log("SWIFT", command, hashlib.sha256(binary.read_bytes()).hexdigest())
    r = subprocess.run(command, cwd=base, stdin=subprocess.DEVNULL, timeout=55,
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(r.stdout.decode(errors="replace"), flush=True)
    assert r.returncode == 0 and b"visible windows 0" in r.stdout, r.returncode


def gui(mode):
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        if mode in ("code", "surface"):
            verify_assets()
            configure(root)
        if mode == "shell":
            with contextlib.closing(grants.fixture_connect(root / "conversations.sqlite")) as db:
                with db:
                    db.execute("INSERT OR REPLACE INTO chat_shell_preferences VALUES ('agent',1)")
                swift(mode, base, root, peer.server_port)
                available = grants.shell_host(cli)
                expected = dict(identity="local", chat="agent", enabled=available, supported=available)
                assert call("shell-status", "agent") == expected
                for args in [("shell-set", "agent", "on"), ("shell-set", "agent", "off"), ("shell-clear", "agent")]:
                    call(*args, code=64 if available else 1)
                assert call("shell-status", "agent") == expected
                assert db.execute("SELECT enabled FROM chat_shell_preferences WHERE chat='agent'").fetchone() == (1,)
                log("B09 stale persisted preference", 1, expected, "unchanged")
            return
        swift(mode, base, root, peer.server_port)
        if mode == "tasks":
            assert not (work / "gui-deny.txt").exists() and not (work / "gui-stop.txt").exists()
            assert (work / "gui-write.txt").read_text() == (work / "gui-full.txt").read_text() == "private-fixture"
            history = call("grant-list", "request", "history")["grants"]
            assert history[0]["status"] == "interrupted" and history[0]["executionStatus"] == "not_executed"
            assert history[1]["status"] == "denied" and history[1]["allowed"] is False
            assert call("grant-revoke", "request", str(history[0]["id"]))["state"] == "already_inactive"
            assert call("grant-list", "@all", "active")["grants"] == []
            for chat in ("agent", "full-access"):
                assert call("permissions", chat)["mode"] == chat
                record, = call("grant-list", chat, "history")["grants"]
                assert record["executionStatus"] == "completed" and record["status"] == "expired"
                assert record["riskClass"] == "workspace-write" and record["rule"] == "workspace-nofollow-parent"
                assert record["allowed"] and not record["active"]
                if chat == "agent":
                    assert record["via"] == record["policySource"] == "host_policy"
                else:
                    # 全权限的策略核对没有单独的审批来源，不能把它投影成人工或规则批准。
                    assert record["policySource"] == "host_envelope" and "via" not in record
            log("B10 persisted work", sorted(p.name for p in work.iterdir()))
        elif mode == "code":
            verify_ptc(root, "request", peer, work)
            assert call("shell-status", "request")["supported"] is grants.shell_host(cli)
        elif mode == "surface":
            assert peer.calls == ["code-projection"] and peer.wires[0][1] == ["run_code"]
            assert not call("grant-list", "@all", "active")["grants"]
        else:
            assert not peer.calls and [p.name for p in work.iterdir()] == ["source.txt"]


def compare_shell(f):
    def current(store):
        return grants.data(grants.sdk.dc_workspace_request(
            store, grants.encode(dict(op="permissions.shell.get", chat="a"))))
    with f.writer() as (_, s):
        grants.chats(s)
        values = []
        for enabled in (False, True):
            if enabled:
                saved_row = grants.data(grants.sdk.dc_workspace_request(
                    s, grants.encode(dict(op="permissions.shell.set", chat="a", enabled=True))))
                log("GUI WRITE", saved_row)
                assert saved_row == dict(supported=True, enabled=True)
            writer = current(s)
            reader = f.view("permissions.shell.get", chat="a")
            status = f.call("shell-status", "a")
            log("CROSS", writer, reader, status)
            values.append((writer, reader, status))
    with f.writer() as (_, s):
        writer = current(s)
        log("REOPEN WRITER", writer)
        assert writer == dict(supported=True, enabled=True)
    log("CLI CLOSED", f.call("shell-status", "a"))
    f.call("shell-clear", "a", code=1)
    with f.writer() as (_, s):
        log("AFTER CLEAR REFUSAL", current(s))
    assert all(w == r and dict(w, identity="local", chat="a") == cli_row for w, r, cli_row in values), values


def projections():
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        observed = []
        for command, enabled in (("on", True), ("enabled", True), ("off", False), ("disabled", False)):
            swift(command, base, root, peer.server_port)
            result = call("shell-status", "agent")
            expected = dict(identity="local", chat="agent", supported=True, enabled=enabled)
            observed.append((command, result, expected))
        assert not peer.calls
        log("B09 CROSS GUI CLI", observed)
        assert all(actual == expected for _, actual, expected in observed), observed


def shell_ui():
    # 用签名宿主保存后让同源未打包宿主读取，未打包端必须不能写，且不得清除实际偏好。
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        with contextlib.closing(grants.fixture_connect(root / "conversations.sqlite")) as db:
            for mode, bit in (("on", 1), ("shell", 1), ("enabled", 1), ("off", 0), ("disabled", 0)):
                swift(mode, base, root, peer.server_port)
                with db:
                    assert db.execute("SELECT chat,enabled FROM chat_shell_preferences").fetchall() == [("agent", bit)]
                    assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
                log("B09 stored", mode, bit)
            # 合成库的最后一个辅助连接关闭后会移除 WAL，先完成只读 CLI 的交叉核对。
            assert not peer.calls and call("permissions", "agent")["mode"] == "agent"
        assert [p.name for p in work.iterdir()] == ["source.txt"]


def shell_deny():
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        swift("on", base, root, peer.server_port)
        swift("shell-deny", base, root, peer.server_port)
        row, = call("grant-list", "agent", "history")["grants"]
        assert row["tool"] == "shell_session_run" and row["status"] == "denied"
        assert peer.calls == ["shell-deny"] and [p.name for p in work.iterdir()] == ["source.txt"]
        swift("off", base, root, peer.server_port)


def shell_request_deny():
    # 对照组单独设为逐次审批。原 agent 模式的失败用例和断言仍按原样保留。
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        catalog = sdk.dc_identity_open(os.fsencode(root))
        store = sdk.dc_open(os.fsencode(root))
        try:
            assert catalog and store
            controls.data(sdk.dc_workspace_request(store, controls.encode(
                dict(op="permissions.set", chat="agent", mode="request"))))
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)
        swift("on", base, root, peer.server_port)
        for turn in (1, 2):
            assert call("permissions", "agent")["mode"] == "request"
            swift("shell-deny", base, root, peer.server_port)
            rows = call("grant-list", "agent", "history", "tool=shell_session_run")["grants"]
            assert len({r["id"] for r in rows}) == len(rows) == turn
            assert all(not r["allowed"] and r["status"] == r["executionStatus"] == "denied" for r in rows)
            assert peer.calls == ["shell-deny"] * turn and [p.name for p in work.iterdir()] == ["source.txt"]
        swift("off", base, root, peer.server_port)


def shell_bundle():
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        swift("on", base, root, peer.server_port)
        with controls.running_owner(base, root):
            task = call("--terminal-approval", "followup", "agent", "real-shell",
                        "shell-deny", "ask")["data"]["id"]
            wait_state(call, task, "waiting_approval")
            with review(root, task) as (p, read, master):
                prompt = read(b"[y/N]")
                assert b"shell_session_run" in prompt and b"builtin printf q23" in prompt
                os.write(master, b"no\n")
                assert p.wait(timeout=9) == 1
            row = wait_state(call, task, "failed")
            assert row["diagnostic"]["status"] == "denied"
            assert journal(root, task)["state"] == "denied"
            record, = call("grant-list", "agent", "history", "tool=shell_session_run")["grants"]
            assert record["status"] == "denied" and record["executionStatus"] == "denied"
            assert not record["allowed"] and "arguments" not in record
            assert peer.calls == ["shell-deny"] and [p.name for p in work.iterdir()] == ["source.txt"]
        swift("off", base, root, peer.server_port)
        log("B09 signed owner shell approval denied; no execution", record)


def shell_requests():
    # 每个任务都需新审阅。只发送拒绝，检查工具没有实际执行，任务选项也没有改变持久偏好。
    assert grants.shell_host(cli)
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        flags = ("--terminal-approval", "--persistent-shell")
        first = ("start", "local", "wire", "q23-shell-start", "shell-deny", "proj")
        second = ("followup", "agent", "q23-shell-follow", "shell-deny", "ask")
        for invalid in (("--persistent-shell", *first), (*flags, "--ptc-only", *first),
                        ("--chat-permissions", "--persistent-shell", *second), (*flags, *second[:-1], "none")):
            call(*invalid, code=64)
        assert not peer.calls
        with controls.running_owner(base, root):
            observed = set()
            for request in (first, second):
                task = call(*flags, *request)["data"]["id"]
                chat = wait_state(call, task, "waiting_approval")["chat_id"]
                with review(root, task) as (p, read, master):
                    prompt = read(b"[y/N]")
                    assert b"shell_session_run" in prompt and b"builtin printf q23" in prompt
                    os.write(master, b"no\n")
                    assert p.wait(timeout=9) == 1
                assert wait_state(call, task, "failed")["diagnostic"]["status"] == "denied"
                event = journal(root, task)
                assert event["state"] == "denied" and event["id"] not in observed
                observed.add(event["id"])
                record, = call("grant-list", chat, "history", "tool=shell_session_run")["grants"]
                assert record["status"] == record["executionStatus"] == "denied"
                assert not record["allowed"] and not record["active"] and "arguments" not in record
                assert call("shell-status", chat) == dict(identity="local", chat=chat, supported=True, enabled=False)
                assert call(*flags, *request)["data"]["id"] == task
                assert call(flags[0], *request, code=1)["data"]["error"] == "request_id_conflict"
        assert peer.calls == ["shell-deny", "shell-deny"]
        assert [p.name for p in work.iterdir()] == ["source.txt"] and (work / "source.txt").read_text() == "owned"
        assert call("permissions", "agent")["mode"] == "agent"
        log("B09 rejected start and followup, no persistent preference or execution", sorted(observed))


def no_helper():
    with run_peer(BusinessPeer) as (base, root, work, call, peer):
        swift("on", base, root, peer.server_port)
        swift("no-helper", base, root, peer.server_port)
        final = peer.wires[-1][2]
        assert "Command executor unavailable" in final["content"] and final["_dunlin_observation"] == "not_executed"
        assert call("grant-list", "agent", "history")["grants"] == []
        assert [p.name for p in work.iterdir()] == ["source.txt"]
        swift("off", base, root, peer.server_port)


if __name__ == "__main__":
    cases = dict(baseline=baseline, existing=existing)
    cases.update(timeout=timeout)
    cases.update(disconnect=disconnect, active=active)
    cases.update(terminal=lambda: grants.run_cases([terminal]), native=lambda: grants.run_cases([grants.native_owner]))
    cases.update({k: (lambda key=k: grants.run_cases([lambda f: terminal(f, key)]))
                  for k in ("idle", "deadline", "cancel", "lost", "early_no")})
    cases.update(ptc=ptc)
    cases.update(buttons=lambda: gui("buttons"), tasks=lambda: gui("tasks"), shell=lambda: gui("shell"), code=lambda: gui("code"))
    cases.update(compare_shell=lambda: grants.run_cases([compare_shell]))
    cases.update(projections=projections, shell_deny=shell_deny, shell_ui=shell_ui, shell_request_deny=shell_request_deny)
    cases.update(shell_bundle=shell_bundle, shell_requests=shell_requests, surface=lambda: gui("surface"), no_helper=no_helper)
    main()
