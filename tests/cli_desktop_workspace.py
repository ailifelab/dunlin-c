"""使用隔离的桌面 SDK 和命令进程核对会话、项目及写租约。参数为 CLI SDK。"""
from contextlib import closing
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile

from cli_desktop_controls import I, P, S, cli, data, encode, invoke, prepare, sdk
from desktop_fixture_sqlite import isolated_sqlite


def read(root, op, **fields):
    return data(sdk.dc_read_view(os.fsencode(root), encode(dict(op=op, **fields))))


def save(root, *args, code=0, identity="local"):
    return invoke(root, "--json", "--identity", identity, *args, code=code)


def ready(base):
    root, catalog, store, _, _ = prepare(base)
    try:
        if sys.platform == "darwin":
            # 正常桌面初始化在持有两把租约时绑定身份。测试不可依赖隐式认领旧数据库。
            sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
            assert sdk.dc_bind_identity(store, b"local")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    return root


def views(base):
    root, catalog, store, request, _ = prepare(base)
    try:
        for i in range(101):
            assert sdk.dc_add_chat(store, ("extra-%d" % i).encode(), b"Extra", b"")
        tail = invoke(root, "sessions", "100")["chats"]
        expected = next(row for row in tail if row["id"] == "third")
        assert invoke(root, "session", "third") == dict(identity="local", session=expected)
        assert invoke(root, "session", "first")["session"] == invoke(root, "sessions")["chats"][0]
        project = dict(id="proj", name="项目", available=True, policy="readOnly", chatCount=2,
                       revision=1, model="m0")
        assert invoke(root, "project", "proj") == dict(identity="local", project=project)
        for view in ("project", "session"):
            invoke(root, view, "missing", code=1)
            invoke(root, view, code=64)
            invoke(root, view, "first", "1", code=64)
            invoke(root, "--revision", "1", view, "first", code=64)
            invoke(root, "--identity", "other", view, "first", code=69)
        assert request("chats.metadata", id="third")["draft"] == "private-draft"
        print("PASS exact public summaries after row 100 with both writer leases held")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def edits(base):
    if sys.platform == "darwin":
        # 保留旧夹具作为独立反例。目录里有会话，不代表它已归属本次选择的人。
        for owner in (None, b"other"):
            folder = base / ("unknown-owner" if owner is None else "wrong-owner")
            folder.mkdir(mode=0o700)
            root, catalog, store, _, _ = prepare(folder)
            try:
                if owner:
                    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
                    assert sdk.dc_bind_identity(store, owner)
            finally:
                sdk.dc_close(store)
                sdk.dc_identity_close(catalog)
            before = invoke(root, "sessions")
            for args in (("session-rename", "second", "blocked"), ("session-pin", "second"),
                         ("session-archive", "second"), ("session-unarchive", "second"), ("session-unpin", "second")):
                save(root, *args, code=69)
            assert invoke(root, "sessions") == before
    root = ready(base)
    info = read(root, "chats.metadata", id="second")
    binding = read(root, "chats.workspace.get", chat="second")
    projects = read(root, "projects.list")
    title = "雪🌿 " + "a" * 248
    assert len(title.encode()) == 256
    assert save(root, "session-rename", "second", title) == dict(identity="local", chat="second", title=title)
    for verb, field, value in [("pin", "pinned", True), ("archive", "archived", True),
                               ("unarchive", "archived", False), ("unpin", "pinned", False)]:
        for _ in range(2):
            result = save(root, "session-" + verb, "second")
            assert result == {"identity": "local", "chat": "second", field: value}
            assert result[field] is value
        rows = invoke(root, "sessions")["chats"]
        assert len(rows) == 3 and rows[0]["id"] == ("first" if verb == "unpin" else "second")
        chat = next(row for row in rows if row["id"] == "second")
        assert chat["archived"] is (verb == "archive") and chat["pinned"] is (verb != "unpin")
        assert chat["title"] == title and chat["model"] == "m0" and chat["project"] == "proj"
        assert read(root, "projects.list")[0]["chatCount"] == (1 if verb == "archive" else 2)
    assert read(root, "chats.metadata", id="second") == info == dict(model="m0", draft="private-draft")
    assert read(root, "chats.workspace.get", chat="second") == binding
    assert read(root, "projects.list") == projects
    save(root, "session-rename", "first", "原有权限")
    assert read(root, "permissions.get", chat="first") == dict(mode="agent")
    print("PASS UTF-8 rename, idempotent pin/archive and reverse, sidebar order, drafts, bindings and modes")


