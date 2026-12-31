"""用真实桌面 SDK 验证项目目录、聊天分叉和原子项目删除。参数为 SDK 和可选用例名。"""
from contextlib import closing
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import traceback

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_fixture_sqlite import connect


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], I), ("dc_bind_identity", [P, S], I),
    ("dc_workspace_request", [P, S], P), ("dc_read_identity_view", [S, S, S], P),
    ("dc_index_pending", [P, C.c_uint], I), ("dc_messages", [P, S], P),
    ("dc_transcript_restore", [P, S, S, S], I),
):
    func = getattr(sdk, name)
    func.argtypes, func.restype = args, result


def wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def identity(path):
    st = path.stat()
    return dict(expectedDevice=str(st.st_dev), expectedInode=str(st.st_ino))


class Workspace:
    def __init__(self, base):
        self.root = base/"data"
        self.root.mkdir(mode=0o700)
        self.old, self.new, self.other = base/"original", base/"new", base/"other"
        for path in (self.old, self.new, self.other):
            path.mkdir()
            (path/"note.txt").write_text(path.name)
        self.db = sdk.dc_open(os.fsencode(self.root))
        assert self.db and sdk.dc_bind_identity(self.db, b"local")
        self.project = self.ok("projects.create", id="primary", name="项目", path=str(self.old), instructions="settings",
                               model="", policy="readOnly", context=["note.txt"], bookmark="bookmark")
        self.ok("projects.create", id="another", name="另一个", path=str(self.other), instructions="",
                model="", policy="ask", context=[])
        self.sql = connect(self.root/"conversations.sqlite")
        for key in ("archived", "live", "detached"):
            assert sdk.dc_add_chat(self.db, key.encode(), key.encode(), os.fsencode(self.old))
        self.ok("chats.update", id="archived", field="archived", value=True)
        self.ok("chats.update", id="detached", field="project", value="")
        body = dict(title="Parent", messages=[dict(role="user", content="lookup morningstar"),
                                             dict(role="assistant", content="answer"),
                                             dict(role="user", content="edit this\n")])
        assert sdk.dc_transcript_restore(self.db, b"parent", b"local", wire(body))
        self.ok("chats.update", id="parent", field="project", value="primary")
        self.ok("chats.update", id="parent", field="draft", value="existing draft")
        assert sdk.dc_index_pending(self.db, 100) == 0

    def close(self):
        self.sql.close()
        sdk.dc_close(self.db)

    def request(self, op, **args):
        return take(sdk.dc_workspace_request(self.db, wire(dict(op=op, **args))))

    def ok(self, op, **args):
        response = self.request(op, **args)
        assert response["ok"], (op, response.get("error"))
        return response.get("data")

    def read(self, op, principal=b"local", **args):
        return take(sdk.dc_read_identity_view(os.fsencode(self.root), principal, wire(dict(op=op, **args))))

    def rows(self, query):
        return self.sql.execute(query).fetchall()

    def snapshot(self):
        return [self.rows("SELECT * FROM "+table+" ORDER BY rowid") for table in
                ("projects", "chat_properties", "chats", "chat_workspace_bindings", "trace_chat_epochs",
                 "project_reference_baselines", "extension_forks", "index_jobs", "index_deletions",
                 "agent_jobs", "agent_job_views", "run_records", "grant_records", "capability_leases")]

    def bind(self, path, chat="parent"):
        preview = self.ok("chats.workspace.preview", chat=chat, path=str(path))
        assert preview["canApply"]
        self.ok("chats.workspace.apply", **{key: preview[key] for key in
                ("chat", "path", "device", "inode", "project", "bindingRevision", "projectRevision", "historyHash")})

    def edit(self, child):
        src = take(sdk.dc_messages(self.db, b"parent"))[-1]
        return self.request("chat.editLatest", chat="parent", child=child,
                            sequence=src["sequence"], sourceHash=src["sourceHash"])


