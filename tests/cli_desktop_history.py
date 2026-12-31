"""隔离真实 CLI、桌面 SDK 和本地回环服务，测试历史投影、恢复和用户撤销。"""
import ctypes as C
import hashlib
import json
import multiprocessing
import os
from pathlib import Path
import pty
import select
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from contextlib import closing, contextmanager
from http.server import BaseHTTPRequestHandler, HTTPServer
from socketserver import ThreadingMixIn

from desktop_fixture_sqlite import connect

cli, library = [str(Path(p).resolve(strict=True)) for p in sys.argv[1:3]]
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None), ("dc_identity_request", [P, S], P),
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_bind_identity", [P, S], I),
    ("dc_free", [P], None), ("dc_workspace_request", [P, S], P), ("dc_read_identity_view", [S, S, S], P),
    ("dc_add_chat", [P, S, S, S], I), ("dc_messages", [P, S], P),
    ("dc_run_message_with_secret", [P, S, S, S, P, S, S, C.POINTER(I)], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def enc(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def unpack(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        sdk.dc_free(ptr)


def data(ptr):
    response = unpack(ptr)
    assert response["ok"], response.get("error")
    return response.get("data")


def check_output(stdout, stderr, args, actual, code, identity, private):
    hidden = [b"secret-field", b"private-argument", b"private-system", b"private-response",
              b"private-reason", b"private-call", b"private-route", b"private-tool", b"private-stage",
              b"127.0.0.1", b"credentialID", b"approvedArguments", b'"op":', b'"body":', b'"arguments":']
    if not private or code:
        hidden.extend([b"private-filename", b"private-message", b"private-before", b"private-after",
                       b"private-summary", b"private-title", b"private-todo"])
    for word in hidden:
        assert word not in stdout + stderr, (args, word)
    assert actual == code, (args, actual, code, stdout[:240], stderr[:120])
    assert len(stdout.splitlines()) == 1, (args, stdout[:160], stderr[:120])
    value = json.loads(stdout)
    assert isinstance(value, dict)
    if code:
        assert value.get("status") == "error", (args, value)
    else:
        assert value["identity"] == identity, args
    return value


class Fixture:
    def __init__(self, path):
        self.base = path
        self.root = path / "data"
        self.work = path / "work"
        self.root.mkdir(mode=0o700)
        self.work.mkdir(mode=0o700)
        self.env = dict(os.environ)
        for zone in ("HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "CFFIXED_USER_HOME"):
            target = path / zone
            target.mkdir(mode=0o700)
            self.env[zone] = str(target)
        self.env.update(NO_PROXY="127.0.0.1,localhost", no_proxy="127.0.0.1,localhost")
        self.db = self.catalog = None

    @contextmanager
    def writer(self, principal="local"):
        assert not self.db and not self.catalog
        self.catalog = sdk.dc_identity_open(os.fsencode(self.root))
        self.db = sdk.dc_open(os.fsencode(self.root))
        try:
            assert self.db and self.catalog
            if principal:
                assert sdk.dc_bind_identity(self.db, principal.encode())
            yield
        finally:
            sdk.dc_close(self.db)
            sdk.dc_identity_close(self.catalog)
            self.db = self.catalog = None

    def request(self, op, **fields):
        return data(sdk.dc_workspace_request(self.db, enc(dict(op=op, **fields))))

    def read(self, principal, op, **fields):
        return unpack(sdk.dc_read_identity_view(os.fsencode(self.root), principal.encode(), enc(dict(op=op, **fields))))

    def chat(self, *names):
        for name in names:
            assert sdk.dc_add_chat(self.db, name.encode(), b"private-title", os.fsencode(self.work))

    @contextmanager
    def sql(self, name="conversations.sqlite"):
        with closing(connect(self.root / name)) as db:
            with db:
                yield db

    def command(self, args, identity):
        return [cli, "--desktop-data", str(self.root), "--json"] + (
            ["--identity", identity] if identity else []) + list(map(str, args))

    def call(self, *args, code=0, body=b"", private=False, identity="local"):
        p = subprocess.run(self.command(args, identity), env=self.env, cwd=self.base, input=body,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=15)
        return check_output(p.stdout, p.stderr, args, p.returncode, code, identity, private)

    def terminal(self, *args, reply, code=0, during=None, prompt=True, decline=None, policy=None):
        # 启动确认与后续动作分开。测试只检查提案或拒绝，绝不代替用户批准模型动作。
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(self.command(args, "local"), env=self.env, cwd=self.base, stdin=slave,
                                  stderr=slave, stdout=subprocess.PIPE) as process:
                display = b""
                try:
                    if prompt:
                        while b"to confirm [cancel]" not in display:
                            readable = select.select([master, process.stdout], [], [], 10)[0]
                            assert master in readable, (args, process.poll(), display[:180])
                            display += os.read(master, 4096)
                        assert b"Identity local" in display
                        assert b"private-argument" not in display and b"secret-field" not in display
                        if policy:
                            mode, each = policy
                            assert b"Saved chat permissions " + mode.encode() + b"." in display
                            assert (b"Individual review required" in display) == each
                            assert (b"without a prompt" in display) != each
                        if during:
                            during()
                        os.write(master, reply)
                        if decline:
                            decline(process, master)
                    raw, _ = process.communicate(timeout=20)
                    return check_output(raw, b"", args, process.returncode, code, "local", False)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait()
        finally:
            os.close(master)
            os.close(slave)


def arguments(f):
    with f.writer(None):
        f.chat("c")
        f.call("history-tools", "c", code=69)
        assert f.read("local", "recovery.inspect", chat="c")["error"] == "identity_not_bound"
        assert sdk.dc_bind_identity(f.db, b"local")
        f.call("history-tools", "c", code=64, identity=None)
        f.call("history-tools", "c", code=69, identity="other")
        # main 在模块分派前以 usage 拒绝任务标志，模块收到的参数错误仍须返回结构化错误。
        rejected = subprocess.run(f.command(("--terminal-approval", "history-context", "c"), "local"),
                                  env=f.env, cwd=f.base, input=b"", stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, timeout=10)
        assert rejected.returncode == 64 and not rejected.stdout and b"Usage: dunlin" in rejected.stderr
        for options in (("--revision", 0), ("--permissions", "request"),
                        ("--approval-default", "yes"), ("--config", "file")):
            f.call(*options, "history-context", "c", code=64)
        for cmd in (("history-sql", "private-argument"), ("history-tool", "c", 0),
                    ("history-tool", "c", "9223372036854775808"), ("history-tools", "c", "stage", "true"),
                    ("history-tools", "c", "before", 2, "before", 3), ("history-locate", "c", "-1"),
                    ("history-progress", "c", "before", 0), ("history-summary", "c", 1),
                    ("history-outcomes", "../c"), ("history-source", "c", 0, "e" * 64),
                    ("history-budget", "c", "m"), ("--stdin", "history-budget", "c", "m"),
                    ("--stdin", "history-outcomes", "c"), ("--stdin", "trace-follow", "c", "a" * 32),
                    ("--stdin", "recovery-inspect", "c"), ("--stdin", "receipt-preview", "c", "a" * 64),
                    ("recovery-abandon", "c", "a" * 64), ("recovery-resume", "c", "f" * 64),
                    ("--revision", 1, "recovery-retry", "c", "bad"), ("history-index", "clear"),
                    ("history-index", "quota", 1048575), ("history-index", "batch", 101),
                    ("trace-config", "enabled", "on"), ("trace-config", "quota", 4294967297),
                    ("trace-events", "c", "x" * 32), ("trace-events", "c", "f" * 32, "kind", "x!"),
                    ("trace-export", "c", "d" * 32, "raw"), ("receipt-cleanup",),
                    ("receipt-restore", "c", "f" * 64, "a" * 64), ("trace-clear", "c")):
            f.call(*cmd, code=64)
        for body in (b"", b" \r\n", b"a\x00b", b"\xff", b"x" * 257):
            f.call("--stdin", "history-tools", "c", body=body, code=64)
        assert not f.call("--stdin", "history-tools", "c", body=b"x" * 256)["items"]
        f.call("history-context", "missing", code=1)
        assert f.call("recovery-inspect", "c")["stateHash"] == sha("null")
        for op in ("recovery.abandon", "receipts.preview", "receipts.restore", "trace.config", "trace.clear",
                   "index.clear", "index.rebuild", "context.arbitrary", "context.records\x00context.record"):
            assert f.read("local", op, chat="c")["error"] == "unsupported_read_view"
        assert f.call("history-index", "status")["available"]
        f.call("history-index", "batch", 1, code=69)
        f.terminal("trace-config", "capture", "off", reply=b"configure\n", code=69)
        assert f.request("trace.status")["capture"]
        for command in ("actions", "receipts", "messages", "progress", "goal"):
            assert f.call(command, "c")["identity"] == "local"
        assert f.call("session", "c", private=True)["session"]["title"] == "private-title"
        rows = data(sdk.dc_identity_request(f.catalog, enc(dict(op="create", id="other", kind="person",
                                                                 name="Other", members=[]))))
        other = next(x for x in rows if x["id"] == "other")
        second = sdk.dc_open(os.fsencode(other["directory"]))
        try:
            assert second and sdk.dc_bind_identity(second, b"other")
            assert sdk.dc_add_chat(second, b"c", b"other", b"")
            data(sdk.dc_identity_request(f.catalog, enc(dict(op="select", id="other", epoch=other["epoch"]))))
            f.call("recovery-inspect", "c", code=69)
            assert f.call("recovery-inspect", "c", identity="other")["stateHash"] == sha("null")
        finally:
            sdk.dc_close(second)
    print("PASS usage, 64-bit bounds, UTF-8, identity bindings, mixed options, GUI leases and existing commands")


def context_rows(f):
    f.chat("c", "second")
    messages = [dict(role="user", content="private-message %d" % i) for i in range(12)]
    messages[1] = dict(role="assistant", content="private-message 表情😀")
    # 进度记录只保留有变化的更新和重置。每个待办写入后下一条用户消息都使其重置。
    for i in range(6):
        todo = [dict(content="private-todo", status="completed")]
        call = dict(id="todo%d" % i, type="function", function=dict(name="todo_write", arguments=json.dumps(dict(todos=todo))))
        messages.insert(2 + 3 * i, dict(role="assistant", content=None, tool_calls=[call]))
        messages.insert(3 + 3 * i, dict(role="tool", tool_call_id=call["id"], content=json.dumps(dict(
            todos=todo, counts=dict(pending=0, inProgress=0, completed=1)))))
    with f.sql() as db:
        db.execute("UPDATE chats SET state=? WHERE id='c'", (json.dumps(dict(active=False, messages=messages)),))
        db.execute("INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,"
                   "summary,before_bytes,after_bytes,status,error) "
                   "VALUES(1,'c','src','profile','semantic',1,'private-summary',2000,30,'committed','private-reason')")
        db.execute("INSERT INTO compact_sources VALUES('c','src',1,?)", (sha(messages[1]["content"]),))
    return messages


def sdk_reader(f):
    with f.writer(None):
        f.chat("untouched")
        ops = [("recovery.inspect", {}), ("context.records", {}), ("context.record", dict(id=1)),
               ("context.sources", dict(id=1))]
        for op, args in ops:
            assert f.read("local", op, chat="untouched", **args)["error"] == "identity_not_bound"
        assert sdk.dc_bind_identity(f.db, b"local")
        context_rows(f)
        with f.sql() as db:
            snapshot = db.execute("SELECT id,state FROM chats ORDER BY id").fetchall()
            for op, args in ops:
                response = f.read("local", op, chat="c", **args)
                assert response.get("ok") is True, (op, response.get("error"))
                assert response == dict(ok=True, data=f.request(op, chat="c", **args))
                assert f.read("other", op, chat="c", **args)["error"] == "identity_access_denied"
                assert f.read("local", op + "\x00x", chat="c", **args)["error"] == "unsupported_read_view"
            assert db.execute("SELECT id,state FROM chats ORDER BY id").fetchall() == snapshot
    print("PASS SDK direct bound reader for recovery.inspect + context.records/record/sources, parity and rejections")


def configuration(f, port, *chats):
    profile = dict(id="m", name="Test", endpoint="http://127.0.0.1:%d/v1" % port, model="fixture",
                   protocolName="chat", authentication="none", maxOutput=512, contextLimit=32768,
                   deploymentLimit=16384, contextBudget=16384, contextReserve=128, compactionStrategy="recent")
    f.request("config.save", revision=0, models=[profile], providers=[])
    for chat in chats:
        f.request("chats.update", id=chat, field="model", value="m")


def views(f):
    with f.writer():
        messages = context_rows(f)
        record, = f.call("history-context", "c")["items"]
        assert record["id"] == 1 and record["sourceCount"] == 1 and record["afterBytes"] == 30
        assert f.call("history-summary", "c", 1, "text", private=True)["summary"] == "private-summary"
        source, = f.call("history-sources", "c", 1)["items"]
        message = messages[1]["content"]
        assert source == dict(seq=1, digest=sha(message), bytes=len(message.encode()))
        assert f.call("history-sources", "c", 1, "text", private=True)["items"] == [dict(source, text=message)]
        for command in ("history-sources", "history-summary"):
            f.call(command, "second", 1, "text", code=1)
        first = f.call("history-progress", "c")
        assert first["has_more"] and len(first["items"]) == 10
        second = f.call("history-progress", "c", "before", first["next_before"], "text", private=True)
        assert not second["has_more"]
        assert [item["sourceSequence"] for item in first["items"] + second["items"]] == [
            19, 18, 16, 15, 13, 12, 10, 9, 7, 6, 4, 3]
        initial, update = second["items"]
        assert update["changed"] and update["kind"] == "update" and update["counts"]["completed"] == 1
        assert update["todos"] == [dict(content="private-todo", status="completed")] and not initial["todos"]
        configuration(f, 9, "second")
        draft = "private-message\n预算试算\n".encode()
        f.call("--stdin", "--revision", 1, "history-budget", "second", "m", body=draft, identity="other", code=69)
        live = f.call("--stdin", "--revision", 1, "history-budget", "second", "m", body=draft)
    f.call("--stdin", "--revision", 0, "history-budget", "second", "m", body=draft, code=1)
    preview = f.call("--stdin", "--revision", 1, "history-budget", "second", "m", body=draft)
    assert live == preview
    assert preview["available"] and preview["canFit"] and preview["fullInput"] > 0
    assert preview["revision"] == 1 and preview["scope"] == "mandatory-current-draft-view"
    with f.writer():
        assert not unpack(sdk.dc_messages(f.db, b"second"))
        with f.sql() as db:
            original = db.execute("SELECT state FROM chats WHERE id='c'").fetchone()
    assert f.call("history-index", "status")["available"]
    assert f.terminal("history-index", "pause", reply=b"pause\n")["paused"]
    assert not f.terminal("history-index", "resume", reply=b"resume\n")["paused"]
    assert f.terminal("history-index", "quota", 10485760, reply=b"quota\n")["quota"] == 10485760
    assert f.terminal("history-index", "quota", 0, reply=b"quota\n")["automaticQuota"]
    assert not f.terminal("history-index", "rebuild", reply=b"rebuild\n")["paused"]
    for _ in range(5):
        batch = f.call("history-index", "batch", 10)
        if not batch["moreWork"]:
            break
    assert batch["documents"] >= 12 and not batch["pending"] and not batch["pendingDeletes"]
    with f.writer():
        results = f.call("--stdin", "history-retrieve", body=b"private-message")["items"]
        assert len(results) == 12
        raw = f.read("local", "chats.search", query="todo", since=0)["data"]
        assert len(raw) == 6 and all(row["role"] == "tool" for row in raw)
        assert not f.call("--stdin", "history-retrieve", body=b"todo")["items"]
        assert f.call("--stdin", "history-retrieve", body=b"private-todo")["items"] == results
        hit, = [item for item in results if item["sequence"] == 1]
        assert hit["chat"] == "c" and hit["role"] == "assistant"
        f.call("history-source", "c", 1, "b" * 64, "text", code=1)
        f.call("history-source", "second", 1, hit["digest"], "text", code=1)
        neighbors = f.call("history-source", "c", 1, hit["digest"], "text", private=True)["items"]
        assert [item["text"] for item in neighbors if item["sequence"] == 1] == [message]
        assert all(item["role"] in ("assistant", "user") for item in neighbors)
        with f.sql() as db:
            messages[1]["content"] += "!"
            db.execute("UPDATE chats SET state=? WHERE id='c'", (json.dumps(dict(active=False, messages=messages)),))
        f.call("history-source", "c", 1, hit["digest"], "text", code=1)
        f.call("history-sources", "c", 1, "text", code=1)
        with f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'", original)
    cleared = f.terminal("history-index", "clear", reply=b"clear\n")
    assert cleared["paused"] and not cleared["documents"]
    with f.sql() as db:
        assert db.execute("SELECT state FROM chats WHERE id='c'").fetchone() == original
    print("PASS context, opt-in UTF-8 sources, progress paging, draft budget, index, exact visible hits and stale source")



def tools(f):
    base, run = 2**40, "b" * 64
    raw = '{"text":"private-argument","token":"secret-field"}'
    with f.writer():
        f.chat("c", "second")
        with f.sql() as db:
            db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,allowed,status,started) "
                       "VALUES(?,'c','write_file',?,?,0,'denied',123)", (base, raw, sha(raw)))
            db.executemany("INSERT INTO tool_records(id,chat,run,proposal,call_id,name,arguments,result,"
                           "result_sequence,stage,outcome,grant_id,wait_ms,started,execution_ms,committed_ms,created)"
                           "VALUES(?,'c',?,?,?,?,?,?,?,?,?,?,7,123,4,5,120)", [
                               (base+i, run, 2*i+1, "private-call%d" % i, "write_file" if i == 50 else "read_file",
                                raw, "private-response", 2*i+2, "denied" if i == 50 else "committed",
                                "denied" if i == 50 else "completed", base if i == 50 else None) for i in range(51)])
            db.execute("INSERT INTO tool_execution_facts VALUES(?,'completed','private-response',16,NULL,'completed')",
                       (base+49,))
            db.execute("UPDATE tool_records SET diagnostic=? WHERE id=?", (json.dumps(dict(
                cause="timeout", budgetMs=10, waitMs=12, reason="private-reason")), base+49))
        first = f.call("history-tools", "c")
        assert first["has_more"] and first["next_before"] == base+1
        second = f.call("history-tools", "c", "before", first["next_before"])
        assert not second["has_more"] and second["next_before"] == base
        assert [x["id"] for x in first["items"] + second["items"]] == list(range(base+50, base-1, -1))
        denied, = f.call("--stdin", "history-tools", "c", "stage", "denied", "run", run, body=b"WRITE")["items"]
        assert denied["id"] == base+50 and denied["grantID"] == base and denied["outcome"] == "denied"
        assert not f.call("history-tools", "c", "run", "a" * 64)["items"]
        assert not f.call("--stdin", "history-tools", "c", body=b"WRITE\n")["items"]
        for seq in (101, 102):
            assert f.call("history-locate", "c", seq)["items"] == [denied]
            assert not f.call("history-locate", "c", seq, "before", base+50)["items"]
        detail = f.call("history-tool", "c", base+50)
        assert not detail["grantAllowed"] and detail["grantStatus"] == "denied" and not detail["unknownEffect"]
        assert detail["argumentBytes"] == len(raw.encode()) and detail["resultBytes"] == 16
        with_execution = f.call("history-tool", "c", base+49)
        assert with_execution["execution"] == dict(status="completed", outputBytes=16, postStatus="completed", omitted=False)
        assert with_execution["diagnostic"] == dict(cause="timeout", budgetMs=10, waitMs=12)
        f.call("history-tool", "second", base+50, code=1)
        with f.sql() as db:
            db.execute("UPDATE tool_records SET stage='private-stage' WHERE id=?", (base,))
        f.call("history-tool", "c", base, code=1)
    print("PASS 64-bit tool paging, source/result location, denial, diagnostic and execution projections")


def excerpts(f):
    # 索引允许大于只读请求帧的原文。正文不可被当成二次请求参数，资料引用也不能成为聊天摘录。
    text = "longneedle private-message \n" + "大文本\n" * 8000
    assert 65536 < len(text.encode()) < 262144
    messages = [dict(role="user", content="private-system", _dunlin_reference=dict(kind="reference")),
                dict(role="assistant", content=text, _dunlin_time=2000),
                dict(role="user", content="private-system", _dunlin_display="private-message", _dunlin_time=2001)]
    with f.writer():
        f.chat("long")
        with f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='long'", (json.dumps(dict(active=False, messages=messages)),))
    f.terminal("history-index", "rebuild", reply=b"rebuild\n")
    assert f.call("history-index", "batch", 10)["documents"] == 3
    with f.writer():
        assert not f.call("--stdin", "history-retrieve", "since", 2001, body=b"longneedle")["items"]
        assert not f.call("--stdin", "history-retrieve", "project", "other", body=b"longneedle")["items"]
        hit, = f.call("--stdin", "history-retrieve", "since", 2000, body=b"longneedle")["items"]
        assert hit == dict(chat="long", role="assistant", digest=sha(text), sequence=1, time=2000)
        assert not f.call("--stdin", "history-retrieve", body=b"system")["items"]
        f.call("history-source", "long", 0, sha("private-system"), "text", code=1)
        result = f.call("history-source", "long", 1, hit["digest"], "text", private=True)
        assert [row["text"] for row in result["items"]] == [text, "private-message"]
    print("PASS long exact source across the frame boundary, date/project filters, no private reference or hidden input")



def trace(f):
    base, segment, run = 2**40, "%032x" % 51, "b" * 64
    with f.writer():
        f.chat("c", "second")
        assert not f.call("trace-segments", "c")["items"]
        with f.sql() as db:
            key, = db.execute("SELECT epoch FROM trace_chat_epochs WHERE chat='c'").fetchone()
        with f.sql("trajectory.sqlite") as db:
            db.executemany("INSERT INTO segments(rowid,id,chat,run,model,protocol,started,duration,source_start,"
                           "source_end,status,partial,model_attempts) VALUES(?,?,?,?,'private-route','chat',123,"
                           "456,0,1,'completed',0,1)", [
                               (base+i, "%032x" % i, key, run if i == 51 else "%064x" % i) for i in range(1, 52)])
            events = [("model.request", dict(content="private-system", grant=55, allowed=True))] * 48
            events += [("private-stage", dict(allowed=True)), ("model.metrics", dict(
                input_tokens=12, output_tokens=7, total_tokens=19, usage_present=1, text="private-response")),
                ("approval.decision", dict(allowed=False, committed=True, grant=42, via="manual", wait_ms=30,
                                           args="private-argument", diagnostic="secret-field"))]
            db.executemany("INSERT INTO events(id,segment,kind,ms,attempt,body,partial) VALUES(?,?,?,30,1,?,0)",
                           [(base+i, segment, kind, json.dumps(body)) for i, (kind, body) in enumerate(events, 1)])
        status = f.call("trace-status")
        assert status["available"] and status["segments"] == 51 and status["capture"] and status["enabled"]
        head = f.call("trace-segments", "c")
        assert head["has_more"] and head["next_before"] == base+2
        tail = f.call("trace-segments", "c", "before", base+2)
        assert not tail["has_more"] and tail["items"][0]["cursor"] == base+1
        assert [head["items"][0]] == f.call("trace-segments", "c", "run", run)["items"]
        page = f.call("trace-events", "c", segment)
        assert page["has_more"] and page["next_before"] == base+2
        decision, usage, unknown, sample = page["items"][:4]
        assert decision == dict(id=base+51, kind="approval.decision", partial=False, ms=30, attempt=1,
                                allowed=False, committed=True, via="manual", grant=42, wait_ms=30)
        assert usage["total_tokens"] == 19 and usage["input_tokens"] == 12
        assert unknown["kind"] == "other" and "allowed" not in unknown
        assert sample["kind"] == "model.request" and "grant" not in sample and "allowed" not in sample
        assert f.call("--stdin", "trace-events", "c", segment, "kind", "approval.", body=b"manual")["items"] == [decision]
        last = f.call("trace-events", "c", segment, "before", base+2)
        assert last["next_before"] == base+1 and not last["has_more"]
        first = f.call("trace-follow", "c", segment)
        assert first["has_more"] and first["next_after"] == base+50 and first["items"][0]["id"] == base+1
        next_page = f.call("trace-follow", "c", segment, first["next_after"])
        assert len(next_page["items"]) == 1 and next_page["next_after"] == base+51 and not next_page["has_more"]
        assert "allowed" not in next_page["items"][0]
        assert not f.call("trace-follow", "c", segment, base+51)["items"]
        export = f.call("trace-export", "c", segment)
        assert export["items"] == page["items"] + last["items"]
        assert export["metadata"]["run"] == run and not export["payloadsIncluded"]
        for cmd in ("trace-follow", "trace-events", "trace-export"):
            f.call(cmd, "second", segment, code=1)
    f.terminal("trace-clear", "c", reply=b"yes\n", code=1)
    assert f.call("trace-status")["segments"] == 51
    assert not f.terminal("trace-config", "capture", "off", reply=b"configure\n")["capture"]
    assert f.terminal("trace-config", "quota", 1048576, reply=b"configure\n")["quota"] == 1048576
    assert f.terminal("trace-clear", "c", reply=b"clear\n")["cleared"]
    assert not f.call("trace-status")["segments"]
    assert not f.terminal("trace-config", "enabled", "off", reply=b"configure\n")["enabled"]
    print("PASS trace pagination in both directions, event projection, scoped export, capture, quota and confirmed clear")



def file_rows(f):
    f.chat("c", "second")
    main = f.work / "private-filename.txt"
    other = f.work / "private-filename-new.txt"
    for path in (main, other):
        path.write_text("private-after")
    base, root = 2**40, f.work.stat()
    with f.sql() as db:
        db.executemany("INSERT INTO file_history_blobs VALUES(?,?,?)",
                       [(sha(v), v, len(v)) for v in ("", "private-before", "private-after")])
        db.executemany("INSERT INTO file_operations(rowid,id,chat,run,call_id,proposal,grant_id,project,root,device,"
                       "inode,path,operation,before_hash,after_hash,existed,after_exists,args_hash,state,detail,revision)"
                       "VALUES(?,?,'c',?,'private-call',?,0,'',?,?,?,?,'write_file',?,?,?,1,?,?,'private-reason',2)", [
                           (base+i, "%064x" % i, "a"*64, i, str(f.work), str(root.st_dev), str(root.st_ino),
                            other.name if i == 50 else main.name, sha("" if i == 50 else "private-before"),
                            sha("private-after"), int(i != 50), sha("private-argument"),
                            "unknown" if i == 50 else "applied") for i in range(1, 52)])
        db.execute("INSERT INTO file_stage_cleanup(id,root,device,inode,path,after_hash) VALUES(?,?,?,?,?,?)",
                   ("d"*64, str(f.work), "0", "0", "private-filename-missing", sha("private-after")))
    return main, other, "%064x" % 51, "%064x" % 50


def files(f):
    with f.writer():
        main, other, receipt, unknown = file_rows(f)
        assert f.call("receipt-status")["operations"] == 51
        pending, = f.call("receipt-pending")["items"]
        assert pending["id"] == "d"*64 and set(pending) == {"id", "created"}
        first = f.call("receipt-list", "c")
        assert first["has_more"] and first["next_before"] == 2**40+2
        assert first["items"][0]["id"] == receipt and first["items"][1]["state"] == "unknown"
        assert f.call("receipt-list", "c", "before", first["next_before"])["items"][0]["cursor"] == 2**40+1
        detail = f.call("receipt-detail", "c", receipt)
        assert detail["canRestore"] and detail["beforeBytes"] == 14 and detail["afterBytes"] == 13
        text = f.call("receipt-detail", "c", receipt, "text", private=True)
        assert text == dict(detail, before="private-before", after="private-after", path=main.name)
        f.call("receipt-detail", "second", receipt, "text", code=1)
        f.call("receipt-preview", "second", receipt, code=1)
        f.call("receipt-preview", "c", receipt, "acknowledge-unknown", code=1)
        f.call("receipt-preview", "c", unknown, code=1)
        assert f.call("receipt-detail", "c", unknown)["unknownAcknowledgementRequired"]
        preview = f.call("receipt-preview", "c", receipt)
        assert preview["action"] == "restore" and len(preview["review"]) == 64
        args = ("receipt-restore", "c", receipt, preview["review"])
        f.terminal(*args, reply=b"restore\n", code=69)
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM file_restore_plans").fetchone() == (0,)
            db.execute("UPDATE chats SET state=? WHERE id='c'", (json.dumps(dict(active=True, messages=[])),))
        for item, extra in [(receipt, ()), (unknown, ("acknowledge-unknown",))]:
            f.call("receipt-preview", "c", item, *extra, code=1)
        with f.sql() as db:
            db.execute("UPDATE chats SET state=NULL WHERE id='c'")
    for wrong in (b"\n", b"yes\n", b"restore extra\n", b"restore\x00\n"):
        f.terminal(*args, reply=wrong, code=1)
    f.terminal("receipt-restore", "c", receipt, "f"*64, reply=b"", prompt=False, code=69)
    assert main.read_text() == "private-after"
    f.terminal(*args, reply=b"restore\n", during=lambda: main.write_text("external change"), code=69)
    assert main.read_text() == "external change" and f.call("receipt-detail", "c", receipt)["currentState"] == "conflict"
    f.call("receipt-preview", "c", receipt, code=1)
    main.write_text("private-after")
    displaced = f.base / "displaced"
    f.work.rename(displaced)
    f.work.mkdir(mode=0o700)
    main.write_text("private-after")
    assert f.call("receipt-detail", "c", receipt)["currentState"] == "project_unavailable"
    f.call("receipt-preview", "c", receipt, code=1)
    assert main.read_text() == (displaced / main.name).read_text() == "private-after"
    f.work.rename(f.base / "replacement")
    displaced.rename(f.work)
    # 合成故障在写宿主持锁时安装，避免不同 SQLite 版本交替独占变更日志格式。
    with f.writer(), f.sql() as db:
        assert db.execute("SELECT count(*) FROM file_restore_plans").fetchone() == (0,)
        db.execute("CREATE TRIGGER owned_failure BEFORE INSERT ON file_operations WHEN NEW.operation='restore_file' "
                   "BEGIN SELECT RAISE(ABORT,'secret-field'); END")
    f.terminal(*args, reply=b"restore\n", code=1)
    assert main.read_text() == "private-after"
    with f.writer(), f.sql() as db:
        assert db.execute("SELECT consumed FROM file_restore_plans").fetchall() == [(1,)]
        assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (51,)
        db.execute("DROP TRIGGER owned_failure")

    def no_writer():
        # 等待终端答复时，其他宿主仍能取得完整写租约。
        with f.writer():
            assert f.request("receipts.detail", chat="c", id=receipt)["canRestore"]

    restored = f.terminal(*args, reply=b"restore\n", during=no_writer)
    assert restored["parent"] == receipt and restored["operation"] == "restore_file"
    assert restored["state"] == "applied" and main.read_text() == "private-before"
    with f.writer(), f.sql() as db:
        assert db.execute("SELECT consumed FROM file_restore_plans").fetchall() == [(2,)]
        assert db.execute("SELECT parent FROM file_operations WHERE id=?", (restored["id"],)).fetchone() == (receipt,)
    assert not f.call("receipt-detail", "c", receipt)["canRestore"]

    def undo(item, *ack):
        check = f.call("receipt-preview", "c", item, *ack)
        assert check["canRestore"] and check["action"] == ("remove" if ack else "restore")
        return f.terminal("receipt-restore", "c", item, check["review"], *ack, reply=b"restore\n")

    assert undo(restored["id"])["parent"] == restored["id"] and main.read_text() == "private-after"
    f.terminal(*args, reply=b"", prompt=False, code=69)
    removed = undo(unknown, "acknowledge-unknown")
    assert not removed["afterExists"] and not other.exists() and removed["parent"] == unknown
    assert undo(removed["id"])["afterExists"] and other.read_text() == "private-after"
    assert f.call("receipt-detail", "c", unknown)["state"] == "unknown"
    cleanup = f.terminal("receipt-cleanup", reply=b"cleanup\n")
    assert cleanup["pendingStages"] == 1 and cleanup["cleaned"] == 0
    assert main.read_text() == other.read_text() == "private-after"
    print("PASS receipt scopes, real undo/redo/remove, active and replaced workspace, stale review, journal failure and cleanup")



def abandon(f):
    run = "a"*64
    token = "acknowledge-unknown"
    marker = f.work / "private-filename.txt"
    marker.write_text("private-before")
    initial = marker.stat()
    raw = enc(dict(path=marker.name, text="private-argument", expected_sha256=sha(marker.read_text()))).decode()
    call = dict(id="private-call", type="function", function=dict(name="write_file", arguments=raw))
    messages = [dict(role="user", content="private-message"), dict(role="assistant", content=None, tool_calls=[call])]
    state = dict(active=True, messages=messages, status=5, _dunlin_run=run, pending=call["id"],
                 pending_arguments=raw, detail="private-reason")
    with f.writer():
        f.chat("c")
        with f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'", (json.dumps(state),))
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES(?,'c','fixture','{}','unknown')",
                       (run,))
            db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,outcome)"
                       "VALUES('c',?,1,?,'write_file',?,'unknown','unknown')", (run, call["id"], raw))
        initial_view = f.call("recovery-inspect", "c")
        digest = initial_view["stateHash"]
        assert initial_view["active"] and initial_view["pending"] and initial_view["run"] == run
        assert not initial_view["unknownCount"] and not initial_view["parallelReads"]
        assert f.call("history-tool", "c", 1)["unknownEffect"]
        blocked, = f.call("history-outcomes", "c")["items"]
        assert blocked["requiresRecovery"] and not blocked["canContinue"] and blocked["outcome"] == "unknown"
        assert "retryRun" not in blocked and "resumeRun" not in blocked
        f.terminal("recovery-abandon", "c", digest, token, reply=b"abandon\n", code=69)
    for options in ((), ("--chat-permissions",), ("--terminal-approval",)):
        for action in ("recovery-resume", "recovery-retry"):
            f.terminal(*options, "--revision", 1, action, "c", run, reply=b"", prompt=False, code=1)
    assert f.call("recovery-inspect", "c") == initial_view
    assert f.call("history-tool", "c", 1)["unknownEffect"]
    f.terminal("recovery-abandon", "c", digest, reply=b"", prompt=False, code=1)
    f.terminal("recovery-abandon", "c", "0"*64, token, reply=b"", prompt=False, code=69)
    f.terminal("recovery-abandon", "c", digest, token, reply=b"no\n", code=1)
    assert f.call("recovery-inspect", "c") == initial_view

    def changed():
        with f.writer(), f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'", (json.dumps(dict(state, detail="changed")),))

    f.terminal("recovery-abandon", "c", digest, token, reply=b"abandon\n", code=69, during=changed)
    current = f.call("recovery-inspect", "c")
    assert current["stateHash"] != digest and current["pending"] and current["active"]
    saved = f.terminal("recovery-abandon", "c", current["stateHash"], token, reply=b"abandon\n")
    assert saved["unknownCount"] == 1 and not saved["active"] and not saved["pending"] and saved["run"] == run
    assert f.call("recovery-inspect", "c") == saved and saved["stateHash"] != current["stateHash"]
    f.terminal("recovery-abandon", "c", digest, token, reply=b"", prompt=False, code=69)
    event, = f.call("trace-segments", "c", "run", run)["items"]
    assert event["status"] == "abandoned_unknown"
    rows = f.call("trace-events", "c", event["id"])["items"]
    stamp, = [row for row in rows if row["kind"] == "recovery.abandoned"]
    assert stamp["unknown_effect_retained"] and not stamp["old_invocation_replayed"]
    with f.writer(), f.sql() as db:
        assert db.execute("SELECT run,call_id,args_hash,state FROM abandoned_effects").fetchall() == [
            (run, call["id"], sha(raw), "unknown")]
        assert db.execute("SELECT type,body FROM conversation_events WHERE type='run.abandoned'").fetchall() == [
            ("run.abandoned", "unknown_external_effect_retained")]
        assert db.execute("SELECT status FROM run_records").fetchall() == [("abandoned_unknown",)]
        assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        doc = json.loads(db.execute("SELECT state FROM chats WHERE id='c'").fetchone()[0])
        assert doc["messages"][:2] == messages and len(doc["messages"]) == 3
        assert doc["messages"][-1]["_dunlin_observation"] == "unknown" and "pending" not in doc
    assert marker.read_text() == "private-before" and marker.stat().st_mtime_ns == initial.st_mtime_ns
    print("PASS explicit unknown acknowledgement, busy writer, changed checkpoint, durable abandonment, no action replay")