def retained(base):
    root, catalog, store, request, registry = prepare(base)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
    sdk.dc_transcript_restore.argtypes, sdk.dc_transcript_restore.restype = [P, S, S, S], I
    try:
        assert sdk.dc_bind_identity(store, b"local")
        history = dict(title="带正文", messages=[dict(role="user", content="private-write"),
                                               dict(role="assistant", content="private-draft")])
        assert sdk.dc_transcript_restore(store, b"retained", b"local", encode(history))
        request("chats.update", id="retained", field="draft", value="private-draft")
        folder = base / "private-workspace"
        folder.mkdir()
        project = request("projects.create", id="docs", name="文档", path=str(folder), model="m1",
                          policy="noTools", instructions="private-instruction", bookmark="private-bookmark",
                          context=["private-write", "sub/notes.txt"])
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    original = read(root, "chat.messages", chat="retained")
    assert [row["content"] for row in original] == ["private-write", "private-draft"]
    save(root, "session-rename", "retained", "已整理")
    save(root, "session-archive", "retained")
    summary = invoke(root, "session", "retained")["session"]
    assert summary["title"] == "已整理" and summary["archived"]
    save(root, "session-unarchive", "retained")
    save(root, "--revision", "1", "project-rename", "docs", "参考资料")
    current = next(row for row in read(root, "projects.list") if row["id"] == "docs")
    assert current == dict(project, name="参考资料", revision=2)
    assert read(root, "chat.messages", chat="retained") == original
    assert read(root, "chats.metadata", id="retained")["draft"] == "private-draft"
    assert read(root, "config.list") == registry
    print("PASS retained transcript, draft, nonempty references, private project settings and model registry")


def projects(base):
    root = ready(base)
    work = base / "private-workspace"
    work.mkdir()
    original, = read(root, "projects.list")
    created = save(root, "project-add", "lab", "实验项目", str(work))
    assert created == dict(identity="local", id="lab", revision=1)
    rows = {row["id"]: row for row in read(root, "projects.list")}
    assert rows["proj"] == original
    lab = rows["lab"]
    assert lab["path"] == str(work) and lab["policy"] == "ask" and lab["available"]
    assert lab["context"] == [] and lab["model"] == lab["bookmark"] == lab["instructions"] == ""
    rev = ("--revision", "1")
    renamed = save(root, *rev, "project-rename", "proj", "保留私有设置")
    assert renamed == dict(identity="local", id="proj", revision=2)
    save(root, *rev, "project-rename", "proj", "过期写入", code=1)
    save(root, *rev, "session-add", "stale", "过期项目", "proj", code=1)
    save(root, *rev, "project-rename", "lab", "保留私有设置", code=1)
    save(root, "project-add", "again", "重复目录", str(work), code=1)
    other = base / "another-workspace"
    other.mkdir()
    save(root, "project-add", "lab", "重复 ID", str(other), code=1)
    assert {row["id"]: row for row in read(root, "projects.list")} == {
        "lab": lab, "proj": dict(original, name="保留私有设置", revision=2)}
    assert read(root, "chats.workspace.get", chat="first")["path"] == original["path"]
    assert not list(work.iterdir())
    print("PASS project creation and revision guard, private properties preserved, duplicate writes rejected")