def root_guard(w):
    request = dict(w.project, relink=True, path=str(w.new), **identity(w.new))
    before = w.snapshot()
    for key in ("expectedDevice", "expectedInode"):
        missing = dict(request)
        del missing[key]
        for args in [missing] + [dict(request, **{key: value}) for value in
                                  (None, 1, False, "", "0"*40, "+42", "0"+request[key],
                                   request[key]+"\0", str(int(request[key])+1))]:
            response = w.request("projects.update", **args)
            assert not response["ok"], ("accepted malformed or mismatched directory", key)
            assert w.snapshot() == before
    alias = w.new.with_name("alias")
    alias.symlink_to(w.new)
    for args in (dict(request, relink=False), dict(request, path=str(w.root)),
                 dict(request, path=str(alias)), dict(request, path=str(w.new)+"/.")):
        assert not w.request("projects.update", **args)["ok"] and w.snapshot() == before
    assert not w.request("projects.create", **dict(request, id="duplicate", name="new"))["ok"]
    assert w.snapshot() == before
    first = w.new.with_name("moved-new")
    w.new.rename(first)
    w.new.mkdir()
    replacement = w.request("projects.update", **request)
    assert not replacement["ok"] and replacement["error"] == "directory_identity_changed"
    assert w.snapshot() == before
    saved = w.ok("projects.update", **dict(request, **identity(w.new)))
    assert saved["revision"] == 2 and saved["path"] == str(w.new) and saved["available"]
    assert saved["inode"] == str(w.new.stat().st_ino)
    assert w.ok("chats.workspace.get", chat="parent")["path"] == str(w.old)
    # 老 GUI 不发送新增字段，仍可显式重关联。
    moved = w.old.with_name("moved-original")
    w.old.rename(moved)
    saved = w.ok("projects.update", **dict(saved, path=str(moved), relink=True))
    assert saved["revision"] == 3 and saved["available"]
    assert w.ok("chats.workspace.get", chat="archived")["path"] == str(moved)
    assert w.ok("chats.workspace.get", chat="detached")["path"] == str(w.old)


def branch(w):
    original = take(sdk.dc_messages(w.db, b"parent"))
    for key, folder, project in (("custom", w.new, "primary"), ("other-root", w.other, "primary"),
                                 ("detached-child", w.other, ""), ("unbound", "", "")):
        if key == "detached-child":
            w.ok("chats.update", id="parent", field="project", value="")
        else:
            w.bind(folder)
        parent = w.ok("chats.workspace.get", chat="parent")
        assert parent["project"] == project
        answer = w.edit(key)
        assert answer["ok"] and answer["data"]["through"] == 1, (key, answer.get("error"))
        child = w.ok("chats.workspace.get", chat=key)
        for field in ("project", "projectRevision", "device", "inode", "path", "available"):
            assert parent[field] == child[field], (key, field, parent[field], child[field])
        assert child["revision"] == 1 and parent["revision"] > child["revision"]
        assert w.sql.execute("SELECT project_explicit FROM chat_properties WHERE chat IN (?,?)",
                             (key, "parent")).fetchall() == [(1,), (1,)]
        assert take(sdk.dc_messages(w.db, key.encode())) == original[:2]
        assert w.ok("chats.metadata", id=key)["draft"] == "edit this\n"
        assert w.ok("chats.metadata", id="parent")["draft"] == "existing draft"
        assert take(sdk.dc_messages(w.db, b"parent")) == original
        before = w.snapshot()
        assert not w.edit(key)["ok"] and w.snapshot() == before
    w.bind(w.new)
    before = w.snapshot()
    with w.sql:
        w.sql.execute("CREATE TRIGGER prevent_draft BEFORE UPDATE OF draft ON chat_properties "
                      "WHEN NEW.chat='rollback' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    assert not w.edit("rollback")["ok"] and w.snapshot() == before
    w.new.rename(w.new.with_name("unavailable"))
    w.new.mkdir()
    assert not w.edit("stale")["ok"] and w.snapshot() == before


def unfinished(w):
    cmd = dict(id="primary", revision=1, mode="delete", confirmed=True)
    state, = w.rows("SELECT state FROM chats WHERE id='parent'")[0]
    for key in ("pending", "pending_operation", "pending_arguments", "parallel_reads", "sealed"):
        with w.sql:
            w.sql.execute("UPDATE chats SET state=? WHERE id='parent'", (json.dumps(dict(json.loads(state), **{key:True})),))
        before = w.snapshot()
        assert not w.edit("incomplete")["ok"] and w.snapshot() == before, key
        with w.sql:
            w.sql.execute("UPDATE chats SET state=? WHERE id='parent'", (state,))
            w.sql.execute("UPDATE chats SET state=? WHERE id='archived'",
                          (json.dumps(dict(version=2, messages=[], active=False, **{key:True})),))
        before = w.snapshot()
        assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == before, key
    with w.sql:
        w.sql.execute("UPDATE chats SET state=NULL WHERE id='archived'")
    for state in ("queued", "running", "waiting", "cancel_requested"):
        with w.sql:
            w.sql.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state) "
                          "VALUES('job','primary','archived','','','',0,0,'test',?)", (state,))
        before = w.snapshot()
        assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == before, state
        with w.sql:
            w.sql.execute("DELETE FROM agent_job_views WHERE job='job'")
            w.sql.execute("DELETE FROM agent_jobs WHERE id='job'")
    with w.sql:
        w.sql.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,started) "
                      "VALUES(1,'archived','test','{}','abc','awaiting',123)")
    before = w.snapshot()
    assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == before


