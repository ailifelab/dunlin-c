"""隔离桌面测试库与 Command 进程，验证单次会话查询和仅保存草稿的边界。参数为 CLI SDK。"""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time

from cli_desktop_controls import cli, data, encode, invoke, prepare, sdk, take
from desktop_fixture_sqlite import connect


@contextmanager
def workspace(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        yield root, catalog, store, request
        assert request("config.list") == saved
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def view(root, op, **args):
    return take(sdk.dc_read_view(os.fsencode(root), encode(dict(op=op, **args))))


def summary(base):
    with workspace(base) as (root, _, store, request):
        public = {"id", "title", "active", "model", "project", "archived", "pinned", "updated"}
        for row in invoke(root, "sessions")["chats"]:
            assert set(row) == public
            result = view(root, "chats.summary", id=row["id"])
            assert result == dict(ok=True, data=row), result
            assert invoke(root, "--identity", "local", "session", row["id"]) == dict(identity="local", session=row)
        for args in ({}, {"id": ""}, {"id": 1}, {"id": "../x"}, {"id": "x"*65}, {"id": "missing"},
                     {"id": "first", "offset": 0}, {"id": "first", "limit": 2}, {"chat": "first"}):
            assert not view(root, "chats.summary", **args)["ok"]
        assert not view(root, "chats.list", id="first")["ok"]
        print("PASS exact public projection, archived chats, strict request shape and existing list")


def moving(base):
    with workspace(base) as (root, _, store, request):
        populate(root, 110)
        head = invoke(root, "sessions", "0", "100")
        target = invoke(root, "sessions", "100", "1")["chats"][0]["id"]
        request("chats.update", id=target, field="pinned", value=True)
        tail = invoke(root, "sessions", "100", "100")
        assert target not in [row["id"] for row in head["chats"] + tail["chats"]]
        result = invoke(root, "session", target)["session"]
        assert result["id"] == target and result["pinned"]
        assert result in invoke(root, "sessions", "0", "2")["chats"]
        print("PASS target moved between page snapshots, exact lookup sees committed pin")


def populate(root, count):
    with closing(connect(root / "conversations.sqlite")) as db, db:
        db.executemany("INSERT INTO chats(id,title,workspace,updated) VALUES(?,?,'',?)",
                       [("f%d" % i, "row %d" % i, 1+i) for i in range(count)])


def unrelated(base):
    with workspace(base) as (root, _, store, request):
        populate(root, 140)
        expected = invoke(root, "session", "third")
        assert expected["session"]["archived"]
        # 在第一页放入损坏的无关标题，按 ID 查询不能读取或解析那一页。
        with closing(connect(root / "conversations.sqlite")) as db, db:
            db.execute("UPDATE chats SET title='bad'||char(0)||'private-write' WHERE id='first'")
        assert invoke(root, "session", "third") == expected
        print("PASS exact lookup independent of malformed unrelated data on the first page")


def benchmark(base):
    with workspace(base) as (root, _, store, request):
        populate(root, 2400)
        row = invoke(root, "sessions", "2400", "3")["chats"][-1]
        values = []
        for _ in range(6):
            start = time.monotonic()
            assert invoke(root, "session", row["id"]) == dict(identity="local", session=row)
            values.append(round((time.monotonic()-start)*1000, 2))
        print("PASS 2403 chats final record %s, CLI elapsed ms" % row["id"], values,
              "median after warmup", sorted(values[1:])[2])


def command(root, *args, input_bytes=b"", code=0):
    result = subprocess.run([cli, "--desktop-data", str(root), "--json", *args], input=input_bytes,
                            cwd=root.parent, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=12)
    assert result.returncode == code, (args, result.returncode, result.stderr[:128])
    assert all(word not in result.stdout + result.stderr for word in
               (b"secret-reference", b"private-route", b"private-bookmark", b"PRIVATE_PROMPT", b"private-write"))
    if "draft-save" in args or "draft-clear" in args or code:
        assert b"private-draft" not in result.stdout + result.stderr
    return json.loads(result.stdout) if result.stdout else None


def read(root, chat="first", identity="local"):
    result = command(root, "--identity", identity, "draft", chat)
    assert set(result) == {"identity", "chat", "draft", "bytes", "etag"}
    assert result["identity"] == identity and result["chat"] == chat
    assert result["bytes"] == len(result["draft"].encode())
    assert len(result["etag"]) == 64 and all(c in "0123456789abcdef" for c in result["etag"])
    return result


def save(root, tag, body, chat="first", identity="local", code=0):
    return command(root, "--identity", identity, "--stdin", "draft-save", chat, tag, input_bytes=body, code=code)


def clear(base):
    with workspace(base) as (root, _, store, request):
        first = read(root)
        request("chats.update", id="second", field="draft", value=first["draft"])
        other = read(root, "second")
        args = ("--identity", "local", "draft-clear", "first", first["etag"])
        command(root, *args, code=69)
    for wrong in (args[2:], args[:-1], ("--revision", "1", *args), ("--stdin", *args), (*args, "extra")):
        command(root, *wrong, input_bytes=b"private-write", code=64)
    command(root, *args[:-1], other["etag"], code=1)
    command(root, "--identity", "other", *args[2:], code=69)
    save(root, first["etag"], b"", code=64)
    assert read(root) == first and first["draft"] == "private-draft"
    result = command(root, *args)
    after = read(root)
    assert result == {k: v for k, v in after.items() if k != "draft"}
    assert after["draft"] == "" and after["bytes"] == 0 and after["etag"] != first["etag"]
    command(root, *args, code=1)
    assert read(root) == after and read(root, "second") == other
    print("PASS explicit clear only, same text in another chat retained, writer and stale token refused")


def drafts(base):
    with workspace(base) as (root, _, store, request):
        first = read(root)
        assert first["draft"] == "private-draft"
    body = "  多行草稿\r\n\n/permissions reset\nyes\n\t🍃  \n".encode()
    result = save(root, first["etag"], body)
    saved = read(root)
    assert saved["draft"].encode() == body and first["etag"] != saved["etag"]
    assert result == {k: v for k, v in saved.items() if k != "draft"}
    save(root, first["etag"], b"no overwrite", code=1)
    assert read(root) == saved
    print("PASS multiline UTF-8 draft only, no approval, exact readback and stale digest refused")


def absent_save(base):
    with workspace(base) as (root, _, store, request):
        pass
    save(root, "0"*64, b"private-draft", code=1)
    assert view(root, "chats.metadata", id="first")["data"]["draft"] == "private-draft"
    print("PASS incorrect draft token refused before writing")


def limits(base):
    with workspace(base) as (root, _, store, request):
        request("chats.update", id="first", field="draft", value="")
    original = read(root)
    assert original["draft"] == "" and original["bytes"] == 0
    tag = original["etag"]
    for body in (b"", b"\xff", b"x\0private-write", b"a"*65537, b"a"*65534 + "🍃".encode()):
        save(root, tag, body, code=64)
        assert read(root) == original
    for body in (b"\n\n", b"\r\n\t  ", b"\n"*65536, b"\x01"*65536, "🍃".encode()*16384):
        result = command(root, "--stdin", "--identity", "local", "draft-save", "first", tag, input_bytes=body)
        stored = read(root)
        assert stored["draft"].encode() == body and result["bytes"] == len(body)
        assert result["etag"] == stored["etag"] and result["etag"] != tag and "draft" not in result
        tag = result["etag"]
    print("PASS empty draft read, blank lines, escaped and four-byte 65536, invalid UTF-8, NUL and oversize")


def invalid(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
    tag = old["etag"]
    for args in (("draft", "first"), ("--stdin", "draft-save", "first", tag)):
        command(root, *args, code=64)
        command(root, "--identity", "other", *args, code=69)
        command(root, "--identity", "local", "--revision", "1", *args, code=64)
        command(root, "--identity", "local", "--terminal-approval", *args, code=64)
    for args in (("draft",), ("draft", ""), ("draft", "first", "save"), ("--stdin", "draft", "first"),
                 ("draft-save", "first", tag), ("--stdin", "draft-save", "first"),
                 ("--stdin", "draft-save", "first", tag, "private-write"),
                 ("--stdin", "draft-save", "first", "A"*64), ("--stdin", "draft-save", "first", "0"*63),
                 ("--stdin", "--stdin", "draft-save", "first", tag)):
        command(root, "--identity", "local", *args, input_bytes=b"private-write", code=64)
    command(root, "--identity", "local", "draft", "absent", code=1)
    save(root, tag, b"private-write", chat="absent", code=1)
    # 伪终端不提供任何输入，命令必须直接拒绝，不能回显正文或等待批准。
    master, slave = pty.openpty()
    try:
        proc = subprocess.run([cli, "--desktop-data", str(root), "--identity", "local", "--json", "--stdin",
                               "draft-save", "first", tag], stdin=slave, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=4, cwd=base)
        assert proc.returncode == 64 and json.loads(proc.stdout) and not proc.stderr
        assert not select.select([master], [], [], 0)[0]
    finally:
        os.close(slave)
        os.close(master)
    assert read(root) == old
    print("PASS explicit identity, stdin only, no terminal, argv, approval, extra flags or malformed digest")


def busy(base):
    with workspace(base) as (root, catalog, store, request):
        old = read(root)
        save(root, old["etag"], b"private-write", code=69)
        assert request("chats.metadata", id="first")["draft"] == old["draft"]
    for acquire, release in ((sdk.dc_identity_open, sdk.dc_identity_close), (sdk.dc_open, sdk.dc_close)):
        lease = acquire(os.fsencode(root))
        assert lease
        try:
            save(root, old["etag"], b"private-write", code=69)
            assert read(root) == old
        finally:
            release(lease)
    archived = read(root, "third")
    save(root, archived["etag"], b"private-write", chat="third", code=1)
    assert read(root, "third") == archived
    with closing(connect(root / "conversations.sqlite")) as db:
        for state in (dict(active=True), dict(active=False, pending="private-write"),
                      dict(active=False, pending_operation="private-write"), dict(active=False, sealed=True),
                      dict(active=False, status=5), dict(active=False, parallel_reads=[]),
                      dict(active=False, status=6), dict(active=False, status=11), dict(active=False, status="5")):
            with db:
                db.execute("UPDATE chats SET state=? WHERE id='first'", (json.dumps(dict(version=2, **state)),))
            version = db.execute("PRAGMA data_version").fetchone()
            save(root, old["etag"], b"private-write", code=1)
            assert read(root) == old and db.execute("PRAGMA data_version").fetchone() == version
        with db:
            db.execute("UPDATE chats SET state=NULL WHERE id='first'")
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot,started) VALUES('live','first','p',?,12)",
                       (json.dumps({"_public_settings": dict(desktop_profile_id="actual")}),))
        save(root, old["etag"], b"private-write", code=1)
        with db:
            db.execute("UPDATE chats SET state=? WHERE id='first'", (json.dumps(dict(active=True, _dunlin_run="live")),))
        active = invoke(root, "session", "first")["session"]
        assert active == invoke(root, "sessions")["chats"][0] and active["active"] and active["model"] == "actual"
        assert read(root) == old
    print("PASS each writer lease, archived, pending, sealed, unknown, unfinished run, active model and no writes")