def create(base):
    root = ready(base)
    # 即使测试身份设置了较高的默认权限，新会话也要持久化逐次询问。
    settings = root / "settings.json"
    before = encode(dict(general=dict(defaultPermissionMode="full-access")))
    settings.write_bytes(before)
    for chat, project in [("plain", ""), ("bound", "proj")]:
        title = "新会话 " + chat
        args = ("--revision", "1", "session-add", chat, title, project) if project else ("session-add", chat, title)
        result = save(root, *args)
        assert result == dict(identity="local", chat=chat, title=title, project=project, mode="request")
        assert read(root, "permissions.get", chat=chat) == dict(mode="request")
        assert read(root, "chats.metadata", id=chat) == dict(model="", draft="")
        binding = read(root, "chats.workspace.get", chat=chat)
        assert binding["project"] == project and binding["available"] is bool(project)
        assert binding["path"] == (str(base / "owned-work") if project else "")
        if not project:
            assert binding["origin"] == "unbound" and not binding["device"] and not binding["inode"]
        save(root, *args, code=1)
        assert read(root, "chats.workspace.get", chat=chat) == binding
        assert invoke(root, "messages", chat)["messages"] == []
    assert settings.read_bytes() == before and not (root / "Chat Workspace").exists()
    assert not (root / "command-server.json").exists()
    assert len(invoke(root, "sessions")["chats"]) == 5
    assert read(root, "projects.list")[0]["chatCount"] == 3
    print("PASS empty ordinary and project chats, request despite high defaults, no model, messages or owner")


