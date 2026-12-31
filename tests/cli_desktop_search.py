"""隔离桌面身份，核对网页搜索的公开投影、终端确认和凭据生命周期。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import socket
import subprocess
import sys
import tempfile
import termios
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_fixture_sqlite import connect


if not __debug__:
    raise SystemExit("跑凭据夹具时必须开启隔离检查与断言")
cli, library = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:3])
mode = sys.argv[3] if len(sys.argv) == 4 else "offline"
assert mode in ("offline", "fixture", "secret") and len(sys.argv) in (3, 4)
if mode == "fixture":
    assert Path(cli).name == "dunlin-search-fixture"
elif mode == "secret":
    assert sys.platform.startswith("linux") and os.environ.get("DBUS_SESSION_BUS_ADDRESS")
    assert os.environ["Q21_ISOLATED_KEYRING"] == os.environ["DBUS_SESSION_BUS_ADDRESS"]
    assert Path(os.environ["HOME"]).resolve().parent == Path("/tmp")

sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
Load = C.CFUNCTYPE(I, P, S, S, C.POINTER(P))
Save = C.CFUNCTYPE(I, P, S, S, S)


class Vault(C.Structure):
    _fields_ = [("user", P), ("load", Load), ("save", Save)]


class Settings(C.Structure):
    _fields_ = [("revision", C.c_int64), ("enabled", I), ("pending_cleanup", I)]


for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_free", [P], None),
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_bind_identity", [P, S], I),
    ("dc_workspace_request", [P, S], P),
    ("dc_web_search_get_settings", [P, C.POINTER(Settings)], I),
    ("dc_web_search_set_vault", [P, C.POINTER(Vault)], None),
    ("dc_web_search_save_settings", [P, C.c_int64, S], I),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result

show, check = "web-search-show", "web-search-check"
enable, rotate = "web-search-enable", "web-search-key"
disable, clear = "web-search-disable", "web-search-key-clear"
one, two, longest = b"SYNTHETIC-EXA-ONE", b"SYNTHETIC-EXA-TWO", b"X" * 4096


@contextmanager
def opened(root, catalog=False):
    handle = (sdk.dc_identity_open if catalog else sdk.dc_open)(os.fsencode(root))
    assert handle
    try:
        yield handle
    finally:
        (sdk.dc_identity_close if catalog else sdk.dc_close)(handle)


def data(raw):
    assert raw
    try:
        reply = json.loads(C.string_at(raw))
        assert reply["ok"], reply.get("error")
        return reply["data"]
    finally:
        sdk.dc_free(raw)


def identity(handle, op, **fields):
    return data(sdk.dc_identity_request(handle, json.dumps(dict(op=op, **fields)).encode()))


def registry(store, seed=False):
    query = dict(op="config.list")
    if seed:
        provider = dict(id="p", name="PRIVATE_MODEL", protocolName="chat", authentication="bearer",
                        endpoint="http://127.0.0.1:9/PRIVATE_URL", credentialID="PRIVATE_MODEL",
                        credentialRevision=7)
        query = dict(op="config.save", providers=[provider], models=[], revision=0)
    return data(sdk.dc_workspace_request(store, json.dumps(query).encode()))


def settings(store):
    row = Settings()
    assert sdk.dc_web_search_get_settings(store, C.byref(row))
    return row.revision, row.enabled, row.pending_cleanup


def public(result, rev, enabled, pending=False, credential="not_checked"):
    assert result == dict(engine="exa", revision=rev, enabled=enabled, pending_cleanup=pending,
                          credential=credential, connection="not_tested")
    assert type(result["revision"]) is int and result["enabled"] is enabled
    assert result["pending_cleanup"] is pending


def command(root, args, who):
    return [cli, "--json", "--desktop-data", str(root)] + (
        ["--identity", who] if who else []) + list(args)


def environment(root, fault=""):
    home = str(root.parent)
    env = dict(HOME=home, CFFIXED_USER_HOME=home, TMPDIR=home, PATH=os.environ["PATH"],
               XDG_DATA_HOME=home, XDG_CONFIG_HOME=home, XDG_CACHE_HOME=home,
               LANG="en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8", NO_PROXY="127.0.0.1")
    if mode == "fixture":
        env.update(DUNLIN_TEST_SEARCH_SLOTS=str(root.parent / "slots"), DUNLIN_TEST_SEARCH_FAULT=fault)
    if mode == "secret":
        env["DBUS_SESSION_BUS_ADDRESS"] = os.environ["DBUS_SESSION_BUS_ADDRESS"]
    return env


def decode(root, raw, screen, actual, code):
    for text in (b"SYNTHETIC-EXA", b"X" * 32, b"PRIVATE_MODEL", b"PRIVATE_URL", b"PRIVATE_ERROR",
                 b"exa:", b"credentialID", b"credentialRevision", os.fsencode(root)):
        assert text not in raw + screen, "private data in output"
    assert actual == code, (actual, code, raw[:200], screen[:140])
    if not raw:
        assert code == 64 and screen
        return
    assert len(raw.splitlines()) == 1
    value = json.loads(raw)
    if code:
        assert set(value) == {"status", "text"} and value["status"] == "error" and value["text"]
    return value


def run(root, *args, code=0, who="local", fault=""):
    p = subprocess.run(command(root, args, who), cwd=root.parent, env=environment(root, fault),
                       input=b"yes\nSYNTHETIC-EXA-PIPE\n", stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=18)
    return decode(root, p.stdout, p.stderr, p.returncode, code)


def terminal(root, rev, action, code, answer=b"yes", key=None, who="local", fault="", change=None,
             before_confirm=None):
    # 只回答这里的配置确认，不发送任务、执行工具或处理模型审批。
    master, slave = pty.openpty()
    previous = termios.tcgetattr(slave)
    screen = bytearray()
    try:
        args = command(root, ["--revision", str(rev), action], who)
        with subprocess.Popen(args, stdin=slave, stderr=slave, stdout=subprocess.PIPE,
                              cwd=root.parent, env=environment(root, fault)) as p:
            def until(marker):
                deadline = time.monotonic() + 15
                while marker not in screen:
                    remaining = deadline - time.monotonic()
                    assert remaining > 0 and master in select.select([master, p.stdout], [], [], remaining)[0], (
                        action, p.poll())
                    screen.extend(os.read(master, 4096))
            try:
                if answer is not None:
                    until(b"[y/N]")
                    assert who.encode() in screen and ("revision %d" % rev).encode() in screen
                    assert b"Exa" in screen and (b"remove" if action in (disable, clear) else b"enable") in screen
                    if before_confirm:
                        before_confirm()
                    os.write(master, answer + b"\n")
                if key is not None:
                    until(b"hidden, Enter to save")
                    assert not (termios.tcgetattr(slave)[3] & termios.ECHO)
                    if change:
                        change()
                    for start in range(0, len(key) + 1, 256):
                        part = (key + b"\n")[start:start + 256]
                        assert os.write(master, part) == len(part)
                raw = p.communicate(timeout=18)[0]
                while select.select([master], [], [], 0)[0]:
                    screen.extend(os.read(master, 4096))
                assert termios.tcgetattr(slave) == previous
                if answer is None:
                    assert b"[y/N]" not in screen
                if key is None:
                    assert b"hidden, Enter to save" not in screen
                return decode(root, raw, bytes(screen), p.returncode, code)
            finally:
                if p.poll() is None:
                    p.kill()
    finally:
        os.close(master)
        os.close(slave)


def sql(root, statement):
    # 保持 SDK 的连接到最后，防止外部 SQLite 关闭时清掉 WAL 辅助文件。
    # 另读会话，确认后面的拒绝不是整个只读域已失效。
    with opened(root), closing(connect(root / "conversations.sqlite")) as db, db:
        db.execute(statement)
    assert run(root, "sessions")["identity"] == "local"


def policy(store, root, enabled):
    # 只复用回环模型和 C 宿主类型。配置无需授权，工具提议则一律拒绝。
    # 即使授权边界回退，加载回调也拿不到任何密钥，不能发起外部请求。
    import desktop_web_search as web
    desktop = web.Desktop(library)
    denied, loads = [], []

    @Load
    def unavailable(_, directory, ref, output):
        loads.append(1)
        return 0

    @web.Approve
    def reject(_, tool, raw):
        denied.append((tool, json.loads(raw)))
        return 0

    web.allow = False
    web.hooks = web.Hooks(None, web.observe, reject, web.cancelled)
    work = root.parent / ("work-" + root.name)
    work.mkdir(mode=0o700, exist_ok=True)
    vault = Vault(None, unavailable, Save())
    sdk.dc_web_search_set_vault(store, C.byref(vault))
    worker = desktop.lib.dc_open_agent_worker(store)
    assert worker
    try:
        with web.Server(("127.0.0.1", 0), web.Model) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                args = {"queries": ["local fixture"]}
                for access in ("noTools", "readOnly", "ask"):
                    prompt = "%s-%d-%s" % (root.name, enabled, access)
                    visible = enabled and access == "ask"
                    assert desktop.lib.dc_add_chat(worker, prompt.encode(), prompt.encode(), os.fsencode(work))
                    if visible:
                        web.proposals[prompt] = ("web_search", args)
                    config = dict(base_url="http://127.0.0.1:%d/v1" % server.server_port,
                                  model="owned", protocol="chat", stream=False, desktop_tools=access)
                    result = desktop.run(worker, prompt, config, prompt)
                    assert result["status"] == ("denied" if visible else "completed"), result["status"]
                    assert ("web_search" in web.tools(prompt)) == visible
                    assert len(web.requests[prompt]) == 1
                    assert "SYNTHETIC-EXA" not in json.dumps(web.requests[prompt])
                assert denied == ([(b"web_search", args)] if enabled else [])
                assert not loads
            finally:
                server.shutdown()
    finally:
        sdk.dc_close(worker)
        sdk.dc_web_search_set_vault(store, None)
    print("PASS loopback Agent, noTools/readOnly hidden, ask denial before vault access, enabled =", enabled)


def basic(base):
    root = base / "data"
    root.mkdir(mode=0o700)
    help_text = run(root, "--help")["help"]
    for name in (show, check, enable, rotate, disable, clear):
        assert name in help_text
        run(root, "--stdin", name, code=64)
        run(root, name, "SYNTHETIC-EXA-ARG", code=64)
    run(root, show, who=None, code=64)
    for args in [(enable,), (clear,), ("--revision", "0", show), ("--revision", "1", check),
                 ("--revision", "9223372036854775807", enable), ("--revision", "0", disable),
                 ("--revision", "0", enable), ("--revision", "0", "--stdin", rotate),
                 ("--revision", "0", rotate, "SYNTHETIC-EXA-ARG"), ("--model", "PRIVATE_MODEL", show),
                 ("--terminal-approval", check), ("--permissions", "full-access", show),
                 ("--require-tool", "web_search", show), ("web-search-run", "PRIVATE_URL"),
                 ("web-search-set", "endpoint", "PRIVATE_URL"), ("web-search-query",),
                 ("web-search-sql", "select 1"), ("web-search-call", '{"op":"config.list"}')]:
        run(root, *args, code=64)
    assert not list(root.iterdir())
    print("PASS help, explicit identity, revision, no arguments, pipes, tools, raw requests or mixed options")
    with opened(root, True) as catalog, opened(root) as store:
        assert identity(catalog, "list")[0]["id"] == "local"
        run(root, show, code=69)
        assert sdk.dc_bind_identity(store, b"local")
        public(run(root, show), 0, False)
        public(run(root, check), 0, False, credential="disabled")
        run(root, show, who="other", code=69)
        terminal(root, 0, enable, 1, answer=b"no")
        terminal(root, 0, disable, 1, answer=None)
        terminal(root, 1, rotate, 69, answer=None)
        assert settings(store) == (0, 0, 0)
        # 通过同一 SDK 产生启用、停用和待清理状态。默认验收不读取任何系统密钥。
        calls = []

        @Save
        def save(_, directory, ref, value):
            calls.append((directory, ref, value is not None))
            return int(value == one)

        vault = Vault(None, Load(), save)
        sdk.dc_web_search_set_vault(store, C.byref(vault))
        assert sdk.dc_web_search_save_settings(store, 0, one) == 1
        public(run(root, show), 1, True)
        terminal(root, 1, clear, 1, answer=b"n")
        assert settings(store) == (1, 1, 0)
        policy(store, root, True)
        sdk.dc_web_search_set_vault(store, C.byref(vault))
        assert sdk.dc_web_search_save_settings(store, 1, None) == 1
        public(run(root, show), 2, False, True)
        public(run(root, check), 2, False, True, "disabled")
        assert settings(store) == (2, 0, 1)
        policy(store, root, False)
        assert calls == [(os.fsencode(root), binding(root, 1).encode(), setting) for setting in (True, False)]
    print("PASS concurrent desktop writer and catalog, bound principal, SDK state, cancellation and pending cleanup")
    other = base / "foreign"
    other.mkdir(mode=0o700)
    with opened(other, True), opened(other) as store:
        assert sdk.dc_bind_identity(store, b"other")
        run(other, show, code=69)
        run(other, check, code=69)
        terminal(other, 0, enable, 69, answer=None)
    if sys.platform == "darwin":
        (root / "guest.locked").touch()
        run(root, show, code=69)
        (root / "guest.locked").unlink()
        public(run(root, show), 2, False, True)
    for rev, enabled in [(-1, 0), (0, 1), (2, 2)]:
        sql(root, "UPDATE web_search_settings SET revision=%d,enabled=%d" % (rev, enabled))
        run(root, show, code=1)
        run(root, check, code=1)
    sql(root, "DELETE FROM web_search_settings")
    run(root, show, code=1)
    print("PASS foreign owner, missing settings and malformed metadata fail closed")


def binding(directory, revision):
    return "exa:%s:%d" % (hashlib.sha256(os.fsencode(directory)).hexdigest(), revision)


def stale_check(root, update):
    # 夹具卡在静默读取的返回处，另一命令完成换版后才放行旧结果。
    parent, child = socket.socketpair()
    with parent, child:
        parent.settimeout(15)
        env = environment(root, "hold")
        env["DUNLIN_TEST_SEARCH_CHANNEL"] = str(child.fileno())
        with subprocess.Popen(command(root, [check], "local"), pass_fds=(child.fileno(),), env=env,
                              cwd=root.parent, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as p:
            try:
                assert parent.recv(1) == b"R"
                update()
                parent.sendall(b"C")
                raw, screen = p.communicate(timeout=15)
                decode(root, raw, screen, p.returncode, 1)
            finally:
                if p.poll() is None:
                    p.kill()


def exercise(base):
    root, slots = base / "profiles", base / "slots"
    root.mkdir(mode=0o700)
    slots.mkdir(mode=0o700)
    with opened(root, True) as catalog, opened(root) as store:
        assert sdk.dc_bind_identity(store, b"local")
        registry(store, True)
        saved = registry(store)
        assert saved["providers"][0]["credentialID"] == "PRIVATE_MODEL"
        rows = identity(catalog, "create", id="other", name="Other", kind="person", members=[])
        other = Path(next(row["directory"] for row in rows if row["id"] == "other"))
        with opened(other) as peer:
            assert sdk.dc_bind_identity(peer, b"other")

    def switch(who):
        with opened(root, True) as catalog:
            row, = [r for r in identity(catalog, "list") if r["id"] == who]
            identity(catalog, "select", id=who, epoch=row["epoch"])

    def assert_slots(expected):
        if mode == "fixture":
            actual = {p.name: p.read_bytes() for p in slots.iterdir() if p.name != "events"}
            assert actual == expected

    # 独立编译本模块时可能尚无偏好设置路由，合并命令须核对两处投影和各自的版本号。
    has_prefs = "settings-show web-search" in run(root, "--help")["help"]

    def prefs(rev, enabled, pending=False):
        if has_prefs:
            assert run(root, "settings-show", "web-search") == dict(
                identity="local", revision=saved["revision"],
                webSearch=dict(revision=rev, enabled=enabled, pendingCleanup=pending))

    prefs(0, False)
    if mode == "fixture":
        terminal(root, 0, enable, 1, fault="no-group")
    for invalid in (b"", b"\x03", b"\x04", b"a b", b"bad\x00token", longest + b"X"):
        terminal(root, 0, enable, 1, key=invalid)
    with opened(root, True):
        terminal(root, 0, enable, 69, key=one)
    with opened(root):
        terminal(root, 0, enable, 69, key=one)
    terminal(root, 0, enable, 69, before_confirm=lambda: switch("other"))
    switch("local")
    terminal(root, 0, enable, 69, key=one, change=lambda: switch("other"))
    run(root, show, code=69)
    public(run(root, show, who="other"), 0, False)
    switch("local")
    assert_slots({})
    public(run(root, show), 0, False)
    print("PASS private terminal channel, invalid input, both leases and identity change while awaiting input")
    public(terminal(root, 0, enable, 0, key=one), 1, True)
    first = binding(root, 1)
    assert_slots({first: b"1"})
    with opened(root, True), opened(root) as store:
        assert settings(store) == (1, 1, 0)
        if mode == "fixture":
            events = (slots / "events").read_bytes()
        prefs(1, True)
        public(run(root, show), 1, True)
        if mode == "fixture":
            assert (slots / "events").read_bytes() == events
        public(run(root, check), 1, True, credential="available")
        if mode == "fixture":
            assert (slots / "events").read_bytes() == events + b"GL"
        policy(store, root, True)
    terminal(root, 0, disable, 69, answer=None)
    terminal(root, 1, clear, 1, answer=b"no")
    if mode == "fixture":
        for fault in ("locked", "invalid", "no-group", "missing"):
            run(root, check, code=1, fault=fault)
        for fault in ("save", "mismatch", "locked"):
            terminal(root, 1, rotate, 1, key=two, fault=fault)
            assert_slots({first: b"1"})
            public(run(root, check), 1, True, credential="available")
        sql(root, "CREATE TRIGGER fail_save BEFORE UPDATE ON web_search_settings "
                  "BEGIN SELECT RAISE(ABORT,'PRIVATE_ERROR'); END")
        public(run(root, check), 1, True, credential="available")
        terminal(root, 1, rotate, 1, key=two)
        sql(root, "DROP TRIGGER fail_save")
        assert_slots({first: b"1"})
        public(run(root, check), 1, True, credential="available")
        print("PASS no key lookup on show, silent local check, missing entitlement, vault faults and SQL rollback")

    def competing_update():
        public(terminal(root, 1, rotate, 0, key=two), 2, True)

    def delayed_writer():
        terminal(root, 1, rotate, 69, key=one, change=competing_update)

    if mode == "fixture":
        stale_check(root, delayed_writer)
        print("PASS old local check refused when a new credential was published mid-read")
    else:
        delayed_writer()
    public(run(root, check), 2, True, credential="available")
    second, peer_first = binding(root, 2), binding(other, 1)
    assert_slots({second: b"2"})
    switch("other")
    public(run(root, check, who="other"), 0, False, credential="disabled")
    public(terminal(root, 0, enable, 0, key=one, who="other"), 1, True)
    assert_slots({second: b"2", peer_first: b"1"})
    public(terminal(root, 1, clear, 0, who="other"), 2, False)
    assert_slots({second: b"2"})
    switch("local")
    public(run(root, check), 2, True, credential="available")
    print("PASS concurrent rotation wins once, separate identity bindings and explicit key removal")
    pending = mode == "fixture"
    public(terminal(root, 2, rotate, 0, key=longest, fault="remove"), 3, True, pending)
    assert_slots({second: b"2", binding(root, 3): b"3"})
    public(run(root, check), 3, True, pending, "available")
    public(terminal(root, 3, disable, 0, fault="retained"), 4, False, pending)
    assert_slots({second: b"2", binding(root, 3): b"3"})
    public(run(root, check), 4, False, pending, "disabled")
    prefs(4, False, pending)
    if pending:
        public(terminal(root, 4, clear, 0), 5, False)
        prefs(5, False)
        assert_slots({})
    with opened(root) as store:
        assert settings(store) == (5 if pending else 4, 0, 0)
        assert registry(store) == saved
        policy(store, root, False)
    print("PASS separate model credential reference and unchanged registry")
    if has_prefs:
        print("PASS settings-show web-search public fields agree with dedicated search revision")
    print("PASS 4096-byte key, disable, cold SDK readback, cleanup retry after retained credentials =", pending)


if __name__ == "__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="dl-search-") as temp:
        base = Path(temp).resolve()
        basic(base)
        if mode != "offline":
            exercise(base)
        for path in base.rglob("*"):
            if path.is_file() and not path.is_symlink():
                raw = path.read_bytes()
                assert b"SYNTHETIC-EXA-" not in raw and longest not in raw
        print("PASS no key material in output or persisted desktop data, mode", mode)