def occupied(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
    with closing(connect(root / "conversations.sqlite")) as db:
        # 仅放入状态记录，不启动媒体宿主。打开普通写者会结算未结束的记录，必须提前拒绝。
        with db:
            db.execute("INSERT INTO media_calls(id,chat,mode,model,started,state,save_text) "
                       "VALUES('fixture','first','fixture','none',1,'live',0)")
        save(root, old["etag"], b"private-write", code=1)
        assert db.execute("SELECT state,ended FROM media_calls").fetchall() == [("live", None)]
        assert read(root) == old
        with db:
            db.execute("UPDATE media_calls SET state='ended',ended=2 WHERE id='fixture'")
            db.execute("UPDATE chats SET state=? WHERE id='first'",
                       (json.dumps(dict(version=2, active=False, status=0, messages=[])),))
        save(root, old["etag"], b"after work")
        assert read(root)["draft"] == "after work"
    print("PASS live media status refused before writer initialization, completed inactive chat editable")


def preserved(base):
    with workspace(base) as (root, _, store, request):
        file = base / "owned.txt"
        file.write_text("private-write")
        request("attachments.queueFile", chat="first", path=str(file), format="text")
        old = read(root)
    with closing(connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,started) "
                       "VALUES(1,'first','owned','private-write','secret','denied',123)")
        def snapshot():
            return [view(root, op, chat="first") for op in ("permissions.get", "attachments.pendingList",
                    "chat.messages", "grants.list", "tools.list")] + [view(root, "config.list"),
                    invoke(root, "session", "first"), read(root, "second")]
        before = snapshot()
        assert all(value["ok"] for value in before[:6])
        assert before[0]["data"]["mode"] == "agent" and len(before[1]["data"]["items"]) == 1
        assert not before[2]["data"] and len(before[3]["data"]) == 1
        payload = b"private-draft\n/approve\nyes\n"
        result = save(root, old["etag"], payload)
        assert snapshot() == before and read(root)["draft"].encode() == payload
        with db:
            db.execute("CREATE TRIGGER fixture_block BEFORE UPDATE OF draft ON chat_properties "
                       "BEGIN SELECT RAISE(ABORT,'private-write'); END")
        save(root, result["etag"], b"private-write", code=1)
        command(root, "--identity", "local", "draft-clear", "first", result["etag"], code=1)
        assert snapshot() == before and read(root)["draft"].encode() == payload
        with db:
            db.execute("DROP TRIGGER fixture_block")
        command(root, "--identity", "local", "draft-clear", "first", result["etag"])
        assert snapshot() == before and read(root)["draft"] == ""
        assert not (root / "command-server.json").exists()
    print("PASS no send or owner, unchanged attachment queue, grants, permissions, settings, history and failure rollback")