def terminal(root, *args, during=None):
    master, slave = pty.openpty()
    try:
        cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", *args]
        with subprocess.Popen(cmd, cwd=root.parent, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as child:
            try:
                if during:
                    prompt = b""
                    while b"[y/N]" not in prompt:
                        assert select.select([master], [], [], 6)[0], (args, prompt)
                        prompt += os.read(master, 4096)
                    assert b"local" in prompt and b"private-" not in prompt
                    during()
                os.write(master, b"y\n")
                output, _ = child.communicate(timeout=10)
                return child.returncode, json.loads(output)
            finally:
                if child.poll() is None:
                    child.terminate()
    finally:
        os.close(master)
        os.close(slave)


def unbound(base):
    root, catalog, store, request, _ = prepare(base)
    try:
        assert sdk.dc_add_chat(store, b"plain", b"Plain", b"")
        request("permissions.set", chat="plain", mode="request")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    # 老版本在交互终端会接受这次升权。仅操作隔离的设置，不启动模型。
    for mode in ("agent", "full-access"):
        code, result = terminal(root, "permissions", "plain", mode)
        current = read(root, "permissions.get", chat="plain")
        assert code == 1 and current == dict(mode="request"), (code, current, result)
    assert terminal(root, "permissions", "plain", "request")[0] == 0
    assert terminal(root, "--revision", "1", "switch-model", "plain", "m0")[0] == 0
    assert read(root, "chats.metadata", id="plain") == dict(model="m0", draft="")
    assert read(root, "permissions.get", chat="plain")["mode"] == "request"
    print("PASS unbound conversation cannot gain agent or full-access permissions through a terminal")


def invalid(base):
    root = ready(base)
    original = invoke(root, "sessions")
    work = base / "another-project"
    work.mkdir()
    rev = ("--revision", "1")
    for args in [("session-add", "id", "name"), ("session-pin", "first"), ("session-archive", "second"),
                 ("project-add", "new", "name", str(work)), (*rev, "project-rename", "proj", "name")]:
        invoke(root, *args, code=64)
        invoke(root, "--identity", "other", *args, code=69)
        for flag in [("--stdin",), ("--terminal-approval",), ("--permissions", "agent"), ("--events",)]:
            save(root, *flag, *args, code=64)
    for args in [("session-pin",), ("session-unpin", "second", "extra"), ("session-archive", "second", "0"),
                 ("session-rename", "first"), ("session-add", "id", "name", "proj"),
                 (*rev, "session-add", "id", "name"), (*rev, "session-add", "id", "name", ""),
                 (*rev, "session-add", "id", "name", str(work)), (*rev, "session-rename", "first", "name"),
                 ("project-rename", "proj", "name"), (*rev, "project-rename", "proj", "name", str(work)),
                 ("--revision", "0", "project-rename", "proj", "name"), ("project-add", "id", "name", "."),
                 (*rev, "project-add", "id", "name", str(work)), ("session-delete", "first"),
                 ("project-remove", "proj"), ("session-add", "id", "name", "proj", "agent")]:
        save(root, *args, code=64)
    for name in ["", "  ", "a\nb", "\x1b[1m", "a" * 257, "雪" * 86, b"\xff"]:
        save(root, "session-add", "bad", name, code=64)
        save(root, "session-rename", "first", name, code=64)
        save(root, "project-add", "bad", name, str(work), code=64)
    for identifier in ["", "bad/id", "a" * 65]:
        save(root, "session-add", identifier, "name", code=64)
        save(root, "project-add", identifier, "name", str(work), code=64)
    save(root, "session-rename", "missing", "name", code=1)
    save(root, "session-pin", "missing", code=1)
    save(root, *rev, "session-add", "bad", "title", "missing", code=1)
    save(root, *rev, "project-rename", "missing", "name", code=1)
    assert invoke(root, "sessions") == original
    assert len(read(root, "projects.list")) == 1
    print("PASS IDs, UTF-8 and byte limits, arity, identity, revision and incompatible options reject without edits")


def directories(base):
    root = ready(base)
    original, = read(root, "projects.list")
    work = Path(original["path"])
    old = base / "old"
    work.rename(old)
    work.mkdir()
    alias = base / "alias"
    alias.symlink_to(work, target_is_directory=True)
    for path in [alias, base, root, base / "missing", root / "conversations.sqlite"]:
        save(root, "project-add", "bad", "bad directory", str(path), code=1)
    assert not (base / "missing").exists()
    assert invoke(root, "project", "proj")["project"]["available"] is False
    save(root, "--revision", "1", "session-add", "bad", "替换", "proj", code=1)
    save(root, "--revision", "1", "project-rename", "proj", "替换", code=1)
    assert len(invoke(root, "sessions")["chats"]) == 3
    assert read(root, "chats.workspace.get", chat="first")["available"] is False
    work.rename(base / "replacement")
    old.rename(work)
    assert read(root, "projects.list") == [original]
    assert read(root, "chats.workspace.get", chat="first")["available"] is True

    # 审批等待期间工作区失效，确认时必须再次核对。
    code, _ = terminal(root, "permissions", "second", "agent", during=lambda: work.rename(old))
    assert code == 1 and read(root, "permissions.get", chat="second")["mode"] == "request"
    print("PASS symlink, replacement, inaccessible and overlapping roots denied, binding rechecked after confirmation")


def leases(base):
    root, catalog, store, _, _ = prepare(base)
    edits = [("session-pin", "second"), ("session-rename", "first", "busy"), ("session-add", "busy", "busy"),
             ("--revision", "1", "project-rename", "proj", "busy")]
    try:
        original = invoke(root, "sessions")
        sdk.dc_close(store)
        store = None
        for args in edits:
            save(root, *args, code=69)
        store = sdk.dc_open(os.fsencode(root))
        assert store
        sdk.dc_identity_close(catalog)
        catalog = None
        for args in edits:
            save(root, *args, code=69)
        assert invoke(root, "sessions") == original
        assert read(root, "projects.list")[0]["revision"] == 1
    finally:
        if store:
            sdk.dc_close(store)
        if catalog:
            sdk.dc_identity_close(catalog)

    commands = [[cli, "--desktop-data", str(root), "--identity", "local", "--revision", "1",
                 "project-rename", "proj", title] for title in ("竞争一", "竞争二")]
    procs = [subprocess.Popen(cmd, cwd=base, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) for cmd in commands]
    outputs = [child.communicate(timeout=12) for child in procs]
    codes = [child.returncode for child in procs]
    assert sorted(codes) in ([0, 1], [0, 69]), (codes, outputs)
    winner = commands[codes.index(0)][-1]
    updated, = read(root, "projects.list")
    assert updated["revision"] == 2 and updated["name"] == winner
    assert not (root / "command-server.json").exists()
    print("PASS identity and store lease conflicts independently refused, concurrent renames commit one revision")


def identities(base):
    root = ready(base)
    catalog = sdk.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="Other",
                                                                   kind="person", members=[]))))
        other = next(row for row in rows if row["id"] == "other")
        store = sdk.dc_open(os.fsencode(other["directory"]))
        assert store
        sdk.dc_close(store)
        data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=other["epoch"]))))
    finally:
        sdk.dc_identity_close(catalog)
    save(root, "session-rename", "first", "跨身份", code=69)
    save(root, "session-add", "first", "另一身份", identity="other")
    assert invoke(root, "session", "first")["session"]["title"] == "另一身份"
    assert next(row for row in read(root, "chats.list")["chats"] if row["id"] == "first")["title"] == "first"
    work = root / "unrelated"
    work.mkdir()
    save(root, "project-add", "bad", "跨目录", str(work), identity="other", code=1)
    assert not invoke(root, "projects")["projects"]
    print("PASS selected identity alone receives new chat, identical IDs isolated, sibling data root rejected")