def silent_failures(w):
    cmd = dict(id="primary", revision=1, mode="delete", confirmed=True)
    for table, key in (("chats", "id"), ("chat_properties", "chat"),
                       ("chat_workspace_bindings", "chat"), ("trace_chat_epochs", "chat")):
        with w.sql:
            w.sql.execute("CREATE TRIGGER ignore_removal BEFORE DELETE ON "+table+
                          " WHEN OLD."+key+"='live' BEGIN SELECT RAISE(IGNORE); END")
        before = w.snapshot()
        assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == before, table
        with w.sql:
            w.sql.execute("DROP TRIGGER ignore_removal")
    assert sorted(w.ok("projects.remove", **cmd)["deletedChats"]) == ["archived","live","parent"]


def skipped_branch_write(w):
    for operation, predicate in (("UPDATE OF draft ON chat_properties", "NEW.chat='ignored'"),
                                 ("UPDATE OF state ON chats", "NEW.id='ignored'"),
                                 ("INSERT ON extension_forks", "NEW.chat='ignored'")):
        with w.sql:
            w.sql.execute("CREATE TRIGGER ignore_write BEFORE "+operation+
                          " WHEN "+predicate+" BEGIN SELECT RAISE(IGNORE); END")
        before = w.snapshot()
        assert not w.edit("ignored")["ok"] and w.snapshot() == before, operation
        with w.sql:
            w.sql.execute("DROP TRIGGER ignore_write")
    assert w.edit("ignored")["ok"] and w.ok("chats.metadata",id="ignored")["draft"]=="edit this\n"


def skipped_member_write(w):
    with w.sql:
        w.sql.execute("CREATE TRIGGER ignore_move BEFORE UPDATE OF project ON chat_properties "
                      "WHEN OLD.chat='live' BEGIN SELECT RAISE(IGNORE); END")
    before = w.snapshot()
    for mode in ("keep","archive"):
        assert not w.request("projects.remove", id="primary", mode=mode, revision=1)["ok"] and w.snapshot()==before
    assert not w.request("chats.update", id="live", field="project", value="another")["ok"] and w.snapshot()==before


def closed_caller(w):
    # 仅在隔离仓登记不可访问的测试配置并入队，核对共用关闭历史分叉的回调，不启动执行器。
    fixture = dict(id="fixture", name="fixture", model="test", maxOutput=256,
                   endpoint="http://127.0.0.1:1/v1", protocolName="chat", authentication="none")
    rev = w.ok("config.save",revision=0,providers=[],models=[fixture])["revision"]
    w.bind(w.other)
    for project,key in (("primary","attached"), ("","loose")):
        if not project:
            w.ok("chats.update",id="parent",field="project",value="")
        args = dict(id=key, project=project, forkChat="parent", model="fixture", task="fixture", revision=rev)
        w.ok("agents.create", **args)
        binding = w.ok("chats.workspace.get",chat="agent-"+key)
        assert binding["project"]==project and binding["path"]==str(w.other)
        assert w.sql.execute("SELECT state FROM agent_jobs WHERE id=?", (key,)).fetchall()==[("queued",)]
    assert not w.rows("SELECT * FROM run_records")