def outstanding(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
    with closing(connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,started) "
                       "VALUES(2,'second','owned','private-write','secret','awaiting',123)")
        save(root, old["etag"], b"private-write", code=1)
        assert db.execute("SELECT status FROM grant_records").fetchall() == [("awaiting",)]
        with db:
            db.execute("UPDATE grant_records SET status='denied' WHERE id=2")
            db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires) "
                       "VALUES('lease','local','second','fixture','private-write','none',12,13)")
        save(root, old["etag"], b"private-write", code=1)
        assert db.execute("SELECT state FROM capability_leases").fetchall() == [("active",)]
        assert read(root) == old
    print("PASS unclosed grant or active capability refused before writer startup recovery")


@contextmanager
def writing(root, tag, body):
    # 留住管道写端直到断言结束，读端字节被取走表明子进程已经核对初始身份。
    r, w = os.pipe()
    try:
        assert os.write(w, body) == len(body)
        with subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "local", "--json", "--stdin",
                               "draft-save", "first", tag], stdin=r, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, cwd=root.parent) as proc:
            try:
                until = time.monotonic() + 8
                while select.select([r], [], [], 0)[0]:
                    assert proc.poll() is None and time.monotonic() < until
                    time.sleep(0.01)
                assert proc.poll() is None
                yield proc
            finally:
                os.close(w)
                w = None
                out, err = proc.communicate(timeout=12)
                assert not err and b"private-write" not in out and b"private-draft" not in out
                assert json.loads(out)
    finally:
        os.close(r)
        if w is not None:
            os.close(w)