class Peer(ThreadingMixIn, HTTPServer):
    daemon_threads = True
    allow_reuse_address = False


class Wire(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        query = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(query)
        if self.headers.get("Authorization"):
            self.server.unexpected_auth = True
        mode = self.server.mode
        if mode == "failure":
            self.send_error(400, "private-reason")
            return
        tool = mode in ("write", "invalid", "read", "display", "plan", "batch", "external")
        interrupted = mode == "interrupt"
        message = dict(content="transient" if interrupted else "resumed")
        if tool:
            name = "read_file" if mode == "read" else "write_file"
            args = dict(path="must-not-exist.txt", text="private-argument", expected_sha256="new")
            if mode == "read":
                args = dict(path="owned.txt")
            elif mode == "external":
                name, args = "read_file", dict(path=str(self.server.external))
            elif mode == "display":
                args["text"] += "\x1b[2J\u202e\n\t"
            elif mode == "plan":
                name, args = "exit_plan_mode", dict(plan="# Review\nprivate-argument")
            elif mode == "invalid":
                # 保留首次失败输入，区分校验前拒绝执行与明确拒绝审批。
                args["content"] = args.pop("text")
            message = dict(tool_calls=[dict(index=0, id="private-call", type="function", function=dict(
                name=name, arguments=json.dumps(args, ensure_ascii=False)))])
            if mode == "batch":
                message["tool_calls"][0]["index"] = 1
                message["tool_calls"].insert(0, dict(index=0, id="first-read", type="function",
                    function=dict(name="inspect_environment", arguments='{"programs":[]}')))
            self.server.mode = "failure" if mode == "read" else "ok"
        finish = None if interrupted else "tool_calls" if tool else "stop"
        if query.get("stream"):
            frame = enc(dict(choices=[dict(index=0, delta=message, finish_reason=finish)]))
            body = b"data: " + frame + b"\n\n" + (b"" if interrupted else b"data: [DONE]\n\n")
        else:
            body = enc(dict(choices=[dict(index=0, message=dict(message, role="assistant"), finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if query.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body) + (128 if interrupted else 0)))
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()
        if interrupted:
            self.connection.shutdown(socket.SHUT_RDWR)
            self.close_connection = True


@contextmanager
def loopback(f, *chats, unbound=False):
    peer = Peer(("127.0.0.1", 0), Wire)
    peer.requests, peer.mode, peer.unexpected_auth = [], "ok", False
    thread = threading.Thread(target=peer.serve_forever, daemon=True)
    thread.start()
    try:
        with f.writer():
            if unbound:
                for chat in chats:
                    assert sdk.dc_add_chat(f.db, chat.encode(), b"private-title", b"")
            else:
                f.chat(*chats)
            configuration(f, peer.server_port, *chats)
        yield peer
        assert not peer.unexpected_auth
    finally:
        peer.shutdown()
        peer.server_close()
        thread.join(3)
        assert not thread.is_alive()


def failed_turn(f, server, chat, mode, tools="noTools", terminal_review=False):
    server.mode = mode
    previous = len(server.requests)
    with f.writer():
        cfg = f.request("config.model", id="m", revision=1)
        cfg.update(stream=mode == "interrupt", desktop_tools=tools)
        if terminal_review:
            cfg.update(desktop_terminal_review=True)
        committed = I()
        response = unpack(sdk.dc_run_message_with_secret(f.db, chat.encode(), enc(cfg), b"private-message", None,
                                                        b"", None, C.byref(committed)))
        assert response["status"] == "failed" and committed.value == 1 and len(server.requests) == previous + 1
        assert [message["content"] for message in unpack(sdk.dc_messages(f.db, chat.encode()))] == ["private-message"]
        offer, = f.call("history-outcomes", chat)["items"]
        assert f.call("history-outcomes", chat, "through", 0)["items"] == [offer]
        assert offer["message"] == offer["through"] == 0
        key, other = ("resumeRun", "retryRun") if mode == "interrupt" else ("retryRun", "resumeRun")
        assert key in offer and other not in offer, offer
        return offer[key]


def proposal_result(f, chat, failed):
    row, = f.call("history-tools", chat)["items"]
    detail = f.call("history-tool", chat, row["id"])
    receipts = f.call("receipt-list", chat)["items"]
    created = (f.work / "must-not-exist.txt").exists()
    with f.writer(), f.sql() as db:
        grants, allowed = db.execute("SELECT count(*),coalesce(sum(allowed),0) FROM grant_records WHERE chat=?",
                                     (chat,)).fetchone()
        effects, = db.execute("SELECT count(*) FROM file_operations WHERE chat=?", (chat,)).fetchone()
    # 输出限于宿主固定错误和已筛选的枚举、数量。请求、参数、路径、正文及原始回执均不写测试日志。
    print("PROBE", chat, failed["text"], "stage", row["stage"], "outcome", row.get("outcome"),
          "grantStatus", detail.get("grantStatus"), "grants", grants, "allowed", allowed,
          "records", effects, "file_created", created, flush=True)
    assert row["name"] == "write_file" and not created and not receipts and not effects and not allowed
    assert "execution" not in detail and not detail["unknownEffect"]
    return row, detail, grants


def await_prompt(process, master, prompt):
    # 失败只记录等待的固定提示和退出状态，不把私有终端内容带进日志。
    display = b""
    while prompt not in display:
        ready = select.select([master, process.stdout], [], [], 10)[0]
        assert master in ready, ("missing review prompt", prompt, process.poll())
        display += os.read(master, 4096)
        assert len(display) < 262144
    for hidden in (b"secret-field", b"private-message", b"private-call", b"127.0.0.1", b"credentialID",
                   b"\x1b", b"\xe2\x80\xae"):
        assert hidden not in display
    return display


def check_terminals(f, args):
    # 输出重定向、管道答复或两个不同终端都不能组成审批通道。
    first, tty = pty.openpty()
    second, other = pty.openpty()
    try:
        for source, sink in ((tty, subprocess.PIPE), (subprocess.PIPE, tty), (tty, other)):
            result = subprocess.run(f.command(args, "local"), env=f.env, cwd=f.base, stdin=source, stderr=sink,
                                    stdout=subprocess.PIPE, timeout=10)
            data = check_output(result.stdout, result.stderr or b"", args, result.returncode, 64, "local", False)
            assert "terminal" in data["text"]
        assert not select.select([first, second], [], [], 0)[0]
    finally:
        for fd in (first, tty, second, other):
            os.close(fd)


def refuse_write(f, chat, run, choice="deny"):
    def decline(process, master):
        offer = await_prompt(process, master, b"Type review to inspect this request. [deny]")
        assert b"Identity local" in offer and b"chat " + chat.encode() in offer and run.encode() in offer
        assert b"write_file" in offer and b"private-argument" not in offer and b"must-not-exist" not in offer
        assert os.fsencode(f.work) not in offer
        pending, = f.call("history-tools", chat, "stage", "awaiting")["items"]
        detail = f.call("history-tool", chat, pending["id"])
        assert detail["grantStatus"] == "awaiting" and not detail["grantAllowed"]
        assert "execution" not in detail and not (f.work / "must-not-exist.txt").exists()
        if choice == "rebind":
            # 人工查看前替换路径所指的目录，CLI 必须中止展示并拒绝。
            f.work.rename(f.base / "prior")
            f.work.mkdir(mode=0o700)
            os.write(master, b"review\n")
            return
        if choice == "empty":
            os.write(master, b"\n")
            return
        os.write(master, b"review\nno\n" if choice == "queued" else b"review\n")
        proposal = await_prompt(process, master, b"Type allow for this exact request. [deny]")
        assert b"must-not-exist.txt" in proposal and b"private-argument" in proposal
        assert b"expected_sha256" in proposal and b"write_file" in proposal
        assert os.fsencode(f.work) in proposal
        if choice == "queued":
            assert b"\\u202e" in proposal and b"\\u001b" in proposal
            assert not select.select([process.stdout], [], [], 0.25)[0] and process.poll() is None
            os.write(master, b"deny\n")
            return
        if choice == "cancel":
            process.send_signal(signal.SIGINT)
        elif choice == "timeout":
            # 仅在显式长测中等待真实的 120 秒，既不写终端也不改产品计时器。
            start = time.monotonic()
            assert process.wait(timeout=140) == 1
            elapsed = time.monotonic() - start
            assert 118 <= elapsed <= 140
            print("PASS no terminal input for", round(elapsed, 1), "seconds", flush=True)
        else:
            os.write(master, {"deny": b"deny\n", "nul": b"allo\0\n", "eof": b"\x04"}[choice])
    return decline


def review_timeout(f):
    with loopback(f, "timeout") as server:
        run = failed_turn(f, server, "timeout", "failure", "ask")
        server.mode = "write"
        result = f.terminal("--terminal-approval", "--revision", 1, "recovery-retry", "timeout", run,
                            reply=b"retry\n", code=1, decline=refuse_write(f, "timeout", run, "timeout"))
        row, detail, grants = proposal_result(f, "timeout", result)
        assert grants == 1 and "denied" in result["text"]
        assert row["stage"] == row["outcome"] == detail["grantStatus"] == "denied"
        assert not detail["grantAllowed"] and not list(f.work.iterdir())
        print("PASS terminal review timeout denied without file effects")


def model(f):
    with loopback(f, "stream", "retry", "deny", "invalid") as server:
        preview = f.call("--revision", 1, "--stdin", "history-budget", "stream", "m", body=b"private-message\n")
        assert preview["available"] and not server.requests
        for chat, mode, action in (("stream", "interrupt", "resume"), ("retry", "failure", "retry")):
            run = failed_turn(f, server, chat, mode)
            inspection = f.call("recovery-inspect", chat)
            assert inspection["run"] == run and inspection["active"] == (mode == "interrupt")
            command = "recovery-" + action
            args = ("--revision", 1, command, chat, run)
            count = len(server.requests)
            server.mode = "ok"
            f.call(*args, body=(action+"\n").encode(), code=64)
            check_terminals(f, args)
            f.terminal("--revision", 0, command, chat, run, reply=b"", prompt=False, code=69)
            f.terminal("--revision", 1, command, chat, "f"*64, reply=b"", prompt=False, code=1)
            f.terminal(*args, reply=b"no\n", code=1)
            with f.writer():
                f.terminal(*args, reply=(action+"\n").encode(), code=69)
            assert len(server.requests) == count and f.call("recovery-inspect", chat) == inspection
            result = f.terminal(*args, reply=(action+"\n").encode())
            assert result["status"] == "completed" and result["requestedRun"] == run
            assert (result["run"] == run) == (mode == "interrupt")
            assert len(server.requests) == count+1
            assert [m["content"] for m in server.requests[-1]["messages"] if m["role"] == "user"] == ["private-message"]
            if mode == "interrupt":
                assert server.requests[-1] == server.requests[-2]
            assert not f.call("recovery-inspect", chat)["active"]
            f.terminal(*args, reply=b"", prompt=False, code=1)
            assert len(server.requests) == count+1
            with f.writer():
                assert [m["content"] for m in unpack(sdk.dc_messages(f.db, chat.encode()))] == [
                    "private-message", "resumed"]
            print("PASS", command, "single HTTP continuation, saved messages, no new input, busy and stale rejection")
        run = failed_turn(f, server, "deny", "failure")
        server.mode = "write"
        denial = f.terminal("--revision", 1, "recovery-retry", "deny", run, reply=b"retry\n", code=1,
                            decline=refuse_write(f, "deny", run))
        assert "denied" in denial["text"]
        denied, detail, grants = proposal_result(f, "deny", denial)
        assert denied["name"] == "write_file" and denied["outcome"] == "denied"
        assert "denied" in denial["text"] and denied["stage"] == "denied"
        assert grants == 1 and denied["grantID"] > 0
        assert not detail["grantAllowed"] and detail["grantStatus"] == "denied"
        assert not (f.work / "must-not-exist.txt").exists()
        assert not f.call("receipt-list", "deny")["items"]
        print("PASS new model write proposal denied, no file or file receipt")
        run = failed_turn(f, server, "invalid", "failure")
        server.mode = "invalid"
        failed = f.terminal("--revision", 1, "recovery-retry", "invalid", run, reply=b"retry\n", code=1)
        dropped, detail, grants = proposal_result(f, "invalid", failed)
        assert dropped["name"] == "write_file" and not (f.work / "must-not-exist.txt").exists()
        assert not f.call("receipt-list", "invalid")["items"]
        # write_file 的必填 text 在进入审批前校验。两个平台都应在上面验证明确拒批，
        # 此处要求参数错误没有产生任何授权，不能把未执行伪造成已经作出的审批决定。
        assert "not executed" in failed["text"] and dropped["stage"] == "not_executed"
        assert "grantID" not in dropped and "outcome" not in dropped
        assert grants == 0 and "grantAllowed" not in detail and "grantStatus" not in detail
        record, = f.call("trace-segments", "invalid", "run", dropped["run"])["items"]
        events = f.call("trace-events", "invalid", record["id"])["items"]
        assert record["status"] == "completed" and any(e["kind"] == "tool.invalid_arguments" for e in events)
        print("PASS malformed write blocked and not reported as a successful command")


def review(f):
    cases = ("resume", "empty", "queued", "nul", "eof", "cancel", "rebind")
    with loopback(f, *cases, "frozen", "plan") as server:
        with f.writer():
            f.request("permissions.set", chat="frozen", mode="agent")
        run = failed_turn(f, server, "frozen", "interrupt", "ask")
        before = len(server.requests)
        # 聊天模式不能再替用户拒绝续接。真人取消时仍保留原检查点且不得发出请求。
        f.terminal("--revision", 1, "recovery-resume", "frozen", run, reply=b"no\n", code=1)
        assert len(server.requests) == before and f.call("recovery-inspect", "frozen")["active"]
        print("PASS declined continuation under frozen agent permissions retained before dispatch")

        with f.writer():
            f.request("plan.set", chat="plan", enabled=True, revision=0)
        run = failed_turn(f, server, "plan", "failure")
        server.mode = "plan"

        def dismiss(process, master):
            offer = await_prompt(process, master, b"Type review to inspect this request. [deny]")
            assert b"exit_plan_mode" in offer and b"private-argument" not in offer
            os.write(master, b"review\n")
            plan = await_prompt(process, master, b"[dismiss]")
            assert b"private-argument" in plan and sha("# Review\nprivate-argument").encode() in plan
            os.write(master, b"dismiss\n")

        failed = f.terminal("--revision", 1, "recovery-retry", "plan", run, reply=b"retry\n", code=1,
                            decline=dismiss)
        assert "denied" in failed["text"]
        with f.writer():
            entry, = f.request("plan.reviews", chat="plan")["items"]
            assert entry["state"] == "dismissed" and not f.request("grants.list", chat="plan")
        print("PASS live plan dismissal, exact digest, no tool grant")

        for chat in cases:
            resume = chat == "resume"
            action = "resume" if resume else "retry"
            run = failed_turn(f, server, chat, "interrupt" if resume else "failure", "ask")
            args = ("--revision", 1, "recovery-" + action, chat, run)
            reply = (action + "\n").encode()
            if chat == "queued":
                reply += b"review\n"
            server.mode = "display" if chat == "queued" else "write"
            rejected = f.terminal(*args, reply=reply, code=1, decline=refuse_write(f, chat, run, "deny" if resume else chat))
            row, detail, grants = proposal_result(f, chat, rejected)
            assert grants == 1 and not detail["grantAllowed"] and (row["run"] == run) == resume
            if chat == "cancel":
                assert "cancelled" in rejected["text"] and detail["grantStatus"] == "interrupted"
            else:
                assert "denied" in rejected["text"] and row["stage"] == row["outcome"] == detail["grantStatus"] == "denied"
            if chat == "rebind":
                assert not (f.base / "prior" / "must-not-exist.txt").exists()
            # 续接复用原运行号，两个片段分别记录中断和续接，整轮仍只能有一次审批。
            segments = f.call("trace-segments", chat, "run", row["run"])["items"]
            assert len({segment["id"] for segment in segments}) == len(segments) == (2 if resume else 1)
            events = [e for segment in segments for e in f.call("trace-events", chat, segment["id"])["items"]]
            decision, = [e for e in events if e["kind"] == "approval.decision"]
            assert decision["grant"] == row["grantID"] and decision["committed"] and not decision["allowed"]
            assert decision["interrupted"] == (chat == "cancel")
            if sys.platform == "darwin":
                assert decision["via"] == "manual" and any(e["kind"] == "approval.manual" for e in events)
        print("PASS review on resume/retry, explicit denial, empty, stale input, display escaping, NUL, EOF, SIGINT and replaced workspace")


def frozen_record(f, chat, run):
    # 辅助 SQL 先关，最后由宿主保留只读服务需要的 WAL 共享索引。
    with f.writer(), f.sql() as db:
        record, = db.execute("SELECT profile,snapshot FROM run_records WHERE chat=? AND id=?", (chat, run)).fetchall()
        return record


def permissions(f):
    choices = (("host", ()), ("chat", ("--chat-permissions",)), ("each", ("--terminal-approval",)))
    matrix = [(mode, action, key, flags) for mode in ("agent", "full-access", "request")
              for action in ("resume", "retry") for key, flags in choices]
    chats = ["-".join(row[:3]) for row in matrix]
    with loopback(f, *chats) as server:
        with f.writer():
            for chat, (mode, _, _, _) in zip(chats, matrix):
                assert f.request("permissions.set", chat=chat, mode=mode)["mode"] == mode
        for chat, (mode, action, key, flags) in zip(chats, matrix):
            resume = action == "resume"
            run = failed_turn(f, server, chat, "interrupt" if resume else "failure", "ask")
            original = frozen_record(f, chat, run)
            assert json.loads(original[1])["_permission_mode"] == mode
            count = len(server.requests)
            server.mode = "ok"
            args = (*flags, "--revision", 1, "recovery-" + action, chat, run)
            if flags:
                f.call(*args, body=(action + "\n").encode(), code=64)
                f.call("--stdin", *args, body=b"private-message", code=64)
            assert len(server.requests) == count
            check = f.read("local", "recovery.inspect", chat=chat)["data"]
            if resume and key == "each" and mode != "request" and not check.get("terminalReviewOverride"):
                # 不具备运行时附加约束的旧服务只能拒绝。不能把拒绝计为逐次复审已生效。
                blocked = f.terminal(*args, prompt=False, reply=b"", code=1)
                assert "terminal review support" in blocked["text"] and len(server.requests) == count
                assert f.read("local", "recovery.inspect", chat=chat)["data"] == check
                assert frozen_record(f, chat, run) == original
                print("BLOCKED legacy service lacks frozen terminal review", mode, action, key, flush=True)
                continue
            saved = f.terminal(*args, reply=(action + "\n").encode(), policy=(mode, key == "each"))
            assert saved["status"] == "completed" and saved["requestedRun"] == run
            assert (saved["run"] == run) == resume and len(server.requests) == count + 1
            assert f.read("local", "permissions.get", chat=chat)["data"]["mode"] == mode
            assert frozen_record(f, chat, run) == original
            if resume:
                assert server.requests[-1] == server.requests[-2]
            else:
                snapshot = json.loads(frozen_record(f, chat, saved["run"])[1])
                assert snapshot["_permission_mode"] == mode
                assert snapshot["_public_settings"].get("desktop_terminal_review", False) is (key == "each")
            print("PASS permissions", mode, action, key, "unchanged original, single model request", flush=True)
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
        assert not list(f.work.iterdir())


def reviewed_once(f, chat, row, mode, forced=True):
    segments = f.call("trace-segments", chat, "run", row["run"])["items"]
    events = [e for segment in segments for e in f.call("trace-events", chat, segment["id"])["items"]]
    decision, = [e for e in events if e["kind"] == "approval.decision"]
    assert decision["grant"] == row["grantID"] and decision["committed"] and not decision["allowed"]
    if sys.platform == "darwin":
        policy, = [e for e in events if e["kind"] == "approval.envelope"]
        assert policy["grant"] == row["grantID"] and policy["mode"] == mode
        assert policy["effectiveMode"] == "request" and policy["recovered"] and policy["forcedReview"] is forced
        assert policy["reviewReason"] == ("terminal_review" if forced else "request_mode") and decision["via"] == "manual"
        print("PASS effective approval", mode, policy["effectiveMode"], policy["reviewReason"], decision["via"])


def review_override(f):
    # 用原本就会询问的 request 作为对照，区分冻结回合附加复审和普通聊天审批。
    # 只有当服务声明支持附加限制且对照组符合预期，才检查其他模式下的拒绝。
    modes = ("request", "agent", "full-access")
    chats = [mode + "-override" for mode in modes]
    with loopback(f, "ordinary", *chats) as server:
        for mode, chat in (("request", "ordinary"), *zip(modes, chats)):
            with f.writer():
                assert f.request("permissions.set", chat=chat, mode=mode)["mode"] == mode
            run = failed_turn(f, server, chat, "interrupt", "ask")
            before = frozen_record(f, chat, run)
            assert not json.loads(before[1])["_public_settings"].get("desktop_terminal_review")
            inspect = f.read("local", "recovery.inspect", chat=chat)["data"]
            supported = inspect.get("terminalReviewOverride") is True
            each = chat != "ordinary"
            option = "--terminal-approval" if each else "--chat-permissions"
            if mode != "request" and not supported:
                # permissions 已验证此处发起续接会被拒绝，不能企图用实际写入探测审批策略。
                continue
            server.mode = "write"
            failed = f.terminal(option, "--revision", 1, "recovery-resume", chat, run, code=1, reply=b"resume\n",
                                decline=refuse_write(f, chat, run), policy=(mode, each))
            row, detail, count = proposal_result(f, chat, failed)
            assert count == 1 and "denied" in failed["text"] and row["stage"] == row["outcome"] == "denied"
            assert detail["grantStatus"] == "denied" and not detail["grantAllowed"]
            reviewed_once(f, chat, row, mode, each and supported)
            assert f.read("local", "permissions.get", chat=chat)["data"]["mode"] == mode
            assert frozen_record(f, chat, run) == before
        print("PASS request-mode control and supported forced reviews, runtime override supported", supported)


def external_consent(f):
    # 使用夹具内部、工作区以外的自有文件。普通权限和临时路径授权相互独立。
    matrix = (("agent", "resume"), ("full-access", "retry"))
    with loopback(f, *(mode for mode, _ in matrix), unbound=True) as server:
        marker = f.base / "private-filename.txt"
        marker.write_text("private-before")
        server.external = marker

        def refuse_path(process, master):
            offer = await_prompt(process, master, b"Type review to inspect this request. [deny]")
            assert b"temporary_path_access" in offer and os.fsencode(marker) not in offer
            os.write(master, b"review\n")
            proposal = await_prompt(process, master, b"Type allow for this exact request. [deny]")
            assert b"private-filename.txt" in proposal and b"private-before" not in proposal
            assert b"Matching access can be reused until this run ends" in proposal
            os.write(master, b"deny\n")

        for mode, action in matrix:
            with f.writer():
                assert f.request("permissions.set", chat=mode, mode=mode)["mode"] == mode
            run = failed_turn(f, server, mode, "interrupt" if action == "resume" else "failure", "ask")
            original = frozen_record(f, mode, run)
            server.mode = "external"
            rejected = f.terminal("--chat-permissions", "--revision", 1, "recovery-" + action, mode, run,
                                  reply=(action + "\n").encode(), code=1, decline=refuse_path, policy=(mode, False))
            assert "denied" in rejected["text"] and frozen_record(f, mode, run) == original
            assert marker.read_text() == "private-before" and "private-before" not in json.dumps(server.requests)
            assert f.read("local", "permissions.get", chat=mode)["data"]["mode"] == mode
            with f.writer(), f.sql() as db:
                grant, = db.execute("SELECT tool,allowed,status FROM grant_records WHERE chat=?", (mode,)).fetchall()
                assert grant == ("temporary_path_access", 0, "denied")
                assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            if sys.platform == "darwin":
                segments = f.call("trace-segments", mode)["items"]
                events = [e for segment in segments for e in f.call("trace-events", mode, segment["id"])["items"]]
                guard, = [e for e in events if e["kind"] == "approval.envelope"]
                assert guard["mode"] == guard["effectiveMode"] == mode and not guard["forcedReview"]
                assert guard["reviewReason"] == "temporary_access" and guard["recovered"]
            print("PASS saved", mode, action, "preserved independent temporary access consent, no content sent")


def permission_guards(f):
    modes = ("agent", "full-access")
    matrix = [(mode, action) for mode in modes for action in ("resume", "retry")]
    chats = [mode + "-" + action for mode, action in matrix]
    with loopback(f, *chats, "changed", "unsettled") as server:
        for chat, (mode, action) in zip(chats, matrix):
            with f.writer():
                f.request("permissions.set", chat=chat, mode=mode)
            resume = action == "resume"
            # 续接已冻结的逐次复审不能被聊天选项解除。重试则以显式终端要求收紧本次运行。
            run = failed_turn(f, server, chat, "interrupt" if resume else "failure", "ask", terminal_review=resume)
            original = frozen_record(f, chat, run)
            assert json.loads(original[1])["_public_settings"].get("desktop_terminal_review", False) is resume
            option = "--chat-permissions" if resume else "--terminal-approval"
            server.mode = "write"
            failed = f.terminal(option, "--revision", 1, "recovery-" + action, chat, run, code=1,
                                reply=(action + "\n").encode(), decline=refuse_write(f, chat, run))
            row, detail, count = proposal_result(f, chat, failed)
            assert count == 1 and "denied" in failed["text"] and row["stage"] == row["outcome"] == "denied"
            assert detail["grantStatus"] == "denied" and not detail["grantAllowed"]
            reviewed_once(f, chat, row, mode)
            assert f.read("local", "permissions.get", chat=chat)["data"]["mode"] == mode
            assert frozen_record(f, chat, run) == original
        print("PASS original terminal review retained, explicit retry review enforced, saved modes unchanged")

        run = failed_turn(f, server, "changed", "failure", "ask")
        args = ("--revision", 1, "recovery-retry", "changed", run)
        before = len(server.requests)
        server.mode = "ok"

        def change():
            with f.writer():
                f.request("permissions.set", chat="changed", mode="agent")

        f.terminal("--chat-permissions", *args, during=change, reply=b"retry\n", code=69)
        assert len(server.requests) == before
        assert f.call("recovery-inspect", "changed")["run"] == run
        for options in (("--chat-permissions", "--terminal-approval"), ("--terminal-approval", "--chat-permissions"),
                        ("--terminal-approval", "--terminal-approval"), ("--chat-permissions", "--chat-permissions")):
            rejected = subprocess.run(f.command((*options, *args), "local"), env=f.env, cwd=f.base,
                                      input=b"", stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert rejected.returncode == 64
        assert len(server.requests) == before
        print("PASS changed permission invalidates confirmation, conflicting and repeated flags rejected")

        run = failed_turn(f, server, "unsettled", "failure", "ask")
        before = len(server.requests)
        snapshot = f.call("recovery-inspect", "unsettled")
        with f.writer(), f.sql() as db:
            # 注入尚未配对的工具事实，不能只依赖聊天中没有 pending 字段就重试。
            db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,started)"
                       "VALUES('unsettled',?,1,'private-call','write_file','{}','returned',1)", (run,))
        assert f.call("recovery-inspect", "unsettled") == snapshot and not snapshot["pending"]
        for options in ((), ("--chat-permissions",), ("--terminal-approval",)):
            blocked = f.terminal(*options, "--revision", 1, "recovery-retry", "unsettled", run,
                                 prompt=False, reply=b"", code=1)
            assert "unsettled" in blocked["text"]
        assert len(server.requests) == before and f.call("recovery-inspect", "unsettled") == snapshot
        record, = f.call("history-tools", "unsettled")["items"]
        assert record["stage"] == "returned" and not list(f.work.iterdir())
        print("PASS unsettled prior execution blocked before writer acquisition and model dispatch")


def stop_batch(root, chat, settings):
    # 子进程只在第一条只读回执持久化后退出。没有人工终端时，任何审批都拒绝。
    event = C.CFUNCTYPE(None, P, S, S)
    approval = C.CFUNCTYPE(I, P, S, S)

    class Hooks(C.Structure):
        _fields_ = [("user", P), ("event", event), ("approve", approval), ("cancelled", P)]

    @event
    def stop(_, kind, body):
        if kind == b"tool.finalized" and body == b"first-read":
            os._exit(79)

    hooks = Hooks(None, stop, approval(lambda *_: 0), None)
    db = sdk.dc_open(os.fsencode(root))
    assert db and sdk.dc_bind_identity(db, b"local")
    try:
        unpack(sdk.dc_run_message_with_secret(db, chat.encode(), enc(settings), b"private-message",
                                              C.byref(hooks), b"", None, C.byref(I())))
    finally:
        sdk.dc_close(db)
    raise AssertionError("first durable tool receipt missing")


def cold_batch(f, mode="request", stale=False):
    # 只有 macOS 的 chat.outcomes 会为进程中断的开放批次签发续接令牌。
    chat = "batch"
    with loopback(f, chat) as server:
        with f.writer():
            assert f.request("permissions.set", chat=chat, mode=mode)["mode"] == mode
            cfg = f.request("config.model", id="m", revision=1)
            cfg.update(stream=True, desktop_tools="ask")
        server.mode = "batch"
        child = multiprocessing.get_context("spawn").Process(target=stop_batch, args=(f.root, chat, cfg))
        child.start()
        try:
            child.join(25)
            assert child.exitcode == 79 and len(server.requests) == 1
        finally:
            if child.is_alive():
                child.terminate()
                child.join(5)
            child.close()
        with f.writer():
            offer, = f.read("local", "chat.outcomes", chat=chat)["data"]
            assert offer["interruptionKind"] == "tool_batch" and "resumeRun" in offer
            run = offer["resumeRun"]
            pending, committed = f.call("history-tools", chat, "run", run)["items"]
            assert pending["name"] == "write_file" and pending["stage"] == "proposed" and "grantID" not in pending
            assert committed["name"] == "inspect_environment" and committed["stage"] == "committed"
            assert committed["resultSequence"] == offer["through"]
        inspect = f.read("local", "recovery.inspect", chat=chat)["data"]
        saved = frozen_record(f, chat, run)
        assert json.loads(saved[1])["_permission_mode"] == mode
        args = ("--revision", 1, "recovery-resume", chat, run)
        if stale:
            # 仅改变数据库中这条提案的已等待事实。原会话摘要不变也须中止确认。
            def changed():
                with f.writer(), f.sql() as db:
                    db.execute("UPDATE tool_records SET wait_ms=1 WHERE id=?", (pending["id"],))

            f.terminal("--chat-permissions", *args, reply=b"resume\n", during=changed, code=69)
            assert f.read("local", "recovery.inspect", chat=chat)["data"] == inspect
            again = f.terminal("--chat-permissions", *args, prompt=False, reply=b"", code=1)
            assert "unsettled" in again["text"] and len(server.requests) == 1
            assert f.call("history-tools", chat, "run", run)["items"] == [dict(pending, waitMs=1), committed]
            assert frozen_record(f, chat, run) == saved and not list(f.work.iterdir())
            print("PASS changed proposal invalidated confirmation with unchanged checkpoint, no dispatch")
            return
        if mode != "request" and inspect.get("terminalReviewOverride") is not True:
            for flags in ((), ("--chat-permissions",), ("--terminal-approval",)):
                blocked = f.terminal(*flags, *args, prompt=False, reply=b"", code=1)
                assert "terminal review support" in blocked["text"] and len(server.requests) == 1
            assert f.read("local", "recovery.inspect", chat=chat)["data"] == inspect
            assert f.call("history-tools", chat, "run", run)["items"] == [pending, committed]
            assert frozen_record(f, chat, run) == saved and not list(f.work.iterdir())
            with f.writer(), f.sql() as db:
                assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
                assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            print("BLOCKED legacy service retained unreviewed interrupted batch", mode, "all three policies")
            return
        failed = f.terminal("--chat-permissions", "--revision", 1, "recovery-resume", chat, run,
                            reply=b"resume\n", code=1, decline=refuse_write(f, chat, run), policy=(mode, True))
        assert "denied" in failed["text"] and len(server.requests) == 1
        rejected, original = f.call("history-tools", chat, "run", run)["items"]
        assert committed == original and rejected["id"] == pending["id"] and rejected["stage"] == "denied"
        assert frozen_record(f, chat, run) == saved
        assert f.read("local", "permissions.get", chat=chat)["data"]["mode"] == mode
        if mode != "request":
            reviewed_once(f, chat, rejected, mode)
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT allowed,status FROM grant_records").fetchall() == [(0, "denied")]
            assert db.execute("SELECT count(*) FROM file_operations").fetchone() == (0,)
            assert db.execute("SELECT count(*) FROM tool_records").fetchone() == (2,)
        assert not list(f.work.iterdir())
        print("PASS interrupted batch retained the first committed read, reviewed only the pending write, no replay or dispatch")


def cold_guards(f):
    for mode in ("request", "agent", "full-access"):
        path = f.base / mode
        path.mkdir(mode=0o700)
        cold_batch(Fixture(path), mode, stale=mode == "request")


def paired(f):
    with loopback(f, "paired") as server:
        marker = f.work / "owned.txt"
        marker.write_text("private-before")
        server.mode = "read"
        with f.writer():
            cfg = f.request("config.model", id="m", revision=1)
            cfg.update(stream=False, desktop_tools="readOnly")
            committed = I()
            response = unpack(sdk.dc_run_message_with_secret(f.db, b"paired", enc(cfg), b"private-message", None,
                                                            b"", None, C.byref(committed)))
            assert response["status"] == "failed" and committed.value == 1 and len(server.requests) == 2
            record, = f.call("history-tools", "paired")["items"]
            assert record["stage"] == "committed" and record["outcome"] == "completed" and record["name"] == "read_file"
            offer, = f.call("history-outcomes", "paired")["items"]
            assert offer["retryRun"] == record["run"] and offer["through"] == record["resultSequence"]
            assert not f.call("history-outcomes", "paired", "through", 0)["items"]
            original, = [m for m in server.requests[1]["messages"] if m["role"] == "tool"]
            assert "private-before" in original["content"]
        marker.write_text("private-after")
        server.mode = "ok"
        saved = f.terminal("--revision", 1, "recovery-retry", "paired", record["run"], reply=b"retry\n")
        assert saved["run"] != record["run"] and len(server.requests) == 3
        assert [m for m in server.requests[2]["messages"] if m["role"] == "tool"] == [original]
        assert f.call("history-tools", "paired")["items"] == [record]
        assert marker.read_text() == "private-after"
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT count(*) FROM tool_records").fetchone() == (1,)
            assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (0,)
        print("PASS retry reused the exact old read result after the source changed, with a single tool record")


def manual(f):
    # 仅供真人在自己的同一终端复核。不要用伪终端脚本、替代输入或默认选项作出决定。
    if not sys.stdin.isatty() or not sys.stderr.isatty() or os.fstat(0).st_rdev != os.fstat(2).st_rdev:
        raise SystemExit(64)
    with loopback(f, "manual") as server:
        run = failed_turn(f, server, "manual", "failure")
        server.mode = "write"
        args = ("--revision", 1, "recovery-retry", "manual", run)
        print("Local fixture only. The proposed write targets one new file in an isolated temporary workspace.",
              file=sys.stderr, flush=True)
        # CLI 直接继承键盘与终端，只捕获公开的 JSON 结果。
        process = subprocess.run(f.command(args, "local"), env=f.env, cwd=f.base, stdout=subprocess.PIPE)
        assert process.returncode in (0, 1)
        result = check_output(process.stdout, b"", args, process.returncode, process.returncode, "local", False)
        if process.returncode:
            row, detail, grants = proposal_result(f, "manual", result)
            assert "denied" in result["text"] and row["stage"] == detail["grantStatus"] == "denied" and grants == 1
            print("PASS human denial, affirmative path unverified")
            return
        assert result["status"] == "completed" and result["run"] != run and result["requestedRun"] == run
        row, = f.call("history-tools", "manual")["items"]
        detail = f.call("history-tool", "manual", row["id"])
        assert row["name"] == "write_file" and row["stage"] == "committed" and row["outcome"] == "completed"
        # 单次许可在执行时为 issued_once，工具结算后必须到期，不能被下一次调用复用。
        assert detail["grantAllowed"] and detail["grantStatus"] == "expired"
        assert detail["execution"]["status"] == detail["execution"]["postStatus"] == "completed"
        assert (f.work / "must-not-exist.txt").read_bytes() == b"private-argument"
        receipt, = f.call("receipt-list", "manual")["items"]
        assert receipt["id"] == detail["fileReceiptID"] and receipt["operation"] == "write_file"
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT allowed FROM grant_records WHERE chat='manual'").fetchall() == [(1,)]
            assert db.execute("SELECT count(*) FROM file_operations WHERE chat='manual'").fetchone() == (1,)
            assert db.execute("SELECT grant_id,id,state FROM file_operations WHERE chat='manual'").fetchall() == [
                (detail["grantID"], receipt["id"], "applied")]
        print("PASS human decision, one grant, one file operation, exact bytes and receipt")


if __name__ == "__main__":
    cases = {case.__name__: case for case in (
        arguments, sdk_reader, views, excerpts, tools, trace, files, abandon, model, paired, review, permissions,
        permission_guards, review_override, external_consent)}
    if sys.platform == "darwin":
        cases["cold_batch"] = cold_batch
        cases["cold_guards"] = cold_guards
    if sys.argv[3:] == ["manual"]:
        cases = {"manual": manual}
    if sys.argv[3:] == ["review_timeout"]:
        cases = {"review_timeout": review_timeout}
    print("Platform", sys.platform, os.uname().machine, sys.version.split()[0])
    for file in [cli, library, __file__]:
        print(hashlib.sha256(Path(file).read_bytes()).hexdigest(), file)
    for label in sys.argv[3:] or cases:
        print("RUN", label, flush=True)
        with tempfile.TemporaryDirectory(prefix="q21-history-") as path:
            cases[label](Fixture(Path(path)))