def removal(w):
    cmd = dict(id="primary", revision=1, mode="delete", confirmed=True)
    before = w.snapshot()
    for key, values in (("revision", (0, -1, 2, "1", 1.0, True, 2**63, None)),
                        ("confirmed", (False, 1, "true", None))):
        for value in values:
            assert not w.request("projects.remove", **dict(cmd, **{key:value}))["ok"]
            assert w.snapshot() == before
    assert not w.request("projects.remove", id="primary", revision=1, mode="delete")["ok"]
    for guard in (dict(active=True), dict(active=False, pending="still pending")):
        with w.sql:
            w.sql.execute("UPDATE chats SET state=? WHERE id='archived'", (json.dumps(dict(version=2, messages=[], **guard)),))
        guarded = w.snapshot()
        assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == guarded
    with w.sql:
        w.sql.execute("UPDATE chats SET state=NULL WHERE id='archived'")
        w.sql.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES('operation','live','profile','{}')")
    guarded = w.snapshot()
    assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == guarded
    with w.sql:
        w.sql.execute("DELETE FROM run_records WHERE id='operation'")
    for table, predicate in (("chats", "OLD.id='parent'"), ("projects", "OLD.id='primary'")):
        with w.sql:
            w.sql.execute("CREATE TRIGGER prevent_delete BEFORE DELETE ON "+table+" WHEN "+predicate+
                          " BEGIN SELECT RAISE(ABORT,'fixture'); END")
        before = w.snapshot()
        assert not w.request("projects.remove", **cmd)["ok"] and w.snapshot() == before
        with w.sql:
            w.sql.execute("DROP TRIGGER prevent_delete")
    result = w.ok("projects.remove", **cmd)
    assert sorted(result["deletedChats"]) == ["archived","live","parent"]
    assert w.rows("SELECT id FROM chats") == [("detached",)]
    assert w.rows("SELECT id FROM projects") == [("another",)]
    assert w.rows("SELECT chat FROM chat_workspace_bindings") == [("detached",)]
    assert w.rows("SELECT chat FROM trace_chat_epochs") == [("detached",)]
    assert not w.request("projects.remove", **cmd)["ok"]
    assert (w.old/"note.txt").read_text() == "original"
    assert w.ok("projects.remove", **dict(cmd, id="another")) == {"deletedChats":[]}
    assert not w.ok("projects.list") and (w.other/"note.txt").read_text() == "other"


def previews(w):
    w.bind(w.new)
    requests = [
        ("files.references",dict(project="primary")),
        ("files.list",dict(project="primary",path="")),
        ("files.read",dict(project="primary",path="note.txt",chat="parent")),
        ("chats.cleanup.preview",dict(id="parent")),
        ("chats.search",dict(query="morningstar",project="primary",since=0)),
    ]
    before = w.snapshot()
    version = w.rows("PRAGMA data_version")
    for op,fields in requests:
        answer = w.ok(op,**fields)
        assert w.read(op,**fields) == dict(ok=True, data=answer), op
        if op=="files.read":
            assert answer["text"]=="new" and answer["sha256"]==hashlib.sha256(b"new").hexdigest()
        elif op=="chats.search":
            assert [row["chat"] for row in answer]==["parent"]
        elif op=="chats.cleanup.preview":
            assert answer["messages"]==3
        assert not w.read(op,principal=b"other",**fields)["ok"]
    for args in (dict(project="another",chat="parent",path="note.txt"),dict(project="primary",path="../note.txt"),
                 dict(project="primary",path="/note.txt"),dict(project="primary",chat="detached",path="note.txt")):
        assert not w.request("files.read",**args)["ok"]
        assert w.read("files.read", **args) == w.request("files.read", **args)
    for malformed in (dict(query=""),dict(query="a\0"),dict(query="a",since=-1),dict(query="a",since=True),
                      dict(query="a",since=2**63),dict(query="a",project=None),dict(query="a",project="../"),
                      dict(query="a",raw=True)):
        # 两个入口在进入分派前已有不同的 JSON 解析错误契约。
        syntax = "\0" in malformed["query"] or malformed.get("since") == 2**63
        assert w.request("chats.search", **malformed) == dict(ok=False, error="invalid_json" if syntax else "invalid_request")
        assert w.read("chats.search", **malformed) == dict(ok=False, error="unsupported_read_view" if syntax else "invalid_request")
    assert not w.ok("chats.search",query="morningstar",project="")
    assert not w.ok("chats.search",query="morningstar",since=2**63-1)
    assert not w.read("projects.remove",id="primary",mode="delete",revision=1,confirmed=True)["ok"]
    assert not w.read("files.read\0update",project="primary",path="note.txt")["ok"]
    index = w.root/"history.sqlite"
    parked = w.root/"parked-index"
    index.rename(parked)
    try:
        assert w.read("chats.search", query="morningstar") == dict(ok=False, error="search_unavailable")
        assert not index.exists()
    finally:
        parked.rename(index)
    assert w.snapshot()==before and version==w.rows("PRAGMA data_version")


if __name__=="__main__":
    cases={fn.__name__:fn for fn in (root_guard,branch,removal,previews,unfinished,silent_failures,
                                     skipped_branch_write,skipped_member_write,closed_caller)}
    failures=[]
    for name in sys.argv[2:] or cases:
        with tempfile.TemporaryDirectory(prefix="dc-workspace-service-") as tmp:
            with closing(Workspace(Path(tmp).resolve())) as w:
                try:
                    cases[name](w)
                    print("PASS",name)
                except AssertionError:
                    traceback.print_exc()
                    failures.append(name)
    if failures:
        raise AssertionError(failures)
