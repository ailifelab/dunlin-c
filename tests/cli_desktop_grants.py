"""仅用隔离的合成身份、授权与本地套接字，核对真实 Command 和桌面 SDK。参数为 CLI SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import plistlib
import pty
import select
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_fixture_sqlite import connect as fixture_connect

cli, library = [str(Path(arg).resolve(strict=True)) for arg in sys.argv[1:3]]
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P),
    ("dc_close", [P], None), ("dc_bind_identity", [P, S], I),
    ("dc_free", [P], None), ("dc_add_chat", [P, S, S, S], I),
    ("dc_workspace_request", [P, S], P), ("dc_read_identity_view", [S, S, S], P),
    ("dc_remote_account_record", [P, S, S, S, S, C.c_int64], I),
):
    getattr(sdk, name).argtypes, getattr(sdk, name).restype = args, result


def data(raw):
    assert raw
    try:
        answer = json.loads(C.string_at(raw))
        assert answer["ok"], answer.get("error")
        return answer.get("data")
    finally:
        sdk.dc_free(raw)


def encode(value):
    return json.dumps(value, separators=(",", ":")).encode()


def redacted(output):
    for marker in (b"PRIVATE", b"private-route", b"not-a-secret", b"127.0.0.1", b'"arguments":',
                   b'"scope":"account-', b'"argsHash"', b"approvedBy", b'"op":', b'"token":', b"endpoint"):
        assert marker not in output, (marker, output[:90])


class Fixture:
    def __init__(self, base):
        self.base = base
        self.auxiliary = None
        self.root = base / "d"
        self.root.mkdir(mode=0o700)
        self.env = {k: os.environ[k] for k in ("LANG", "PATH", "LC_ALL", "DYLD_LIBRARY_PATH",
                                               "LD_LIBRARY_PATH") if k in os.environ}
        # 本组逐字核对英语确认提示。macOS 的桌面语言可能独立于终端区域设置。
        if sys.platform == "darwin":
            self.env["DUNLIN_LANGUAGE"] = "en"
        for key in ("HOME", "CFFIXED_USER_HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"):
            directory = base / key
            directory.mkdir(mode=0o700)
            self.env[key] = str(directory)

    @contextmanager
    def writer(self, bind=True):
        catalog = sdk.dc_identity_open(os.fsencode(self.root))
        store = sdk.dc_open(os.fsencode(self.root))
        try:
            assert catalog and store
            if bind:
                assert sdk.dc_bind_identity(store, b"local")
            yield catalog, store
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)

    @contextmanager
    def sql(self):
        # 另进程读写合成记录，避免 Python 的 SQLite 释放 SDK 连接持有的文件锁。
        # 最后关闭的 Python 连接会移除 WAL，保留至用例结束。每段注入都独立提交。
        if not self.auxiliary:
            self.auxiliary = fixture_connect(self.root / "conversations.sqlite")
        with self.auxiliary as db:
            yield db

    def close(self):
        if self.auxiliary:
            self.auxiliary.close()

    def view(self, op, **fields):
        return data(sdk.dc_read_identity_view(os.fsencode(self.root), b"local", encode(dict(op=op, **fields))))

    def command(self, args, identity):
        return [cli, "--desktop-data", str(self.root), "--json"] + (
            ["--identity", identity] if identity else []) + list(map(str, args))

    def check(self, args, actual, code, raw, stderr):
        redacted(raw + stderr)
        assert actual == code, (args, actual, code, raw[:240], stderr[:160])
        assert len(raw.splitlines()) == 1, (args, raw[:120])
        obj = json.loads(raw)
        assert isinstance(obj, dict)
        if code:
            assert obj.get("status") == "error", (args, obj)
        else:
            assert obj.get("identity") == "local"
        return obj

    def call(self, *args, code=0, identity="local", body=b""):
        p = subprocess.run(self.command(args, identity), input=body, cwd=self.base, env=self.env,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        return self.check(args, p.returncode, code, p.stdout, p.stderr)

    def review(self, *args, word, code=0, during=None):
        # 只确认本测试创建的撤销或设置，绝不批准模型提案。测试不读取主机的系统授权或凭据。
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(self.command(args, "local"), stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE, cwd=self.base, env=self.env) as p:
                shown = b""
                try:
                    for index, reply in enumerate(word if isinstance(word, tuple) else (word,)):
                        while shown.count(b"to confirm [cancel]") <= index:
                            ready, _, _ = select.select([master, p.stdout], [], [], 15)
                            assert master in ready, (args, p.poll(), shown[:120])
                            shown += os.read(master, 4096)
                        assert shown.count(b"Identity local, chat ") == index + 1
                        redacted(shown)
                        if during:
                            during()
                        os.write(master, reply.encode() + b"\n")
                    stdout, _ = p.communicate(timeout=25)
                    return self.check(args, p.returncode, code, stdout, shown)
                finally:
                    if p.poll() is None:
                        p.kill()
                        p.wait()
        finally:
            os.close(master)
            os.close(slave)


def chats(store):
    for chat in (b"a", b"b"):
        assert sdk.dc_add_chat(store, chat, b"PRIVATE-title", b"")


def issue(store, lease, chat=b"a"):
    assert sdk.dc_remote_account_record(store, lease.encode(), chat, b"PRIVATE-label",
                                        b"https://example.invalid/private-route", int(time.time()) + 7200)


def tool(db, key, chat, name, status, arguments="PRIVATE"):
    allowed = int(status in ("expired", "issued_once"))
    digest = hashlib.sha256(arguments.encode()).hexdigest()
    db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,allowed,started) VALUES(?,?,?,?,?,?,?,?)",
               (key, chat, name, arguments, digest, status, allowed, 1700000000 + key))


def lease(db, name, chat, state, protocol="oauth-revocation", generation=0, owner="local"):
    db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state,generation)"
               " VALUES (?,?,?,?,?,?,?,?,?,?)",
               (name, owner, chat, protocol, "PRIVATE-resource", "account-PRIVATE", 1700000000, 1700000600,
                state, generation))


def inputs(f):
    with f.writer(bind=False) as (_, s):
        chats(s)
        f.call("grant-list", "a", "history", code=69)
        assert sdk.dc_bind_identity(s, b"local")
        for name in ("grant-list", "grant-show", "grant-revoke", "grant-platform", "grant-platform-show", "grant-attempts",
                     "grant-stop-local", "grant-revoke-account", "grant-revoke-batch", "permission-paths", "permission-path-audit",
                     "permission-revoke-paths", "shell-set", "shell-clear", "shell-status"):
            f.call(name, code=64)
        for args in (("grant-list", "", "active"), ("grant-list", "a", "all"),
                     ("grant-list", "a", "active", "1", "op=PRIVATE"),
                     ("grant-list", "a", "active", "tool=exec", "tool=shell"),
                     ("grant-list", "a", "active", "status=PRIVATE"),
                     ("grant-list", "a", "history", "originKind=PRIVATE"),
                     ("grant-list", "a", "history", "executionStatus=PRIVATE"),
                     ("grant-list", "a", "history", "tool=" + "x" * 257),
                     ("grant-platform", "a", "9223372036854775808"), ("grant-platform", "a", "-1"),
                     ("grant-attempts", "a", ""), ("grant-revoke", "a", "0"),
                     ("grant-show", "a", "+1"), ("grant-show", "@all", "1"),
                     ("grant-platform-show", "a", "../PRIVATE"), ("grant-stop-local", "a", "id"),
                     ("--revision", "9223372036854775807", "grant-stop-local", "a", "id"),
                     ("--revision", "0", "grant-platform", "a"), ("permission-allow", "a", "PRIVATE"),
                     ("permission-path-audit", "a", "0"), ("shell-set", "a", "yes"),
                     ("grant-sql", "PRIVATE"), ("grant-revoke-account", "a", "id", "PRIVATE"),
                     ("--stdin", "permission-paths", "a"), ("--stdin", "shell-status", "a"),
                     ("--config", "file", "grant-platform", "a"), ("--permissions", "agent", "grant-show", "a", 1)):
            f.call(*args, code=64, body=b"PRIVATE")
        f.call("grant-list", "a", "active", identity=None, code=64)
        f.call("grant-list", "a", "active", identity="other", code=69)
        f.call("grant-list", "missing", "active", code=1)
        f.call("grant-platform", "missing", code=1)
        f.call("grant-show", "a", 2, code=1)
        f.call("permission-path-audit", "missing", code=1)
        f.call("shell-status", "missing", code=1)
        assert f.call("permissions", "a")["mode"] == "request"
        assert f.call("grants", "a")["grants"] == []
    print("PASS binding, usage, option conflicts, unknown chat, exact IDs, legacy reads")


def records(f):
    with f.writer() as (_, s):
        chats(s)
        with f.sql() as db:
            for i in range(1, 53):
                tool(db, i, "a", "PRIVATE-tool", "expired")
            tool(db, 53, "a", "temporary_path_access", "denied",
                 json.dumps(dict(path="/PRIVATE", scope="directory", access="readWrite", extra="PRIVATE")))
            tool(db, 54, "b", "temporary_path_access", "interrupted",
                 json.dumps(dict(path="/PRIVATE-file", scope="file", access="read")))
            tool(db, 55, "a", "write_file", "awaiting")
            tool(db, 56, "b", "read_file", "issued_once")
            db.execute("INSERT INTO grant_decision_audit VALUES (52,'manual',1700000001,'PRIVATE-user')")
            for i in range(1, 207):
                lease(db, "item-%d" % i, "a", "expired")
            lease(db, "system-camera", "b", "active", "macos-tcc")
            lease(db, "foreign", "a", "expired", owner="other")
            lease(db, "deleted-lease", "deleted", "needs_user", generation=2)
            db.executemany("INSERT INTO capability_revoke_attempts VALUES ('deleted-lease',?,?,?)",
                           [(1, 1700000031, "retry"), (2, 1700000032, "needs_user")])
        active = f.call("grant-list", "@all", "active")["grants"]
        assert [(r["chat"], r["id"], r["active"]) for r in active] == [("b", 56, True), ("a", 55, True)]
        assert f.call("grant-list", "a", "active")["grants"] == [active[1]]
        first = f.call("grant-list", "a", "history")
        second = f.call("grant-list", "a", "history", first["next_before"])
        assert first["has_more"] and not second["has_more"]
        assert [r["id"] for r in first["grants"] + second["grants"]] == list(range(53, 0, -1))
        assert f.call("grant-list", "a", "history", "status=denied", "tool=temporary_path_access",
                      "originKind=unrecorded", "executionStatus=unrecorded")["grants"] == first["grants"][:1]
        record = f.call("grant-show", "a", 52)
        assert record["via"] == "manual" and record["tool"] == "other" and not record["active"]
        assert record["firstApprovedAt"] == 1700000001 and record["allowed"]
        assert f.call("grant-revoke", "a", 52) == dict(record, state="already_inactive", externalEffects="not_reverted")
        assert f.call("grant-revoke", "a", 52)["state"] == "already_inactive"
        f.call("grant-revoke", "a", 56, code=1)
        f.call("grant-show", "b", 52, code=1)
        f.call("grant-revoke", "a", 55, code=64, body=b"revoke\n")
        f.review("grant-revoke", "a", 55, word="no", code=1)
        f.review("grant-revoke", "a", 55, word="revoke", code=69)
        for chat, scope, access in (("a", "directory", "readWrite"), ("b", "file", "read")):
            only, = f.call("permission-path-audit", chat)["grants"]
            assert only["scope"] == scope and only["access"] == access and only["chat"] == chat
        f.call("permission-paths", "a", code=69)
        f.call("permission-revoke-paths", "a", code=64, body=b"revoke\n")
        f.review("permission-revoke-paths", "a", word="revoke", code=69)
        pages, cursor = [], []
        while True:
            answer = f.call("grant-platform", "a", *cursor)
            pages.extend(r["id"] for r in answer["leases"])
            if not answer["has_more"]:
                assert answer["next_before"] == 0
                break
            cursor = [answer["next_before"]]
        assert pages == ["item-%d" % i for i in range(206, 0, -1)]
        assert f.call("grant-platform-show", "a", "item-1")["generation"] == 0
        f.call("grant-platform-show", "a", "foreign", code=1)
        f.call("grant-platform-show", "b", "item-1", code=1)
        f.call("grant-attempts", "b", "deleted-lease", code=1)
        history = f.call("grant-attempts", "deleted", "deleted-lease")
        assert [r["generation"] for r in history["attempts"]] == [2, 1]
        system = f.call("grant-platform-show", "b", "system-camera")
        assert system["state"] == "active" and not system["localActive"] and "Privacy" in system["manage"]
        f.call("--revision", "0", "grant-stop-local", "b", "system-camera", code=1)
        f.call("--revision", "0", "grant-revoke-account", "b", "system-camera", code=1)
        assert f.view("grants.platform.page", id="system-camera")["items"][0]["state"] == "active"
        assert [r["id"] for r in f.view("grants.list", scope="active")] == [56, 55]
        print("PASS dual writer leases, scoped tool decisions, path audit, 206 leases, attempts, private fields, no OS changes")


def accounts(f):
    command = ("--revision", 0, "grant-stop-local", "a", "lease")
    with f.writer() as (_, s):
        chats(s)
        issue(s, "lease")
        assert f.call("grant-platform-show", "a", "lease")["localActive"]
        f.call(*command, code=64, body=b"stop\n")
        f.call("--revision", 1, "grant-stop-local", "a", "lease", code=1)
        f.call("--revision", 0, "grant-stop-local", "b", "lease", code=1)
        f.review(*command, word="stop", code=69)
        f.review(*command, word="yes", code=1)
        f.call("--revision", 0, "grant-revoke-account", "a", "lease", code=1)
        account = "a7171ce7-2b4a-41fa-a7d0-003b1298425e"
        issue(s, account)
        f.review("--revision", 0, "grant-revoke-account", "a", account, word="no", code=1)
        assert not f.call("grant-attempts", "a", account)["attempts"]
        assert not f.call("grant-attempts", "a", "lease")["attempts"]
    with f.sql() as db:
        # 全库返回上限为两百条，目标必须按聊天和 ID 重新读取。
        db.executemany("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state) "
                       "VALUES(?,'local','b','oauth-revocation','PRIVATE','PRIVATE',?,?, 'expired')",
                       [("later-%d" % i, int(time.time()) + 10, int(time.time()) + 60) for i in range(204)])
        lease(db, "unsettled", "b", "revoking", generation=1)
        lease(db, "unsure", "b", "unknown", generation=1)
        lease(db, "done", "b", "revoked", generation=2)
        lease(db, "foreign", "b", "active", owner="other")
        lease(db, "broken", "b", "active")
        db.execute("UPDATE capability_leases SET expires=started WHERE id='broken'")
        tool(db, 91, "b", "temporary_path_access", "awaiting")
    f.call("--revision", 0, "grant-stop-local", "b", "broken", code=1)
    f.call("grant-platform-show", "b", "broken", code=1)
    f.call("grant-platform-show", "b", "done", code=1)
    for key, generation in (("unsettled", 1), ("unsure", 1), ("done", 2)):
        f.call("--revision", generation, "grant-stop-local", "b", key, code=1)
        f.call("--revision", generation, "grant-revoke-account", "b", key, code=1)
    f.review(*command, word="stop", code=69)
    assert f.call("grant-show", "b", 91)["status"] == "awaiting"
    with f.sql() as db:
        db.execute("UPDATE grant_records SET status='denied' WHERE id=91")
    f.review(*command, word="stop", code=69)
    assert f.call("grant-platform-show", "b", "unsettled")["state"] == "revoking"
    assert f.call("grant-platform-show", "a", "lease")["localActive"]
    with f.sql() as db:
        db.execute("UPDATE capability_leases SET state='unknown' WHERE id='unsettled'")
    outcome = f.review(*command, word="stop")
    assert outcome["state"] == "needs_user" and outcome["generation"] == 1 and outcome["localOnly"]
    assert not outcome["localActive"] and not outcome["remoteConfirmed"]
    assert outcome["attempts"][0]["generation"] == 1 and outcome["attempts"][0]["state"] == "needs_user"
    assert outcome == dict(f.call("grant-attempts", "a", "lease"), localOnly=True)
    assert f.call("grant-platform-show", "a", account)["localActive"]
    f.call(*command, code=1)
    f.call("--revision", 0, "grant-revoke-account", "a", "lease", code=1)
    assert len(f.view("grants.platform.attempts", id="lease")) == 1
    with f.sql() as db:
        assert db.execute("SELECT count(*) FROM capability_revoke_attempts WHERE lease='lease'").fetchone() == (1,)
        assert db.execute("SELECT count(*) FROM capability_leases WHERE state='expired'").fetchone() == (204,)
        assert db.execute("SELECT id FROM capability_leases WHERE state='active' ORDER BY id").fetchall() == [
            (account,), ("broken",), ("foreign",)]
        db.execute("CREATE TRIGGER fault BEFORE UPDATE ON capability_leases WHEN NEW.id='lease' "
                   "BEGIN SELECT RAISE(ABORT,'PRIVATE storage failure'); END")
    f.review("--revision", 1, "grant-stop-local", "a", "lease", word="stop", code=1)
    assert f.call("grant-attempts", "a", "lease") == {k: v for k, v in outcome.items() if k != "localOnly"}
    print("PASS exact local OAuth stop beyond 200, owner lock, stale and corrupt records, unknown effects, "
          "other active leases and foreign principal preserved, rollback")


def changes(f):
    with f.writer() as (_, s):
        chats(s)
        issue(s, "target")
    command = ("--revision", 0, "grant-stop-local", "a", "target")

    def change_scope():
        with f.sql() as db:
            db.execute("UPDATE capability_leases SET scope='PRIVATE-altered' WHERE id='target'")

    def change_identity():
        catalog = sdk.dc_identity_open(os.fsencode(f.root))
        assert catalog
        try:
            other = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other",
                                                                      name="Other", kind="person", members=[]))))
            selected = next(row for row in other if row["id"] == "other")
            second = sdk.dc_open(os.fsencode(selected["directory"]))
            assert second
            try:
                assert sdk.dc_bind_identity(second, b"other")
                data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=selected["epoch"]))))
            finally:
                sdk.dc_close(second)
        finally:
            sdk.dc_identity_close(catalog)

    f.review(*command, word="stop", during=change_scope, code=1)
    assert f.call("grant-platform-show", "a", "target")["localActive"]
    f.review(*command, word="stop", during=change_identity, code=69)
    f.call("grant-attempts", "a", "target", code=69)
    assert f.view("grants.platform.attempts", id="target") == []
    assert f.view("grants.platform.page", id="target")["items"][0]["state"] == "active"
    print("PASS altered lease and selected identity during confirmation, no lock held while prompting, no attempted write")


def shell_host(executable):
    # 预期只来自实际启动宿主及磁盘签名。SDK 随当前进程运行，不能借用动态库所在应用的助手。
    if sys.platform != "darwin":
        return sys.platform.startswith("linux")
    path = Path(executable).resolve(strict=True)
    if path.parts[-3:-1] != ("Contents", "MacOS") or path.parents[2].suffix != ".app":
        return False
    app = path.parents[2]
    nested = "Contents/Helpers/Dunlin Command.app"
    if app.parts[-3:] == Path(nested).parts and path.name == "dunlin":
        app = app.parents[2]
    contents = app / "Contents"
    helper = contents / "Helpers/Dunlin Project Command.app"
    runner = helper / "Contents/MacOS/dunlin-project-command"
    supervisor = runner.with_name("dunlin-project-command-supervisor")
    if not all(p.is_file() and p.resolve() == p and os.access(p, os.X_OK) for p in (runner, supervisor)):
        return False

    def signature(target, identifiers):
        if not target.exists() or target.resolve() != target:
            return None
        result = subprocess.run(["/usr/bin/codesign", "-dv", "--verbose=4", target],
                                capture_output=True, text=True, timeout=20)
        fields = dict(line.split("=", 1) for line in result.stderr.splitlines() if "=" in line)
        if result.returncode or fields.get("Identifier") not in identifiers:
            return None
        adhoc = fields.get("Signature") == "adhoc"
        team = fields.get("TeamIdentifier")
        if not adhoc and team in (None, "not set", ""):
            return None
        flags = [] if adhoc else ["-R=anchor apple generic"]
        check = subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", *flags, target],
                               capture_output=True, timeout=30)
        if check.returncode:
            return None
        return "adhoc" if adhoc else team

    signer = signature(app, ("org.dunlin.desktop", "org.dunlin.desktop.acceptance"))
    if not signer:
        return False
    if path.name == "dunlin":
        # 随包启动器转到内嵌 Command，直接传入内嵌程序时也要检查它与外包的签名关系。
        if path.parents[2] == app and signature(path, ("org.dunlin.desktop.command",)) != signer:
            return False
        command = app / nested
        if command.exists() and signature(command, ("org.dunlin.command",)) != signer:
            return False
    elif plistlib.loads((contents / "Info.plist").read_bytes()).get("CFBundleExecutable") != path.name:
        return False
    if not signature(helper, ("org.dunlin.desktop.project-command",)) or not signature(
            supervisor, ("org.dunlin.desktop.project-command-supervisor",)):
        return False
    entitlements = subprocess.check_output(["/usr/bin/codesign", "-d", "--entitlements", "-", "--xml", helper],
                                          stderr=subprocess.PIPE, timeout=20)
    assert plistlib.loads(entitlements)["com.apple.security.app-sandbox"] is True
    return True


def shell(f):
    expected = shell_host(cli)
    sdk_expected = shell_host(sys.executable)
    print("Bash capability from executable signatures", dict(command=expected, sdk=sdk_expected))

    def sdk_state(enabled):
        return dict(supported=sdk_expected, enabled=sdk_expected and enabled)

    with f.writer() as (_, s):
        chats(s)
        writer = data(sdk.dc_workspace_request(s, encode(dict(op="permissions.shell.get", chat="a"))))
        reader = f.view("permissions.shell.get", chat="a")
        state = f.call("shell-status", "a")
        print("Initial Bash projections", dict(command=state, sdk_writer=writer, sdk_reader=reader))
        assert state == dict(identity="local", chat="a", enabled=False, supported=expected)
        assert writer == reader == sdk_state(False)
        f.call("shell-set", "a", "on", code=64 if expected else 1, body=b"enable\n")
        if not sdk_expected:
            raw = sdk.dc_workspace_request(s, encode(dict(op="permissions.shell.set", chat="a", enabled=True)))
            assert raw
            try:
                rejected = json.loads(C.string_at(raw))
                assert rejected["ok"] is False and rejected["error"] == "persistent_shell_unavailable"
            finally:
                sdk.dc_free(raw)
        if not expected:
            f.call("shell-clear", "a", code=1)
            f.call("shell-set", "a", "off", code=1)
            assert f.view("permissions.shell.get", chat="a") == sdk_state(False)
            with f.sql() as db:
                assert db.execute("SELECT count(*) FROM chat_shell_preferences").fetchone() == (0,)
                assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
            print("PASS unsupported command rejects persistent Bash preferences, no write or execution")
            return
        f.review("shell-set", "a", "on", word="enable", code=69)
    f.review("shell-set", "a", "on", word="yes", code=1)
    assert f.call("shell-status", "a") == state
    assert f.review("shell-set", "a", "on", word="enable") == dict(state, enabled=True)
    assert f.call("shell-status", "a") == dict(state, enabled=True)
    assert f.view("permissions.shell.get", chat="a") == sdk_state(True)
    assert f.call("shell-status", "b") == dict(state, chat="b")
    assert f.call("permissions", "a")["mode"] == "request"
    with f.sql() as db:
        assert db.execute("SELECT chat,enabled FROM chat_shell_preferences").fetchall() == [("a", 1)]
        db.execute("UPDATE chats SET state=? WHERE id='a'", ('{"active":true}',))
    f.review("shell-clear", "a", word="disable", code=1)
    assert f.call("shell-status", "a")["enabled"]
    with f.sql() as db:
        db.execute("UPDATE chats SET state=NULL WHERE id='a'")
    f.call("shell-clear", "a", code=64, body=b"disable\n")
    f.review("shell-clear", "a", word="cancel", code=1)
    assert f.call("shell-status", "a") == dict(state, enabled=True)
    assert f.review("shell-clear", "a", word="disable") == state
    assert f.review("shell-set", "a", "off", word="disable") == state
    assert f.view("permissions.shell.get", chat="a") == sdk_state(False)
    assert f.call("permissions", "a")["mode"] == "request"
    with f.sql() as db:
        assert db.execute("SELECT chat,enabled FROM chat_shell_preferences").fetchall() == [("a", 0)]
        assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
    print("PASS enable, refusal, writer lock, active turn block, confirmed clear and readback, unchanged policy, no execution")


def native_owner(f, seed=None):
    # 独立服务注册真实授权取消控制，不触发任何模型调用或系统授权。
    if not hasattr(sdk, "dc_owner_root_attach"):
        print("UNVERIFIED exact owner IPC: this SDK does not expose dc_owner_root_attach")
        return

    class Options(C.Structure):
        _fields_ = [("journal_name", S), ("runtime_namespace", S), ("enable_mcp", I), ("enable_command", I)]

    wake_fn = C.CFUNCTYPE(None, P)
    for name, args, result in (
        ("dc_native_service_open_with_options", [S, C.POINTER(Options)], P),
        ("dc_native_service_close", [P], None), ("dc_native_service_catalog", [P, S, I], I),
        ("dc_native_service_set_inbox", [P, P, P], I), ("dc_desktop_command_inbox", [P, I, S], P),
        ("dc_open_agent_worker", [P], P), ("dc_set_grant_cancellation", [P, P], I),
        ("dc_owner_root_attach", [P, wake_fn, P], P), ("dc_owner_root_detach", [P], None),
        ("dl_grant_cancellation_open", [], P), ("dl_grant_cancellation_close", [P], None),
        ("dl_grant_cancellation_begin", [P, C.c_uint64], P), ("dl_grant_cancellation_end", [P], None),
        ("dl_grant_cancellation_requested", [P], I),
    ):
        getattr(sdk, name).argtypes, getattr(sdk, name).restype = args, result

    wakes = []

    @wake_fn
    def wake(context):
        wakes.append(context)

    @contextmanager
    def registered(s, number):
        worker, control = sdk.dc_open_agent_worker(s), sdk.dl_grant_cancellation_open()
        registration = root = None
        try:
            assert worker and control and sdk.dc_set_grant_cancellation(worker, control)
            registration = sdk.dl_grant_cancellation_begin(control, number)
            root = sdk.dc_owner_root_attach(worker, wake, number)
            assert root and registration
            yield control
        finally:
            if root:
                sdk.dc_owner_root_detach(root)
            if registration:
                sdk.dl_grant_cancellation_end(registration)
            sdk.dl_grant_cancellation_close(control)
            sdk.dc_close(worker)

    namespace = "q21gr-" + os.urandom(6).hex()
    runtime = Path("/tmp", namespace + "-" + str(os.geteuid()))
    assert not runtime.exists()
    options = Options(b"Grant tests", namespace.encode(), 0, 1)
    with f.writer() as (_, s):
        chats(s)
        with f.sql() as db:
            tool(db, 81, "a", "write_file", "awaiting")
            tool(db, 82, "b", "read_file", "issued_once")
        service = sdk.dc_native_service_open_with_options(os.fsencode(f.root), C.byref(options))
        try:
            assert service
            assert sdk.dc_native_service_set_inbox(service, s, sdk.dc_desktop_command_inbox)
            assert sdk.dc_native_service_catalog(service, encode(dict(models=[], projects=[])), 1)
            assert f.call("permission-paths", "a") == dict(identity="local", chat="a", grants=0, runs=0,
                                                           revokedRuns=0, revoked=False)
            if seed:
                assert seed(s, os.fsencode(f.root)) == 1
                before = dict(identity="local", chat="a", grants=2, runs=2, revokedRuns=0, revoked=False)
                other_chat = dict(before, chat="b", grants=1, runs=1)
                assert f.call("permission-paths", "a") == before
                assert f.call("permission-paths", "b") == other_chat
            f.review("permission-revoke-paths", "a", word="no", code=1)
            if seed:
                assert f.call("permission-paths", "a") == before
            receipt = f.review("permission-revoke-paths", "a", word="revoke")
            assert receipt["revoked"] is True
            if seed:
                assert receipt == dict(before, grants=0, revokedRuns=2, revoked=True)
                assert f.call("permission-paths", "a") == dict(receipt, revoked=False)
                assert f.call("permission-paths", "b") == other_chat
                print("PASS real owner nonempty path registry, denial excluded, two runs revoked, other chat intact")
            with registered(s, 82) as other:
                with registered(s, 81) as first:
                    f.call("grant-revoke", "b", 81, code=1)
                    f.review("grant-revoke", "a", 81, word="no", code=1)
                    assert not wakes
                    result = f.review("grant-revoke", "a", 81, word="revoke")
                    assert result["id"] == 81 and result["state"] == "cancel_requested"
                    assert result["externalEffects"] == "not_reverted" and wakes == [81]
                    assert sdk.dl_grant_cancellation_requested(first)
                f.review("grant-revoke", "a", 81, word="revoke", code=69)
                assert not sdk.dl_grant_cancellation_requested(other)
                assert wakes == [81]
            assert [row["id"] for row in f.view("grants.list", scope="active")] == [82, 81]
        finally:
            if service:
                sdk.dc_native_service_close(service)
            if runtime.is_dir():
                runtime.rmdir()
    print("PASS real owner IPC, path view and revoke, exact registered root cancellation, other root and retired ID protected")


def owner_receipts(f):
    # 仅以本组临时套接字模拟错配或中断的回复，检查命令不会重发撤销及输出未筛选字段。
    with f.writer() as (_, s), socket.socket(socket.AF_UNIX) as listener:
        chats(s)
        with f.sql() as db:
            tool(db, 99, "a", "write_file", "issued_once")
        address = str(f.base / "s")
        if len(os.fsencode(address)) >= 104:
            print("UNVERIFIED synthetic receipt cases: temporary socket path exceeds platform limit")
            return
        listener.bind(address)
        listener.listen(4)
        listener.settimeout(5)
        (f.root / "command-server.json").write_bytes(encode(dict(protocol="dunlin.command.local.v1", socket=address)))

        def once(method, command, params, payload, expected):
            requests = []

            def send():
                connection, _ = listener.accept()
                with connection, connection.makefile("rb") as stream:
                    connection.settimeout(5)
                    requests.append(json.loads(stream.readline(4096)))
                    if payload is not None:
                        frame = dict(jsonrpc="2.0", id=1, result=dict(ok=True, data=payload))
                        connection.sendall(encode(frame) + b"\n")

            thread = threading.Thread(target=send, daemon=True)
            thread.start()
            try:
                if method.endswith(".get"):
                    result = f.call(*command, code=expected)
                else:
                    result = f.review(*command, word="revoke", code=expected)
            finally:
                thread.join(6)
            assert not thread.is_alive()
            assert requests == [dict(jsonrpc="2.0", id=1, method="dunlin/command/" + method, params=params)]
            assert not select.select([listener], [], [], 0)[0]
            return result

        grant = dict(chat_id="a", grant_id=99)
        ack = dict(grant, state="cancel_requested", externalEffects="not_reverted", private="PRIVATE")
        for changed in (dict(chat_id="b"), dict(grant_id=100), dict(state="revoked"), dict(externalEffects="undone")):
            once("grant.revoke", ("grant-revoke", "a", 99), grant, dict(ack, **changed), 1)
        once("grant.revoke", ("grant-revoke", "a", 99), grant, None, 69)
        chat = dict(chat_id="a")
        counts = dict(chat, grants=2, runs=3, revokedRuns=1, path="PRIVATE-directory")
        for changed in (dict(grants=-1), dict(runs=True), dict(revokedRuns=4), dict(chat_id="b")):
            once("permissions.paths.get", ("permission-paths", "a"), chat, dict(counts, **changed), 1)
        result = once("permissions.paths.get", ("permission-paths", "a"), chat, counts, 0)
        assert result == dict(identity="local", chat="a", grants=2, runs=3, revokedRuns=1, revoked=False)
        for changed in (dict(grants=0), dict(revokedRuns=3)):
            once("permissions.paths.revoke", ("permission-revoke-paths", "a"), chat, dict(counts, **changed), 1)
        assert f.call("grant-show", "a", 99)["active"]
    print("PASS exact IPC requests, mismatched and incomplete receipts refused, one request after lost reply, sanitized data")


def batch(f):
    with f.writer() as (_, s):
        chats(s)
        for key in ("first", "second", "third"):
            issue(s, key)
    # 正常重开使三个本地租约过期。此后仅显式选择的项能产生新的撤销尝试。
    with f.writer():
        pass
    grant = ("grant-revoke-batch", "local", "a", "first", 0, "local", "a", "second", 0)
    f.call(*grant, code=64, body=b"stop\nstop\n")
    f.call(*grant, "tool", "a", 0, code=64)
    f.call(*grant, "local", "a", "second", 0, code=64)
    f.call(*grant, "account", "a", "first", 0, code=64)
    f.call(*grant[:-1], "9223372036854775808", code=64)
    f.call("--revision", 0, *grant, code=64)
    f.review(*grant, "local", "a", "third", 0, word="cancel")
    assert not f.view("grants.platform.attempts", id="first")
    result = f.review(*grant, "local", "a", "third", 0, word=("stop", "cancel"))
    assert result["stopped"] and result["remaining"] == 2
    delivered, = result["results"]
    assert delivered["id"] == "first" and delivered["generation"] == 1 and delivered["localOnly"]
    for key in ("second", "third"):
        assert f.view("grants.platform.attempts", id=key) == []
    remaining = ("grant-revoke-batch", "local", "a", "second", 0, "local", "a", "third", 0)
    result = f.review(*remaining, word=("stop", "stop"))
    assert not result["stopped"] and not result["remaining"]
    assert [r["id"] for r in result["results"]] == ["second", "third"]
    for key in ("first", "second", "third"):
        attempt, = f.view("grants.platform.attempts", id=key)
        assert attempt["generation"] == 1 and attempt["state"] == "needs_user"
    print("PASS batch preflight, duplicate refusal, explicit stop before item 1 and 2, no dispatch of remaining accounts")


def cold(f):
    with f.writer() as (_, s):
        chats(s)
        issue(s, "offline")
    assert f.call("grant-platform-show", "a", "offline")["localActive"]
    stopped = f.review("--revision", 0, "grant-stop-local", "a", "offline", word="stop")
    assert stopped["localOnly"] and stopped["generation"] == 1 and not stopped["remoteConfirmed"]
    with f.writer() as (_, s):
        read = data(sdk.dc_workspace_request(s, encode(dict(op="grants.platform.attempts", id="offline"))))
        assert read == stopped["attempts"]
    assert f.call("grant-attempts", "a", "offline")["attempts"] == read
    print("PASS cold local stop and restart, independent SDK attempt readback without auxiliary SQLite")


def run_cases(cases):
    os.umask(0o077)
    for case in cases:
        with tempfile.TemporaryDirectory(prefix="g") as base:
            with closing(Fixture(Path(base).resolve())) as fixture:
                old = os.environ.copy()
                try:
                    os.environ.clear()
                    os.environ.update(fixture.env)
                    case(fixture)
                finally:
                    os.environ.clear()
                    os.environ.update(old)


if __name__ == "__main__":
    run_cases([inputs, records, accounts, changes, shell, batch, cold, native_owner, owner_receipts])