def partial(base):
    root = ready(base)
    # 旧版故障留作基线复现。对两次提交的原二进制单独传入 partial。
    with closing(isolated_sqlite.connect(str(root / "conversations.sqlite"))) as sql:
        sql.execute("CREATE TRIGGER fail_mode BEFORE INSERT ON chat_permission_modes "
                    "WHEN NEW.chat='partial' BEGIN SELECT RAISE(ABORT,'private-write'); END")
        sql.commit()
    result = save(root, "session-add", "partial", "保留", code=1)
    assert "session created" in result["text"] and "permissions" in result["text"]
    assert read(root, "chats.metadata", id="partial") == dict(model="", draft="")
    assert invoke(root, "session", "partial")["session"]["title"] == "保留"
    save(root, "session-add", "partial", "不要覆盖", code=1)
    assert len(invoke(root, "sessions")["chats"]) == 4
    assert invoke(root, "session", "partial")["session"]["title"] == "保留"
    print("PASS failed mode write explicitly reports partial creation without replay, fallback or deletion")


def atomic(base):
    root = ready(base)
    settings = root / "settings.json"
    before = encode(dict(general=dict(defaultPermissionMode="full-access")))
    settings.write_bytes(before)
    project = invoke(root, "project", "proj")
    sessions = invoke(root, "sessions")
    # 与旧版 partial 同样注入第二步失败，普通和项目会话都不能留下继承默认权限的残项。
    with closing(isolated_sqlite.connect(str(root / "conversations.sqlite"))) as sql:
        sql.execute("CREATE TRIGGER fail_mode BEFORE INSERT ON chat_permission_modes "
                    "WHEN NEW.chat IN ('partial','partial-project') BEGIN SELECT RAISE(ABORT,'private-write'); END")
        sql.commit()
    plain = ("session-add", "partial", "保留")
    bound = ("--revision", "1", "session-add", "partial-project", "项目空会话", "proj")
    for args, chat in ((plain, "partial"), (bound, "partial-project")):
        result = save(root, *args, code=1)
        assert "session created" not in result["text"], (chat, result)
        assert invoke(root, "sessions") == sessions and invoke(root, "project", "proj") == project
        invoke(root, "session", chat, code=1)
        invoke(root, "permissions", chat, code=1)
        with closing(isolated_sqlite.connect(str(root / "conversations.sqlite"))) as sql:
            for table, column in (("chats", "id"), ("chat_properties", "chat"), ("chat_permission_modes", "chat")):
                assert sql.execute("SELECT COUNT(*) FROM " + table + " WHERE " + column + "=?", (chat,)).fetchone()[0] == 0
    with closing(isolated_sqlite.connect(str(root / "conversations.sqlite"))) as sql:
        sql.execute("DROP TRIGGER fail_mode")
        sql.commit()
    for args, chat in ((plain, "partial"), (bound, "partial-project")):
        assert save(root, *args)["mode"] == "request"
        assert read(root, "permissions.get", chat=chat) == dict(mode="request")
        assert read(root, "chats.metadata", id=chat) == dict(model="", draft="")
        save(root, "session-add", chat, "不要覆盖", code=1)
    assert invoke(root, "session", "partial")["session"]["title"] == "保留"
    assert invoke(root, "session", "partial-project")["session"]["title"] == "项目空会话"
    assert len(invoke(root, "sessions")["chats"]) == 5 and settings.read_bytes() == before
    print("PASS transaction rolls back chat, association and mode on failure, safe explicit retry and no overwrite")


if __name__ == "__main__":
    cases = dict(views=views, edits=edits, retained=retained, projects=projects, create=create, unbound=unbound,
                 invalid=invalid, directories=directories, leases=leases, identities=identities, atomic=atomic)
    for case in sys.argv[3:] or cases:
        with tempfile.TemporaryDirectory(prefix="cli-workspace-") as tmp:
            (partial if case == "partial" else cases[case])(Path(tmp).resolve())