def concurrent(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
    with writing(root, old["etag"], b"private-write") as waiting:
        catalog = sdk.dc_identity_open(os.fsencode(root))
        store = sdk.dc_open(os.fsencode(root))
        assert catalog and store
        try:
            data(sdk.dc_workspace_request(store, encode(dict(op="chats.update", id="first",
                                                               field="draft", value="newer"))))
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)
    newer = read(root)
    assert waiting.returncode == 1 and newer["draft"] == "newer"
    # 同一令牌的两个进程都已开始输入，后启动的先落盘，另一个必须重新核对。
    with writing(root, newer["etag"], b"private-write-1") as first:
        with writing(root, newer["etag"], b"private-draft-2") as second:
            pass
    assert second.returncode == 0 and first.returncode == 1 and read(root)["draft"] == "private-draft-2"
    # 模拟首个只读快照通过后、取得会话仓租约时出现另一份已提交正文。
    latest = read(root)
    with closing(connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("CREATE TRIGGER fixture_change AFTER UPDATE OF active ON chat_properties "
                       "WHEN NEW.chat='first' BEGIN UPDATE chat_properties SET draft='changed-at-open' "
                       "WHERE chat='first'; END")
        assert read(root) == latest
        save(root, latest["etag"], b"private-write", code=1)
        assert read(root)["draft"] == "changed-at-open"
    print("PASS input takes neither lease, competing saves and change during writer open never overwrite")


def identities(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
        sibling = read(root, "second")
    assert old["draft"] == sibling["draft"] and old["etag"] != sibling["etag"]
    save(root, sibling["etag"], b"private-write", code=1)
    with writing(root, old["etag"], b"private-write") as waiting:
        catalog = sdk.dc_identity_open(os.fsencode(root))
        assert catalog
        try:
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="Other",
                                                                       kind="person", members=[]))))
            other = next(row for row in rows if row["id"] == "other")
            store = sdk.dc_open(os.fsencode(other["directory"]))
            assert store
            try:
                assert sdk.dc_add_chat(store, b"first", b"other chat", b"")
                data(sdk.dc_workspace_request(store, encode(dict(op="chats.update", id="first",
                                                                   field="draft", value=old["draft"]))))
            finally:
                sdk.dc_close(store)
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=other["epoch"]))))
        finally:
            sdk.dc_identity_close(catalog)
    assert waiting.returncode == 69
    alternate = read(root, identity="other")
    assert alternate["draft"] == old["draft"] and alternate["etag"] != old["etag"]
    save(root, old["etag"], b"private-write", identity="other", code=1)
    command(root, "--identity", "local", "draft", "first", code=69)
    assert read(root, identity="other") == alternate
    catalog = sdk.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        epoch = next(row["epoch"] for row in rows if row["id"] == "local")
        data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="local", epoch=epoch))))
    finally:
        sdk.dc_identity_close(catalog)
    save(root, old["etag"], b"private-write", code=1)
    current = read(root)
    assert current["draft"] == old["draft"] and current["etag"] != old["etag"]
    print("PASS same text isolated by chat, identity and selection epoch, switch while reading stdin refused")


