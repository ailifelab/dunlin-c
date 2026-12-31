"""使用隔离身份、真实桌面 C 库、CLI 和回环响应，验证协作命令与持久结果。"""
from contextlib import contextmanager
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import pty
import select
import signal
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

cli, library = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:3])
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, arguments, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P), ("dc_close", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], I), ("dc_run_with_secret", [P, S, S, S, P, S], P),
    ("dc_agent_execute", [P, S, S, S, P], P), ("dc_messages", [P, S], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = arguments, result


def encode(obj):
    return json.dumps(obj, ensure_ascii=False).encode()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def data(raw):
    reply = take(raw)
    assert reply["ok"], reply.get("error")
    return reply.get("data")


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def isolate(base):
    home = base / "home"
    home.mkdir(mode=0o700)
    os.environ.update(HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_CONFIG_HOME=str(home),
                      XDG_DATA_HOME=str(home), XDG_CACHE_HOME=str(home), TMPDIR=str(base) + "/",
                      NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")


class Store:
    def __init__(self, base, port):
        self.base, self.root = base, base / "profiles"
        self.root.mkdir(mode=0o700)
        self.argv = [cli, "--desktop-data", str(self.root), "--json", "--identity", "local"]
        with self.writer() as db:
            route = dict(endpoint="http://127.0.0.1:%s/v1" % port, authentication="none",
                         protocolName="chat", id="m", name="Fixture", model="wire",
                         systemPrompt="PRIVATE_SYSTEM", maxOutput=512, contextLimit=16384)
            revision = self.request(db, "config.save", models=[route], providers=[], revision=0)["revision"]
            assert revision == 1
            self.settings = self.request(db, "config.model", id="m", revision=1)
            self.settings.update(stream=False, desktop_tools="noTools")
            for project in ("project", "other"):
                work = base / ("private-folder-" + project)
                work.mkdir(mode=0o700)
                self.request(db, "projects.create", id=project, name=project, path=str(work),
                             model="m", policy="ask", context=[], instructions="PRIVATE_INSTRUCTION",
                             bookmark="PRIVATE_BOOKMARK")
                names = ("sender", "receiver", "archived") if project == "project" else ("foreign",)
                for chat in names:
                    assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
                    self.request(db, "chats.update", id=chat, field="model", value="m")
            self.request(db, "chats.update", id="archived", field="archived", value=True)
            self.request(db, "chats.update", id="receiver", field="draft", value="PRIVATE_DRAFT")
            self.work = base / "private-folder-project"

    @contextmanager
    def writer(self):
        catalog = sdk.dc_identity_open(os.fsencode(self.root))
        assert catalog
        db = sdk.dc_open(os.fsencode(self.root))
        try:
            assert db
            yield db
        finally:
            if db:
                sdk.dc_close(db)
            sdk.dc_identity_close(catalog)

    @staticmethod
    def request(db, op, **kwargs):
        return data(sdk.dc_workspace_request(db, encode(dict(op=op, **kwargs))))

    def read(self, op, **kwargs):
        return data(sdk.dc_read_view(os.fsencode(self.root), encode(dict(op=op, **kwargs))))

    @staticmethod
    def check(args, child, stdout, stderr, code):
        for marker in (b"PRIVATE_SYSTEM", b"PRIVATE_INSTRUCTION", b"PRIVATE_DRAFT", b"PRIVATE_BOOKMARK",
                       b"private-folder-", b"127.0.0.1", b"credentialID", b"credentialRevision",
                       b"desktop_auth", b"systemPrompt", b"PRIVATE_BAD", b"PRIVATE_REPLY", b"synthetic-private-"):
            assert marker not in stdout + stderr, (args[0], marker)
        assert child.returncode == code, (args, child.returncode, code, stdout[:500], stderr[:300])
        assert len(stdout.splitlines()) == 1, (args, stderr[:250])
        result = json.loads(stdout)
        assert isinstance(result, dict)
        if code:
            assert result["status"] == "error" and result["text"], result
        else:
            assert result["identity"] == "local"
        return result

    def call(self, *args, body=b"", code=0, identity="local"):
        if isinstance(body, str):
            body = body.encode()
        argv = self.argv[:-2] + (["--identity", identity] if identity else [])
        p = subprocess.run(argv + list(args), cwd=self.base, input=body, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=15)
        return self.check(args, p, p.stdout, p.stderr, code)

    def enqueue(self, cmd, *args, body="TASK_CONTENT\n第二行\n", revision=1, code=0):
        return self.call("--revision", str(revision), "--stdin", cmd, *args, body=body, code=code)

    def tty(self, *args, answer=b"yes\n", code=0, before=None, after=None, deny=None):
        master, slave = pty.openpty()
        child = None
        transcript = bytearray()

        def wait_prompt(marker):
            deadline = time.monotonic() + 15
            while marker not in transcript:
                assert child.poll() is None and time.monotonic() < deadline, (args, transcript[:300])
                if select.select([master], [], [], .1)[0]:
                    transcript.extend(os.read(master, 8192))

        try:
            child = subprocess.Popen(self.argv + list(args), cwd=self.base, stdin=slave,
                                     stderr=slave, stdout=subprocess.PIPE)
            wait_prompt(b"[y/N]")
            if before:
                before(child)
            # 只确认用例指定的本地控制或运行指令。任何模型动作一律不批准。
            assert answer in (b"yes\n", b"n\n")
            os.write(master, answer)
            if after:
                after(child)
            if deny:
                wait_prompt(b"[deny]")
                assert deny in transcript, transcript[:500]
                os.write(master, b"deny\n")
            stdout = child.communicate(timeout=20)[0]
            while select.select([master], [], [], 0)[0]:
                transcript.extend(os.read(master, 8192))
            return self.check(args, child, stdout, bytes(transcript), code)
        finally:
            if child and child.poll() is None:
                child.kill()
                child.wait()
            os.close(master)
            os.close(slave)


def arguments(s):
    assert s.call("agent-list")["jobs"] == []
    assert s.call("agent-pending")["jobs"] == []
    assert s.call("agent-native", "project")["jobs"] == []
    assert s.call("agent-next", "project")["jobs"] == []
    assert s.call("agent-tree", "project")["jobs"] == []
    assert s.call("team-members", "project")["members"] == []
    assert s.call("team-messages", "project")["messages"] == []
    assert s.call("agent-history", "receiver")["items"] == []
    assert s.call("team-progress", "project")["items"] == []
    for args in (
        ("agent-raw", "PRIVATE_BAD"), ("agent-list", "p", "0"), ("agent-tree", "p", ".", "-1"),
        ("agent-list", ".", "9223372036854775808"), ("team-join", "project", "sender"),
        ("team-run", "project"), ("--revision", "1", "team-run", "project", "101"),
        ("--revision", "1", "agent-run", "job"), ("--stdin", "agent-list"),
        ("agent-cancel", "job"), ("--revision", "1", "agent-next", "project"),
        ("agent-history", "c", "01"), ("team-progress", "p", "1"), ("team-message", "p", "0"),
        ("agent-create", "job", "project", "m"), ("--stdin", "agent-create", "job", "p", "m"),
        ("--revision", "1", "--stdin", "agent-create", "child-manual", "p", "m"),
        ("--revision", "1", "--stdin", "agent-create", "x" * 49, "p", "m"),
        ("--revision", "1", "--stdin", "agent-fork-live", "i", "a", "m", "p"),
        ("--stdin", "team-send", "p", "a", "a", "m", "next-step"),
        ("--stdin", "team-send", "p", "a", "b", "m", "now"),
        ("--stdin", "team-edit", "p", "a", "b", "1", "f" * 63),
        ("--stdin", "team-edit", "p", "a", "b", "1", "A" * 64),
        ("--stdin", "team-withdraw", "p", "a", "b", "1", "a" * 64),
        ("agent-interrupt", "job", "1"), ("team-flush",),
        ("--permissions", "full-access", "agent-list"), ("--approval-default", "yes", "agent-list"),
    ):
        s.call(*args, code=64, body=b"PRIVATE_BAD")
    for body in (b"", b"\xff", b"a\0b", b"x" * 16385):
        s.enqueue("agent-create", "bad", "project", "m", body=body, code=64)
    s.call("agent-list", identity=None, code=64)
    s.call("agent-list", identity="other", code=69)
    s.call("--stdin", "team-send", "project", "sender", "receiver", "one", "next-step",
           body=b"", identity="other", code=69)
    s.enqueue("agent-create", "stale", "project", "m", revision=0, code=69)
    s.enqueue("agent-create", "bad", "missing", "m", code=1)
    s.enqueue("team-assign", "bad", "project", "m", "foreign", code=1)
    s.enqueue("team-assign", "bad", "project", "m", "archived", code=1)
    assert not s.read("agents.list") and not s.read("agents.messages", project="project")
    print("PASS argument, identity, revision, non-TTY, UTF-8/NUL/size, archived and foreign scope rejection", flush=True)


def identity_race(s):
    # 等待 CLI 已读到正文但没有读到 EOF，确认它尚未持有写租约。
    reader, writer = os.pipe()
    child = None
    try:
        assert os.write(writer, b"PRIVATE_BAD") == 11
        args = ["--revision", "1", "--stdin", "agent-create", "race", "project", "m"]
        child = subprocess.Popen(s.argv + args, cwd=s.base, stdin=reader, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
        until = time.monotonic() + 10
        while select.select([reader], [], [], 0)[0]:
            assert child.poll() is None and time.monotonic() < until
            time.sleep(.01)
        assert child.poll() is None
        with s.writer() as db:
            assert not s.request(db, "agents.list")
        catalog = sdk.dc_identity_open(os.fsencode(s.root))
        assert catalog
        try:
            def request(op, **args):
                return data(sdk.dc_identity_request(catalog, encode(dict(op=op, **args))))

            rows = request("create", id="alternate", name="Alternate", kind="person", members=[])
            other = next(row for row in rows if row["id"] == "alternate")
            alt = sdk.dc_open(os.fsencode(other["directory"]))
            assert alt
            sdk.dc_close(alt)
            rows = request("select", id="alternate", epoch=other["epoch"])
            s.call("agent-list", code=69)
            request("select", id="local", epoch=next(row["epoch"] for row in rows if row["id"] == "local"))
        finally:
            sdk.dc_identity_close(catalog)
        os.close(writer)
        writer = None
        out, err = child.communicate(timeout=10)
        s.check(args, child, out, err, 69)
        assert not s.read("agents.list")
        assert not data(sdk.dc_read_view(os.fsencode(other["directory"]), encode(dict(op="agents.list"))))
    finally:
        os.close(reader)
        if writer is not None:
            os.close(writer)
        if child and child.poll() is None:
            child.kill()
            child.wait()
    print("PASS no writer while reading stdin, identity changed away and back, both stores unchanged", flush=True)


def pages(s):
    ids = ["page%03d" % i for i in range(102)]
    with s.writer() as db:
        for job in ids:
            result = s.request(db, "agents.create", id=job, project="project", model="m", revision=1, task=job)
            assert result[0]["id"] == job
        for args in (("agent-list", "."), ("agent-tree", "project", ".")):
            first = s.call(*args)
            last = s.call(*args, str(first["nextBefore"]))
            assert len(first["jobs"]) == 100 and "nextBefore" not in last
            assert [row["id"] for row in first["jobs"] + last["jobs"]] == ids[::-1]
        assert [row["id"] for row in s.call("agent-pending", "project")["jobs"]] == ids[:100]
        assert s.call("agent-show", ids[0])["job"]["task"] == ids[0]
        assert s.call("agent-next", "project")["jobs"][0]["id"] == ids[0]
        page = s.call("team-progress", "project")
        through = page["snapshotThrough"]
        # 下一页查询前同一个聊天又入队，旧快照仍应保留第一页读取时的任务。
        s.request(db, "agents.create", id="shadow", chat="agent-page000", project="project", model="m",
                  revision=1, task="newer")
        seen = []
        while True:
            seen.extend(row["job"] for row in page["items"])
            assert page["snapshotThrough"] == through and len(seen) <= len(ids)
            if "nextBefore" not in page:
                break
            page = s.call("team-progress", "project", str(page["nextBefore"]), str(through))
        assert seen == ids[::-1]
        assert s.call("team-progress", "project")["items"][0]["job"] == "shadow"
        for index in range(100):
            item = s.request(db, "agents.send", project="project", sender="sender", receiver="receiver",
                             target="next-step", id="mail-%03d" % index, text="mail %d" % index)
            assert item["state"] == "pending"
    target = ("project", "agent-page001", "agent-page000")
    item = s.call("--stdin", "team-send", *target, "from-task", "next-step", body="last")["message"]
    assert item["state"] == "pending" and item["sender"] == target[1] and item["receiver"] == target[2]
    first = s.call("team-messages", "project")
    assert len(first["messages"]) == 100 and first["messages"][0] == item
    oldest, = s.call("team-messages", "project", str(first["nextBefore"]))["messages"]
    assert s.call("team-message", "project", str(oldest["id"]))["message"] == dict(oldest, text="mail 0")
    assert s.tty("agent-cancel", ids[0])["job"]["state"] == "cancelled"
    assert s.call("agent-show", "shadow")["job"]["state"] == "queued"
    print("PASS 103 jobs, 101 messages, old task cancellation, ordered cursors and stable per-chat progress snapshot",
          flush=True)
    with s.writer() as db:
        for index in range(101):
            s.request(db, "agents.create", id="leaf%d" % index, project="project", parent=ids[1], chat="receiver",
                      model="m", revision=1, task="leaf")
        s.request(db, "agents.create", id="nested", project="project", parent="leaf0", chat="receiver",
                  model="m", revision=1, task="nested")
    assert s.tty("agent-cancel", ids[1])["job"]["state"] == "cancelled"
    branch = s.call("agent-tree", "project", ids[1])
    tail = s.call("agent-tree", "project", ids[1], str(branch["nextBefore"]))
    leaves = branch["jobs"] + tail["jobs"]
    assert len(leaves) == 101 and all(job["state"] == "cancelled" for job in leaves)
    assert s.call("agent-show", "nested")["job"]["state"] == "cancelled"
    assert s.call("agent-show", ids[2])["job"]["state"] == "queued"
    print("PASS multi-page subtree cancellation with a nested descendant and unaffected sibling", flush=True)


def queue(s):
    with s.writer() as db:
        assert not s.call("agent-list")["jobs"]
        assert not s.call("team-progress", "project")["items"]
        s.enqueue("agent-create", "locked", "project", "m", code=69)
        s.call("--stdin", "team-send", "project", "sender", "receiver", "locked", "next-step", body="x", code=69)
        assert not s.request(db, "agents.list") and not s.request(db, "agents.messages", project="project")
    job = s.enqueue("agent-create", "base", "project", "m")["job"]
    assert job["id"] == "base" and job["chat"] == "agent-base" and job["state"] == "queued"
    assert not set(job) & {"workspace", "task"}
    assert s.call("agent-show", "base")["job"]["task"] == "TASK_CONTENT\n第二行\n"
    s.enqueue("agent-create", "base", "project", "m", code=69)
    child = s.enqueue("agent-create", "sub", "project", "m", "base", body="x" * 16384)["job"]
    assert len(s.call("agent-show", "sub")["job"]["task"]) == 16384
    assert child["parent"] == "base"
    s.enqueue("agent-create", "foreign-parent", "other", "m", "base", code=1)
    tree = s.call("agent-tree", "project")["jobs"]
    assert len(tree) == 1 and tree[0]["id"] == "base" and tree[0]["hasChildren"]
    assert s.call("agent-tree", "project", "base")["jobs"][0]["id"] == "sub"
    s.call("agent-tree", "other", "base", code=1)
    assert s.call("agent-list", ".", str(child["sequence"]))["jobs"] == [job]
    assert s.call("agent-next", "project")["jobs"] == [job]
    assert s.call("agent-pending", "project")["jobs"] == [job, child]
    s.tty("agent-cancel", "base", answer=b"n\n", code=1)
    assert s.call("agent-pending")["jobs"] == [job, child]
    assert s.tty("agent-cancel", "base")["job"]["state"] == "cancelled"
    assert not s.call("agent-pending")["jobs"]
    assert {x["state"] for x in s.read("agents.list")} == {"cancelled"}
    s.enqueue("agent-continue", "repeat", "sub", "project", code=1)
    s.call("agent-show", "repeat", code=1)
    s.enqueue("agent-create", "race-parent", "project", "m")

    def add_descendant(_):
        s.enqueue("agent-create", "race-child", "project", "m", "race-parent")

    s.tty("agent-cancel", "race-parent", before=add_descendant, code=69)
    assert [x["id"] for x in s.call("agent-pending", "project")["jobs"]] == ["race-parent", "race-child"]
    assert s.tty("agent-cancel", "race-parent")["job"]["state"] == "cancelled"
    assert s.call("agent-show", "race-child")["job"]["state"] == "cancelled"
    assert s.tty("team-flush")["delivered"] == 0
    print("PASS concurrent reads, writer refusal, task tree, FIFO, stale family refused, exact cancellation and no replay",
          flush=True)


def mail(s):
    s.tty("team-join", "project", "sender", answer=b"n\n", code=1)
    assert not s.call("team-members", "project")["members"]
    test_send = ("--stdin", "team-send", "project", "sender", "receiver", "unjoined", "next-step")
    for chat in ("sender", "receiver"):
        s.call(*test_send, body="not a membership invitation", code=1)
        assert not s.call("team-messages", "project")["messages"]
        assert s.tty("team-join", "project", chat)["joined"]
    assert {m["id"] for m in s.call("team-members", "project")["members"]} == {"sender", "receiver"}
    s.tty("team-join", "project", "foreign", code=1)
    route = ("project", "sender", "receiver")
    write = ("--stdin", "team-send", *route, "mid", "next-step")
    body = "Project mail\n第二行\n"
    s.call("--stdin", "team-send", "project", "foreign", "sender", "bad", "next-turn", body=body, code=1)
    item = s.call(*write, body=body)["message"]
    assert item["state"] == "pending" and not item["delivered"] and item["target"] == "next-step"
    assert "text" not in item and item["payloadSha256"] == digest(body)
    assert s.call(*write, body=body)["message"] == item
    s.call(*write, body=body + "X", code=1)
    s.call(*write[:-1], "next-turn", body=body, code=1)
    seq = str(item["id"])
    assert s.call("team-message", "project", seq)["message"] == dict(item, text=body)
    assert s.call("team-messages", "project")["messages"] == [item]
    s.call("team-message", "other", seq, code=1)
    edit = ("--stdin", "team-edit", *route, seq, digest(body))
    new = s.call(*edit, body="replacement")["message"]
    assert new == dict(item, payloadSha256=digest("replacement"))
    s.call(*edit, body="stale", code=69)
    s.call(*write, body=body, code=1)
    withdraw = ("team-withdraw", *route, seq, new["payloadSha256"])
    s.tty(*withdraw[:-1], digest(body), code=69)
    s.tty(*withdraw, answer=b"n\n", code=1)
    assert s.call("team-message", "project", seq)["message"]["text"] == "replacement"
    discarded = s.tty(*withdraw)["message"]
    assert discarded == dict(new, state="discarded")
    s.call(*edit[:-1], new["payloadSha256"], body="too late", code=69)
    other = s.call("--stdin", "team-send", *route, "mid2", "next-turn", body="待投递\n")["message"]
    assert other["target"] == "next-turn" and other["id"] > item["id"]
    assert s.call("team-messages", "project", str(other["id"]))["messages"] == [discarded]
    assert not s.call("team-messages", "other")["messages"]
    assert s.read("chats.metadata", id="receiver")["draft"] == "PRIVATE_DRAFT"
    print("PASS members, pending mail, exact retry, stale edit/withdraw, target and hash, discarded and draft checks", flush=True)


class Peer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        server = self.server
        try:
            assert self.path == "/v1/chat/completions"
            assert self.headers.get("Authorization") == getattr(server, "authorization", None)
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert body["model"] == "wire"
            server.calls.append(body)
            last = body["messages"][-1]
            prompt = last.get("content", "") if last.get("role") == "user" else ""
            if prompt == "credential-rejected":
                raw = encode({"error": {"message": "PRIVATE_BAD"}})
                self.send_response(401)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return
            if prompt == "pause-at-model":
                server.entered.set()
                assert server.release.wait(20)
            reason = "stop"
            message = dict(role="assistant", content="PRIVATE_REPLY")
            # macOS 收尾策略要求清单实际结清。先保留原始两项未完成快照，
            # 让第一次过早终答触发续跑，再由同一工具提交完成状态。
            closing = (sys.platform == "darwin" and "plan-items" in users(body)
                       and any("unfinished todo_write" in str(m.get("content")) for m in body["messages"])
                       and not any(m.get("tool_call_id") == "plan-done" for m in body["messages"]))
            if closing or prompt in ("plan-items", "deny-write", "deny-delegation"):
                if closing:
                    name, args = "todo_write", dict(todos=[dict(content="Verify", status="completed"),
                                                          dict(content="Report", status="completed")])
                elif prompt == "plan-items":
                    name, args = "todo_write", dict(todos=[dict(content="Verify", status="in_progress"),
                                                          dict(content="Report", status="pending")])
                elif prompt == "deny-write" and sys.platform == "darwin":
                    # 默认项目只开放收敛后的命令入口，必须原样拒绝该文件写请求。
                    assert "write_file" not in [t["function"]["name"] for t in body["tools"]]
                    name, args = "shell", dict(command="printf blocked > blocked.txt")
                elif prompt == "deny-write":
                    name, args = "write_file", dict(path="blocked.txt", text="blocked", expected_sha256="new")
                else:
                    name, args = "delegate_agent", dict(task="child instruction", context="fresh")
                assert name in [t["function"]["name"] for t in body["tools"]]
                reason = "tool_calls"
                call = dict(id="plan-done" if closing else "proposal", type="function", function=dict(name=name, arguments=json.dumps(args)))
                if body.get("stream"):
                    call["index"] = 0
                message = dict(role="assistant", content=None, tool_calls=[call])
            if body.get("stream"):
                delta = encode(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
                end = encode(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
                out = b"data: " + delta + b"\n\ndata: " + end + b"\n\ndata: [DONE]\n\n"
                mime = "text/event-stream"
            else:
                out = encode(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
                mime = "application/json"
            self.send_response(200)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)
        except (BrokenPipeError, ConnectionResetError):
            if not server.entered.is_set():
                server.errors.append("connection lost before cancellation")
        except Exception as exc:
            server.errors.append(repr(exc))
            self.close_connection = True


@contextmanager
def peer():
    with Peer(("127.0.0.1", 0), Model) as server:
        server.calls, server.errors = [], []
        server.entered, server.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.release.set()
            server.shutdown()
            thread.join()
            assert not server.errors, server.errors


def users(body):
    return [m["content"] for m in body["messages"] if m["role"] == "user"]


def execute(s, server):
    go = ("--revision", "1", "agent-run")
    s.enqueue("team-assign", "assigned", "project", "m", "receiver", body="take-mail")
    s.tty(*go, "assigned", answer=b"n\n", code=1)
    assert not server.calls
    assert s.call("agent-show", "assigned")["job"]["state"] == "queued"
    row, = s.tty(*go, "assigned")["jobs"]
    assert row["id"] == "assigned" and row["generation"] > 0 and row["state"] == "succeeded"
    assert row["outcome"] == "completed" and row["chat"] == "receiver"
    assert len(server.calls) == 1 and "待投递\n" in users(server.calls[-1])[-1]
    assert "replacement" not in users(server.calls[-1])[-1]
    consumed, discarded = s.call("team-messages", "project")["messages"]
    assert consumed["state"] == "consumed" and consumed["delivered"] and discarded["state"] == "discarded"
    s.call("--stdin", "team-edit", "project", "sender", "receiver", str(consumed["id"]),
           consumed["payloadSha256"], body="too late", code=69)
    s.tty("team-withdraw", "project", "sender", "receiver", str(consumed["id"]),
          consumed["payloadSha256"], code=69)
    assert s.read("chats.metadata", id="receiver")["draft"] == "PRIVATE_DRAFT"
    retry = s.call("--stdin", "team-send", "project", "sender", "receiver", "mid2", "next-turn",
                   body="待投递\n")["message"]
    assert retry == consumed and len(s.call("team-messages", "project")["messages"]) == 2
    assert s.call("agent-show", "assigned")["job"]["state"] == "succeeded"
    print("PASS real CLI -> C Agent loop -> HTTP, assignment, mailbox source commit and consumed-message protection", flush=True)

    cont = s.enqueue("agent-continue", "follow", "assigned", "project", body="follow-on")["job"]
    assert cont["chat"] == row["chat"] and cont["state"] == "queued"
    s.enqueue("agent-continue", "twice", "assigned", "project", body="must not run", code=1)
    assert s.tty(*go, "follow")["jobs"][0]["state"] == "succeeded"
    assert len(server.calls) == 2 and users(server.calls[-1])[-1] == "follow-on"
    assert "take-mail" in users(server.calls[-1])[0]
    branch = s.enqueue("agent-fork", "branch", "receiver", "m", "project", "assigned",
                       body="branch-on-history")["job"]
    assert branch["parent"] == "assigned" and branch["forkSource"] == "receiver"
    assert s.tty(*go, "branch")["jobs"][0]["state"] == "succeeded"
    assert users(server.calls[-1])[-2:] == ["follow-on", "branch-on-history"]
    s.enqueue("agent-fork", "bad-fork", "receiver", "m", code=1)
    s.enqueue("agent-create", "todo", "project", "m", body="plan-items")
    s.enqueue("agent-create", "next", "project", "m", body="fifo-next")
    s.enqueue("agent-create", "last", "project", "m", body="fifo-last")
    result = s.tty("--revision", "1", "team-run", "project", "2")["jobs"]
    assert [j["id"] for j in result] == ["todo", "next"]
    assert all(j["state"] == "succeeded" for j in result)
    assert users(server.calls[-1])[-1] == "fifo-next"
    assert [j["id"] for j in s.call("agent-pending")["jobs"]] == ["last"]
    history = s.call("agent-history", "agent-todo")
    if sys.platform == "darwin":
        completed, snapshot = history["items"]
        assert completed["kind"] == "update" and completed["changed"]
        assert completed["sourceSequence"] > snapshot["sourceSequence"]
        assert completed["snapshot"]["counts"] == dict(pending=0, inProgress=0, completed=2)
        assert [t["content"] for t in completed["snapshot"]["todos"]] == ["Verify", "Report"]
    else:
        snapshot, = history["items"]
    assert snapshot["kind"] == "update" and snapshot["changed"]
    assert snapshot["snapshot"]["counts"] == dict(pending=1, inProgress=1, completed=0)
    assert s.call("agent-history", "agent-todo", str(snapshot["sourceSequence"]))["items"] == []
    progress = s.call("team-progress", "project")
    item = next(row for row in progress["items"] if row["job"] == "todo")
    assert item["jobState"] == "succeeded" and item["runStatus"] == "completed"
    if sys.platform == "darwin":
        assert item["todos"] == completed["snapshot"]["todos"]
        assert s.call("agent-history", "agent-todo", str(completed["sourceSequence"]))["items"] == [snapshot]
    else:
        assert item["todos"] == snapshot["snapshot"]["todos"]
    assert not s.call("team-progress", "other")["items"]
    assert s.tty("--revision", "1", "team-run", "project")["jobs"][0]["id"] == "last"
    s.enqueue("agent-continue", "reset", "todo", "project", body="fresh-turn")
    assert s.tty(*go, "reset")["jobs"][0]["state"] == "succeeded"
    if sys.platform == "darwin":
        cleared, last_completed, retained = s.call("agent-history", "agent-todo")["items"]
        assert last_completed == completed and cleared["sourceSequence"] > completed["sourceSequence"]
    else:
        cleared, retained = s.call("agent-history", "agent-todo")["items"]
    assert cleared["kind"] == "turnStart" and cleared["changed"] and cleared["snapshot"]["todos"] == []
    assert cleared["sourceSequence"] > retained["sourceSequence"] and retained == snapshot
    assert s.call("agent-history", "agent-todo", str(cleared["sourceSequence"]))["items"] == history["items"]
    print("PASS successful continuation, closed project fork, queue bound/order, paired Todo history and project progress", flush=True)


def boundaries(s, server):
    go = ("--revision", "1", "agent-run")
    calls = len(server.calls)
    for job, tool in (("deny-write", b"shell" if sys.platform == "darwin" else b"write_file"), ("deny-delegation", b"delegate_agent")):
        s.enqueue("agent-create", job, "project", "m", body=job)
        s.tty(*go, job, deny=tool, code=1)
        row = s.call("agent-show", job)["job"]
        assert row["state"] == "failed" and row["outcome"] == "denied", row
        assert len(server.calls) == calls + 1
        calls += 1
        grant, = s.call("grants", row["chat"])["grants"]
        assert not grant["allowed"] and grant["status"] == "denied", grant
        s.enqueue("agent-continue", "try-again", job, "project", body="must not replay", code=1)
        assert not (s.work / "blocked.txt").exists()
        assert not any(item["parent"] == job for item in s.read("agents.list"))
    print("PASS terminal tool denial for write and delegation, denied grants, no files, no child, no replay", flush=True)

    def cancel_before(_):
        with s.writer() as db:
            s.request(db, "agents.cancel", id="changed")

    s.enqueue("agent-create", "changed", "project", "m")
    s.tty(*go, "changed", before=cancel_before, code=69)
    assert s.call("agent-show", "changed")["job"]["state"] == "cancelled"
    assert len(server.calls) == calls

    def stop_during(child):
        assert server.entered.wait(10)
        now = s.call("agent-show", "held")["job"]
        assert now["state"] == "running" and now["generation"] > 0
        s.enqueue("agent-create", "blocked-by-lock", "project", "m", code=69)
        child.send_signal(signal.SIGINT)

    s.enqueue("agent-create", "held", "project", "m", body="pause-at-model")
    s.enqueue("agent-create", "later", "project", "m", body="must-stay-queued")
    try:
        s.tty("--revision", "1", "team-run", "project", after=stop_during, code=1)
    finally:
        server.release.set()
    held = s.call("agent-show", "held")["job"]
    assert held["state"] == "cancelled" and held["outcome"] == "cancelled", held
    assert [j["id"] for j in s.call("agent-pending")["jobs"]] == ["later"]
    s.enqueue("agent-continue", "replay", "held", "project", code=1)
    assert len(server.calls) == calls + 1
    s.tty("agent-cancel", "later")
    print("PASS stale confirmation, exclusive run, concurrent reads, SIGINT cancellation, later FIFO job untouched", flush=True)


def ordinary(s, server):
    ordinary_path = s.base / "ordinary"
    ordinary_path.mkdir(mode=0o700)
    with s.writer() as db:
        assert sdk.dc_add_chat(db, b"source", b"Ordinary", os.fsencode(ordinary_path))
        s.request(db, "chats.update", id="source", field="model", value="m")
        result = take(sdk.dc_run_with_secret(db, b"source", encode(s.settings), b"source-history", None, b""))
        assert result["status"] == "completed", result["status"]
        original = take(sdk.dc_messages(db, b"source"))
    fork = s.enqueue("agent-fork", "ordinary", "source", "m", body="independent")["job"]
    assert fork["project"] == "" and fork["ordinary"] and fork["policy"] == "noTools"
    assert fork["forkSource"] == "source" and fork["forkThrough"] >= 0
    assert "ordinary" not in [j["id"] for j in s.call("agent-list", "project")["jobs"]]
    s.enqueue("agent-fork", "not-project", "source", "m", "project", code=1)
    assert s.tty("--revision", "1", "agent-run", "ordinary")["jobs"][0]["state"] == "succeeded"
    assert users(server.calls[-1]) == ["source-history", "independent"] and not server.calls[-1].get("tools")
    s.enqueue("agent-continue", "wrong", "ordinary", "project", code=1)
    follow = s.enqueue("agent-continue", "ordinary-followup", "ordinary", body="third")["job"]
    assert follow["chat"] == fork["chat"] and follow["ordinary"] and follow["parent"] == ""
    assert s.tty("--revision", "1", "agent-run", "ordinary-followup")["jobs"][0]["state"] == "succeeded"
    assert users(server.calls[-1]) == ["source-history", "independent", "third"]
    assert not server.calls[-1].get("tools")
    with s.writer() as db:
        assert take(sdk.dc_messages(db, b"source")) == original
    print("PASS ordinary fork and continuation preserve source, inherited history only, no tools or project routing", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="q21-collab-") as path:
        base = Path(path)
        isolate(base)
        with peer() as server:
            store = Store(base, server.server_port)
            arguments(store)
            identity_race(store)
            queue(store)
            mail(store)
            execute(store, server)
            ordinary(store, server)
            boundaries(store, server)
            isolated = base / "pagination"
            isolated.mkdir(mode=0o700)
            pages(Store(isolated, server.server_port))
            print("PASS isolated CLI and SDK collaboration round trip, HTTP requests", len(server.calls), flush=True)