def malformed(base):
    with workspace(base) as (root, _, store, request):
        old = read(root)
    for args in ({}, {"id": None}, {"id": "../x"}, {"id": "first", "checkSave": False},
                 {"id": "first", "checkSave": 1}, {"id": "first", "extra": True}):
        assert not view(root, "chats.draft", **args)["ok"]
    with closing(connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("INSERT INTO extension_terminal_owners(id,source,package,chat,instance,state) "
                       "VALUES('term','fixture','fixture','first','test','running')")
        save(root, old["etag"], b"private-write", code=1)
        assert db.execute("SELECT state FROM extension_terminal_owners").fetchall() == [("running",)]
        with db:
            db.execute("UPDATE extension_terminal_owners SET state='unknown'")
        for value in (b"private-draft\0unsafe", b"\xff", b"x"*65537):
            with db:
                db.execute("UPDATE chat_properties SET draft=CAST(? AS TEXT) WHERE chat='first'", (value,))
            command(root, "--identity", "local", "draft", "first", code=1)
            save(root, old["etag"], b"private-write", code=1)
            assert db.execute("SELECT CAST(draft AS BLOB) FROM chat_properties WHERE chat='first'").fetchone() == (value,)
    print("PASS malformed requests, live extension and invalid stored text fail closed without repair or overwrite")


if __name__ == "__main__":
    cases = dict(summary=summary, moving=moving, unrelated=unrelated, drafts=drafts, absent_save=absent_save,
                 limits=limits, invalid=invalid, busy=busy, occupied=occupied, preserved=preserved, outstanding=outstanding,
                 concurrent=concurrent, identities=identities, malformed=malformed, benchmark=benchmark, clear=clear)
    for case in sys.argv[3:] or cases:
        with tempfile.TemporaryDirectory(prefix="cli-draft-") as folder:
            cases[case](Path(folder).resolve())
