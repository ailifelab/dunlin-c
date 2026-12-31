"""用隔离的真实 C 服务验收桌面项目与会话的扩展命令，传入 CLI 和 SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import I, P, S, cli, data, encode, invoke, prepare, sdk
from cli_desktop_workspace import read
from desktop_fixture_sqlite import connect as ws_connect


# 这些用例只在临时的本地身份仓内确认固定设置操作，无模型、工具、联网或审批代理。
def workspace_ready(base, principal=b"local", history=False):
    root, catalog, store, request, _ = prepare(base)
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [P, S], I
    sdk.dc_transcript_restore.argtypes, sdk.dc_transcript_restore.restype = [P, S, S, S], I
    sdk.dc_index_pending.argtypes, sdk.dc_index_pending.restype = [P, C.c_uint], I
    try:
        if principal:
            assert sdk.dc_bind_identity(store, principal)
        if history:
            for key, title in (("origin", "分叉原文"), ("other", "普通原文")):
                body = dict(title=title, messages=[
                    dict(role="user", content="private-write snowfalcon"),
                    dict(role="assistant", content="private-instruction"),
                    dict(role="user", content="private-draft 待编辑\n"),
                    dict(role="assistant", content="不要重放"),
                ])
                assert sdk.dc_transcript_restore(store, key.encode(), b"local", encode(body))
            request("chats.update", id="origin", field="project", value="proj")
            request("chats.update", id="origin", field="draft", value="private-draft")
            assert sdk.dc_index_pending(store, 100) == 0
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    return root


def ws_invoke(root, *args, code=0, body=b""):
    output = invoke(root, "--json", "--identity", "local", *args, stdin=body, code=code)
    if code:
        if output:
            assert output["status"] == "error"
    else:
        assert output["identity"] == "local"
        assert str(root) not in json.dumps(output) and "owned-work" not in json.dumps(output)
    return output


def ws_terminal(root, *args, reply=b"yes\n", during=None, code=0, prompt=True, show_path=False, body=None):
    master, slave = pty.openpty()
    try:
        cmd = [cli, "--desktop-data", str(root), "--identity", "local", "--json", *args]
        with subprocess.Popen(cmd, cwd=root.parent, stdin=slave if body is None else subprocess.PIPE,
                              stderr=slave, stdout=subprocess.PIPE) as child:
            try:
                display = b""
                if body is not None:
                    try:
                        child.stdin.write(body)
                        child.stdin.close()
                    except BrokenPipeError:
                        assert not prompt
                    child.stdin = None
                if prompt:
                    while b"[y/N]" not in display:
                        ready = select.select([master, child.stdout], [], [], 10)[0]
                        assert master in ready, (args, child.poll(), display[:100])
                        display += os.read(master, 4096)
                    assert b"Identity local" in display
                    for hidden in (b"private-instruction", b"private-bookmark", b"private-draft", b"private-route"):
                        assert hidden not in display
                    if body:
                        assert body[:16] not in display
                    if during:
                        during()
                    if "session-delete-batch" in args and reply.startswith(b"yes\n"):
                        os.write(master, b"yes\n")
                        while display.count(b"[y/N]") < 2:
                            ready = select.select([master, child.stdout], [], [], 10)[0]
                            assert master in ready, (args, child.poll(), display[:100])
                            display += os.read(master, 4096)
                        assert b"Permanently delete" in display and b"private-" not in display
                        reply = reply[4:]
                    os.write(master, reply)
                raw, _ = child.communicate(timeout=10)
                assert child.returncode == code, (args, code, child.returncode, raw[:160])
                assert len(raw.splitlines()) == 1 and b"private-" not in raw and b"credential" not in raw
                if not show_path:
                    assert b"owned-work" not in raw and os.fsencode(root) not in raw
                result = json.loads(raw)
                assert result.get("status") == "error" if code else result["identity"] == "local"
                return result
            finally:
                if child.poll() is None:
                    child.terminate()
    finally:
        os.close(master)
        os.close(slave)


def ws_review(root, *args):
    review = ws_invoke(root, *args, "preview")
    digest = review["digest"]
    assert len(digest) == 64 and digest == bytes.fromhex(digest).hex()
    return (*args, "confirm", digest)


def ws_apply(root, *args, **options):
    return ws_terminal(root, *ws_review(root, *args), **options)


@contextmanager
def ws_sql(root):
    # 保留 C 写者直至独立夹具退出，防止另一版 SQLite 在最后关闭时移除持久 WAL 配套文件。
    store = sdk.dc_open(os.fsencode(root))
    assert store
    try:
        with closing(ws_connect(root / "conversations.sqlite")) as db:
            yield db
    finally:
        sdk.dc_close(store)


def ws_views(base):
    root = workspace_ready(base, history=True)
    help_text = json.loads(subprocess.check_output([cli, "--json", "help"], cwd=base, timeout=8))["help"]
    for name in ("project-show", "project-search", "project-set", "project-expanded", "project-rebind",
                 "project-remove", "project-delete", "project-references", "project-preview", "session-search",
                 "session-project", "session-workspace", "session-bind", "session-clear", "session-edit",
                 "session-delete", "session-add", "session-archive", "project-add", "project-rename"):
        assert name + " " in help_text, name
    work = base / "owned-work"
    catalog, db = sdk.dc_identity_open(os.fsencode(root)), sdk.dc_open(os.fsencode(root))
    assert catalog and db
    try:
        for index in range(102):
            assert sdk.dc_add_chat(db, ("new-%d" % index).encode(), b"Extra", b"")
        assert ws_invoke(root, "session-delete-batch", "preview")["sessions"] == 107
        project = ws_invoke(root, "project-show", "proj")["project"]
        assert project == dict(id="proj", name="项目", available=True, revision=1, chatCount=3, model="m0",
                               policy="readOnly", expanded=True, instructionBytes=19, referenceCount=0)
        assert ws_invoke(root, "project-search", "项目", "available", "true", "model", "m0",
                         "policy", "readOnly")["projects"] == [{k: v for k, v in project.items()
                                                                if k not in ("instructionBytes", "referenceCount")}]
        assert not ws_invoke(root, "project-search", "available", "false")["projects"]
        assert not ws_invoke(root, "project-search", "private-instruction")["projects"]
        assert not ws_invoke(root, "session-search", "private-draft")["chats"]
        first = ws_invoke(root, "session-search", "project", "proj", "limit", "2")
        last = ws_invoke(root, "session-search", "project", "proj", "limit", "2", "offset", "2")
        assert first["has_more"] and first["next_offset"] == 2 and not last["has_more"] and last["next_offset"] == 4
        assert {row["id"] for row in first["chats"] + last["chats"]} == {"first", "second", "third", "origin"}
        assert ws_invoke(root, "session-search", "FIRST", "active", "false", "pinned", "true")["chats"][0]["id"] == "first"
        assert [row["id"] for row in ws_invoke(root, "session-search", "archived", "true")["chats"]] == ["third"]
        assert ws_invoke(root, "session-search", "分叉", "in", "title")["chats"][0]["id"] == "origin"
        assert ws_invoke(root, "session-search", "project", "", "offset", "102")["chats"][0]["id"] == "other"
        assert not ws_invoke(root, "session-search", "since", str(2**63-1))["chats"]
        assert ws_invoke(root, "session-workspace", "third")["workspace"] == dict(
            bound=True, project="proj", available=True, revision=1, projectRevision=1)
        for view, item, field in [("project-show", "proj", "project"), ("session-workspace", "first", "workspace")]:
            ws_invoke(root, view, item, "path", code=64, body=b"yes\n")
            ws_terminal(root, view, item, "path", reply=b"\n", code=1)
            assert ws_terminal(root, view, item, "path", show_path=True)[field]["path"] == str(work)
        ws_invoke(root, "--revision", "1", "project-expanded", "proj", "false", code=69)
        ws_invoke(root, "--revision", "1", "project-set", "proj", "policy", "ask", "preview")
        ws_invoke(root, "session-bind", "second", str(work), "preview")
        (work / "held.txt").write_text("owned only")
        with closing(ws_connect(root / "conversations.sqlite")) as sql:
            version = sql.execute("PRAGMA data_version").fetchone()
            assert not ws_invoke(root, "project-references", "proj")["references"]
            assert ws_invoke(root, "project-preview", "proj", "file", "held.txt")["bytes"] == 10
            assert ws_invoke(root, "project-preview", "proj", "list")["files"]
            assert ws_invoke(root, "session-delete", "origin", "delete-memories", "preview")["cleanup"]["messages"] == 4
            assert {hit["id"] for hit in ws_invoke(root, "session-search", "snowfalcon", "in", "messages")["hits"]} == {"origin", "other"}
            assert sql.execute("PRAGMA data_version").fetchone() == version
    finally:
        sdk.dc_close(db)
        sdk.dc_identity_close(catalog)
    query = ("session-search", "snowfalcon", "in", "messages")
    hits = ws_invoke(root, *query)["hits"]
    assert {hit["id"] for hit in hits} == {"origin", "other"}
    assert all(hit["role"] == "user" and hit["sequence"] == 0 and "text" not in hit for hit in hits)
    assert [hit["id"] for hit in ws_invoke(root, *query, "project", "proj")["hits"]] == ["origin"]
    assert [hit["id"] for hit in ws_invoke(root, *query, "project", "")["hits"]] == ["other"]
    assert not ws_invoke(root, *query, "since", str(2**63-1))["hits"]
    with ws_sql(root) as sql:
        # 底层角色和索引正文未变，桌面显示记录已把该项识别为资料引用。
        state = json.loads(sql.execute("SELECT state FROM chats WHERE id='other'").fetchone()[0])
        state["messages"][0]["_dunlin_reference"] = dict(test="private-write")
        sql.execute("UPDATE chats SET state=? WHERE id='other'", (json.dumps(state),))
        sql.commit()
    assert read(root, "chat.messages", chat="other")[0]["role"] == "reference"
    assert [hit["id"] for hit in ws_invoke(root, *query)["hits"]] == ["origin"]
    ws_terminal(root, "project-show", "proj", "path", code=69,
                during=lambda: ws_invoke(root, "--revision", "1", "project-rename", "proj", "changed"))
    print("PASS project and session filters across 100 rows under both leases, interactive paths, real indexed locations")


def ws_properties(base):
    root = workspace_ready(base)
    original, = read(root, "projects.list")
    registry = read(root, "config.list")
    rev = ("--revision", "1")
    assert ws_invoke(root, *rev, "project-expanded", "proj", "false")["expanded"] is False
    assert read(root, "projects.list") == [dict(original, expanded=False)]
    ws_invoke(root, "--revision", "2", "project-expanded", "proj", "true", code=69)
    assert ws_invoke(root, *rev, "project-expanded", "proj", "true")["expanded"] is True
    change = (*rev, "project-set", "proj", "policy", "ask")
    args = ws_review(root, *change)
    ws_invoke(root, *args, body=b"yes\n", code=64)
    ws_terminal(root, *args, reply=b"\n", code=1)
    ws_terminal(root, *args, reply=b"yesterday\n", code=1)
    ws_terminal(root, *change, "confirm", "0"*64, prompt=False, code=69)
    ws_invoke(root, *rev, "project-set", "proj", "model", "missing", "preview", code=1)
    assert read(root, "projects.list") == [original]
    # 确认期间允许别的写者取得锁，但原预览不能提交到新版本。
    ws_terminal(root, *args, during=lambda: ws_invoke(root, *rev, "project-rename", "proj", "迁移项目"), code=69)
    current = dict(original, name="迁移项目", revision=2)
    assert read(root, "projects.list") == [current]
    for action, target in [(("policy", "ask"), dict(policy="ask")),
                           (("policy", "noTools"), dict(policy="noTools")),
                           (("model", "m2"), dict(model="m2")),
                           (("model-default",), dict(model="")),
                           (("name", "研究项目"), dict(name="研究项目"))]:
        rev = ("--revision", str(current["revision"]))
        result = ws_apply(root, *rev, "project-set", "proj", *action)
        current.update(target)
        current["revision"] += 1
        assert result == dict(identity="local", id="proj", revision=current["revision"], field=action[0])
        assert read(root, "projects.list") == [current]
    instructions = "私有指令🌿\r\n" + "x" * (16384-len("私有指令🌿\r\n\n".encode())) + "\n"
    body = instructions.encode()
    assert len(body) == 16384
    command = ("--stdin", "--revision", str(current["revision"]), "project-set", "proj", "instructions")
    for invalid in (b"", b" \t\n", b"abc\x00def", b"\xff", body+b"X"):
        ws_invoke(root, *command, "preview", body=invalid, code=64)
    review = ws_invoke(root, *command, "preview", body=body)
    assert review["instructionBytes"] == 16384 and instructions not in json.dumps(review, ensure_ascii=False)
    ws_invoke(root, *command, "confirm", review["digest"], body=body, code=64)
    ws_terminal(root, *command, "confirm", review["digest"], body=b"changed", prompt=False, code=69)
    ws_terminal(root, *command, "confirm", review["digest"], body=body, reply=b"no\n", code=1)
    assert read(root, "projects.list") == [current]
    ws_terminal(root, *command, "confirm", review["digest"], body=body)
    current.update(instructions=instructions, revision=current["revision"]+1)
    assert read(root, "projects.list") == [current]
    ws_terminal(root, *command, "confirm", review["digest"], body=body, prompt=False, code=69)
    ws_apply(root, "--revision", str(current["revision"]), "project-set", "proj", "instructions-clear")
    assert read(root, "projects.list") == [dict(current, instructions="", revision=current["revision"]+1)]
    assert read(root, "config.list") == registry and read(root, "permissions.get", chat="first")["mode"] == "agent"
    before = read(root, "projects.list")
    # 用户确认期间切换了同一配置版本所指的模型信息，原有选择需重新核对。
    for key in (("model", "m0"), ("model-default",)):
        config_rev = str(read(root, "config.list")["revision"])
        ws_apply(root, "--revision", str(before[0]["revision"]), "project-set", "proj", *key,
                 during=lambda: ws_invoke(root, "--revision", config_rev, "model-edit", "m0", "name", "新模型"+config_rev),
                 code=69)
        assert read(root, "projects.list") == before
    print("PASS revisioned settings, explicit review, declined/stale writes, preserved private fields and 16 KiB UTF-8")


def ws_files(base):
    root = workspace_ready(base)
    work = base / "owned-work"
    doc = work / "资料" / "hello.txt"
    doc.parent.mkdir()
    doc.write_text("private-write 文档\n")
    (work / "link").symlink_to(doc.parent)
    (work / "file-link").symlink_to(doc)
    (work / "invalid").write_bytes(b"\xff\xfe")
    # 桌面 files.read 对整个 JSON 编码结果实施 64 KiB 上限，含路径、摘要和正文。
    limit = 65536-len(json.dumps(dict(path="limit", sha256="0"*64, text=""), separators=(",", ":")))
    assert limit == 65434
    (work / "limit").write_bytes(b"a"*limit)
    (work / "big").write_bytes(b"z"*65537)
    (work / ".EnV.local").write_text("fixture")
    (work / "token.PEM").write_text("fixture")
    (work / ".ssh").mkdir()
    (work / ".ssh" / "public").write_text("fixture")
    (work / "outside").symlink_to(root)
    (base / "outside.txt").write_text("private-write")
    os.link(base / "outside.txt", work / "hard-link")
    ls = ws_invoke(root, "project-preview", "proj", "list")["files"]
    assert any(item["path"] == "资料" and item["directory"] for item in ls)
    assert not {"link", "file-link", "outside", ".ssh", ".EnV.local", "token.PEM"}.intersection(item["path"] for item in ls)
    path = doc.relative_to(work).as_posix()
    listing = ws_invoke(root, "project-preview", "proj", "list", "资料", "second")["files"]
    assert listing == [dict(path=path, directory=False, size=doc.stat().st_size)]
    assert ws_invoke(root, "project-preview", "proj", "file", "limit")["bytes"] == limit
    for size in (limit+1, 65536):
        (work / "limit").write_bytes(b"a"*size)
        ws_invoke(root, "project-preview", "proj", "file", "limit", code=1)
    for bad in ("link/hello.txt", "file-link", "big", "invalid", "资料", "outside/conversations.sqlite", "missing", "hard-link",
                ".EnV.local", ".ssh/public", "token.PEM"):
        ws_invoke(root, "project-preview", "proj", "file", bad, code=1)
    for bad in ("", "a/../b", "..", "./b", "/etc/passwd", "b\\c", "a//b", "a/", ".dunlin-test", "a"*256):
        ws_invoke(root, "project-preview", "proj", "file", bad, code=64)
    sha = ws_invoke(root, "project-preview", "proj", "file", path)["sha256"]
    assert sha == hashlib.sha256(doc.read_bytes()).hexdigest()
    cmd = ("--revision", "1", "project-set", "proj", "pin", path, sha)
    ws_invoke(root, *cmd[:-1], "0"*64, "preview", code=69)
    ws_apply(root, *cmd, during=lambda: doc.write_text("替换"), code=69)
    assert read(root, "projects.list")[0]["context"] == []
    sha = ws_invoke(root, "project-preview", "proj", "file", path, "first")["sha256"]
    ws_apply(root, *cmd[:-1], sha)
    ref = dict(path=path, currentSHA=sha, baselineSHA=sha, state="current")
    assert ws_invoke(root, "project-references", "proj", "first")["references"] == [ref]
    doc.write_text("版本二")
    assert ws_invoke(root, "project-references", "proj")["references"][0]["state"] == "changed"
    new = hashlib.sha256(doc.read_bytes()).hexdigest()
    ws_apply(root, "--revision", "2", "project-set", "proj", "pin", path, new)
    assert ws_invoke(root, "project-references", "proj")["references"] == [dict(ref, currentSHA=new, baselineSHA=new)]
    doc.unlink()
    assert ws_invoke(root, "project-references", "proj")["references"] == [dict(path=path, baselineSHA=new, state="unavailable")]
    ws_apply(root, "--revision", "3", "project-set", "proj", "unpin", path)
    assert not ws_invoke(root, "project-references", "proj")["references"]
    for revision, name in [(4, "first.txt"), (5, "second.txt")]:
        (work / name).write_text(name)
        sha = hashlib.sha256(name.encode()).hexdigest()
        ws_apply(root, "--revision", str(revision), "project-set", "proj", "pin", name, sha)
    assert read(root, "projects.list")[0]["context"] == ["first.txt", "second.txt"]
    ws_apply(root, "--revision", "6", "project-set", "proj", "unpin-all")
    assert not ws_invoke(root, "project-references", "proj")["references"]
    assert all((work / name).read_text() == name for name in ("first.txt", "second.txt"))
    assert read(root, "projects.list")[0]["bookmark"] == "private-bookmark"
    print("PASS bound references, canonical paths, encoded limits, symlink refusal, stale SHA, re-pin and unpin")


def ws_bindings(base):
    root = workspace_ready(base, history=True)
    old = base / "owned-work"
    moved, other, replacement = base / "新位置", base / "不同目录", base / "替换"
    other.mkdir()
    (old / "stay.txt").write_text("keep")
    (other / "stay.txt").write_text("different")
    session = lambda: read(root, "chats.workspace.get", chat="origin")
    original = session()
    # 导入聊天先绑定到私有目录，随后移动入项目，故这里已是第二次绑定。
    assert original["revision"] == 2 and original["projectRevision"] == 1
    history = read(root, "chat.messages", chat="origin")
    draft = read(root, "chats.metadata", id="origin")
    old.rename(moved)
    assert not ws_invoke(root, "project-show", "proj")["project"]["available"]
    command = ("--revision", "1", "project-rebind", "proj", str(moved))
    review = ws_invoke(root, *command, "preview")
    assert review["relocated"] == 4 and review["sessions"] == 4 and review["archived"] == 1
    ws_apply(root, *command)
    project, = read(root, "projects.list")
    assert project["path"] == str(moved) and not project["bookmark"] and project["revision"] == 2
    assert session() == dict(original, path=str(moved), revision=3, projectRevision=2)
    assert read(root, "chats.workspace.get", chat="third")["path"] == str(moved)
    ws_apply(root, "--revision", "2", "project-rebind", "proj", str(other))
    assert session() == dict(original, path=str(moved), revision=3, projectRevision=3)
    assert read(root, "projects.list")[0]["path"] == str(other)
    preview = ("project-preview", "proj", "file", "stay.txt")
    assert ws_invoke(root, *preview)["sha256"] == hashlib.sha256(b"different").hexdigest()
    assert ws_invoke(root, *preview, "origin")["sha256"] == hashlib.sha256(b"keep").hexdigest()
    ws_invoke(root, *preview, "other", code=1)
    ws_invoke(root, "--revision", "3", "session-add", "fresh", "新聊天", "proj")
    assert read(root, "chats.workspace.get", chat="fresh")["path"] == str(other)
    ws_invoke(root, "session-clear", "origin", "preview", code=1)
    ws_apply(root, "session-project", "origin")
    assert session()["project"] == "" and session()["path"] == str(moved)
    ws_apply(root, "session-clear", "origin")
    assert not session()["path"] and not session()["project"] and session()["origin"] == "unbound"
    ws_invoke(root, "session-clear", "origin", "preview", code=1)
    def swap():
        other.rename(replacement)
        other.mkdir()
    ws_apply(root, "session-bind", "origin", str(other), during=swap, code=69)
    assert not session()["path"] and not ws_invoke(root, "project-show", "proj")["project"]["available"]
    ws_invoke(root, "--revision", "3", "session-project", "origin", "proj", "preview", code=69)
    ws_apply(root, "--revision", "3", "project-rebind", "proj", str(other))
    assert read(root, "chats.workspace.get", chat="fresh")["available"] is False
    ws_apply(root, "session-bind", "origin", str(moved))
    assert session()["available"] and session()["project"] == "" and session()["path"] == str(moved)
    ws_invoke(root, "--revision", "3", "session-project", "origin", "proj", "preview", code=69)
    ws_apply(root, "--revision", "4", "session-project", "origin", "proj")
    assert session()["available"] and session()["project"] == "proj" and session()["path"] == str(other)
    ws_apply(root, "session-bind", "origin", str(moved))
    assert session()["project"] == "proj" and session()["path"] == str(moved)
    assert read(root, "chat.messages", chat="origin") == history and read(root, "chats.metadata", id="origin") == draft
    assert read(root, "permissions.get", chat="first") == dict(mode="agent")
    assert (moved / "stay.txt").read_text() == "keep" and (replacement / "stay.txt").read_text() == "different"
    # 目录身份在确认前变化时仍必须拒绝。恢复后用真实确认验证独立绑定及同路径的另一项目。
    original = base / "saved-workspace"
    moved.rename(original)
    moved.mkdir()
    ws_invoke(root, "session-edit", "origin", "wrong-project", "preview", code=1)
    invoke(root, "session", "wrong-project", code=1)
    moved.rmdir()
    original.rename(moved)
    ws_apply(root, "session-edit", "origin", "wrong-project", reply=b"no\n", code=1)
    invoke(root, "session", "wrong-project", code=1)
    result = ws_apply(root, "session-edit", "origin", "custom-child")
    assert result["project"] == "proj" and result["sent"] is False
    assert read(root, "chats.workspace.get", chat="custom-child")["path"] == str(moved)
    ws_invoke(root, "project-add", "colliding", "其他项目", str(moved))
    result = ws_apply(root, "session-edit", "origin", "overlap-child")
    assert result["project"] == "proj" and result["sent"] is False
    assert read(root, "chats.workspace.get", chat="overlap-child")["path"] == str(moved)
    assert read(root, "chat.messages", chat="overlap-child") == history[:2]
    assert read(root, "chats.metadata", id="overlap-child")["draft"] == history[2]["content"]
    assert read(root, "chat.messages", chat="origin") == history and read(root, "chats.metadata", id="origin") == draft
    saved = read(root, "projects.list")
    for command in (("project-rebind", "proj", str(moved)), ("project-set", "proj", "name", "其他项目")):
        ws_apply(root, "--revision", "4", *command, code=69)
        assert read(root, "projects.list") == saved
    print("PASS physical relocation versus new defaults, replacement race, scoped files, detach, clear and explicit binding")


def ws_edit(base):
    root = workspace_ready(base, history=True)
    source = read(root, "chat.messages", chat="origin")
    draft = read(root, "chats.metadata", id="origin")
    assert source[2]["content"] == "private-draft 待编辑\n" and len(source) == 4
    ws_invoke(root, "session-edit", "first", "child", "preview", code=1)
    cmd = ("session-edit", "origin", "child")
    checked = ws_review(root, *cmd)
    ws_terminal(root, *checked, reply=b"no\n", code=1)
    invoke(root, "session", "child", code=1)
    def revise():
        with ws_sql(root) as db:
            state = json.loads(db.execute("SELECT state FROM chats WHERE id='origin'").fetchone()[0])
            state["messages"][2]["content"] = "new draft"
            db.execute("UPDATE chats SET state=? WHERE id='origin'", (json.dumps(state),))
            db.commit()
    ws_terminal(root, *checked, during=revise, code=69)
    invoke(root, "session", "child", code=1)
    updated = read(root, "chat.messages", chat="origin")
    assert updated[2]["content"] == "new draft"
    result = ws_apply(root, *cmd)
    assert result["through"] == 1 and result["child"] == "child" and result["sent"] is False
    assert read(root, "chat.messages", chat="child") == source[:2]
    assert read(root, "chats.metadata", id="child")["draft"] == "new draft"
    assert read(root, "chats.workspace.get", chat="child")["project"] == "proj"
    assert read(root, "chat.messages", chat="origin") == updated
    assert read(root, "chats.metadata", id="origin") == draft
    assert read(root, "permissions.get", chat="child") == dict(mode="request")
    ws_apply(root, *cmd, code=1)
    assert read(root, "chat.messages", chat="child") == source[:2]
    assert read(root, "chats.metadata", id="child")["draft"] == "new draft"
    assert not (root / "command-server.json").exists()
    print("PASS latest user branch, same-sequence replacement refused, retained source, no overwrite and no send")


def ws_project_removal(base):
    for mode in ("keep", "archive", "delete"):
        folder = base / mode
        folder.mkdir(mode=0o700)
        root = workspace_ready(folder, history=True)
        work = folder / "owned-work"
        marker = work / "stay"
        marker.write_text("unchanged")
        cmd = ("--revision", "1", "project-delete", "proj") if mode == "delete" else (
            "--revision", "1", "project-remove", "proj", mode)
        review = ws_invoke(root, *cmd, "preview")
        assert review["mode"] == mode and review["sessions"] == 4 and review["archived"] == 1
        if mode == "delete":
            assert review["messages"] == 4 and review["memories"] == 0
        args = (*cmd, "confirm", review["digest"])
        ws_invoke(root, *args, code=64, body=b"yes\n")
        ws_terminal(root, *args, reply=b"n\n", code=1)
        assert ws_invoke(root, "project-show", "proj")["project"]["revision"] == 1
        # 归档成员不在项目 chatCount 内，但不能在预览之后悄悄加入清理范围。
        def archive_new():
            ws_invoke(root, "--revision", "1", "session-add", "later", "later", "proj")
            ws_invoke(root, "session-archive", "later")
        ws_terminal(root, *args, during=archive_new, code=69)
        latest = ws_invoke(root, *cmd, "preview")
        assert latest["digest"] != review["digest"] and latest["archived"] == 2 and latest["sessions"] == 5
        assert read(root, "projects.list")[0]["chatCount"] == 3
        with ws_sql(root) as db:
            db.execute("CREATE TRIGGER stop_remove BEFORE DELETE ON projects BEGIN SELECT RAISE(ABORT,'private-write'); END")
            db.commit()
        before = invoke(root, "sessions")
        ws_apply(root, *cmd, code=1)
        assert invoke(root, "sessions") == before and read(root, "projects.list")[0]["id"] == "proj"
        with ws_sql(root) as db:
            db.execute("DROP TRIGGER stop_remove")
            db.commit()
        result = ws_apply(root, *cmd)
        assert result == dict(identity="local", id="proj", mode=mode, sessions=5, removed=True)
        assert read(root, "projects.list") == [] and marker.read_text() == "unchanged"
        rows = invoke(root, "sessions")["chats"]
        assert any(x["id"] == "other" and not x["archived"] for x in rows)
        if mode == "delete":
            assert [x["id"] for x in rows] == ["other"]
            assert {r["id"] for r in ws_invoke(root, "session-search", "snowfalcon", "in", "messages")["hits"]} == {"other"}
        else:
            assert len(rows) == 6
            for row in rows:
                if row["id"] == "other":
                    continue
                binding = read(root, "chats.workspace.get", chat=row["id"])
                assert binding["path"] == str(work) and binding["available"] and not binding["project"] and not row["project"]
                assert row["archived"] == (mode == "archive" or row["id"] in ("third", "later"))
            assert read(root, "chats.metadata", id="origin")["draft"] == "private-draft"
    print("PASS remove/keep/archive and atomic project deletion, including archived churn, rollback and disk preservation")


def ws_session_removal(base):
    root = workspace_ready(base, history=True)
    sdk.dc_identity_knowledge_call.argtypes, sdk.dc_identity_knowledge_call.restype = [P, S, S], P
    def knowledge(**fields):
        db = sdk.dc_open(os.fsencode(root))
        assert db
        try:
            return data(sdk.dc_identity_knowledge_call(db, b"local", encode(fields)))
        finally:
            sdk.dc_close(db)

    for chat in ("origin", "other"):
        source = read(root, "chat.messages", chat=chat)[0]
        knowledge(op="memory.create", id="memory-"+chat, subject="local", kind="preference", scope="global",
                  scopeID="", sourceChat=chat, sourceSequence=0, sourceHash=source["sourceHash"], text="saved value")
    command = ("session-delete", "origin", "keep-memories")
    preview = ws_invoke(root, *command, "preview")
    assert preview["cleanup"]["memories"] == preview["cleanup"]["preservable"] == 1
    assert preview["cleanup"]["messages"] == 4 and preview["cleanup"]["exclusiveBytes"] > 0
    ws_terminal(root, *command[:-1], "delete-memories", "confirm", preview["digest"], prompt=False, code=69)
    def change_draft():
        with ws_sql(root) as db:
            db.execute("UPDATE chat_properties SET draft='private-write' WHERE chat='origin'")
            db.commit()
    ws_terminal(root, *command, "confirm", preview["digest"], during=change_draft, code=69)
    assert read(root, "chats.metadata", id="origin")["draft"] == "private-write"
    with ws_sql(root) as db:
        db.execute("CREATE TRIGGER stop_delete BEFORE DELETE ON chats BEGIN SELECT RAISE(ABORT,'private-write'); END")
        db.commit()
    ws_apply(root, *command, code=1)
    assert len(read(root, "chat.messages", chat="origin")) == 4
    with ws_sql(root) as db:
        db.execute("DROP TRIGGER stop_delete")
        db.commit()
    assert ws_apply(root, *command)["deleted"]
    assert ws_apply(root, "session-delete", "other", "delete-memories")["deleted"]
    assert ws_apply(root, "session-delete", "third", "delete-memories")["deleted"]
    assert {r["id"] for r in invoke(root, "sessions")["chats"]} == {"first", "second"}
    keep, = knowledge(op="memory.list", scope="global", scopeID="")["rows"]
    assert keep["id"] == "memory-origin" and keep["independent"]
    assert not ws_invoke(root, "session-search", "snowfalcon", "in", "messages")["hits"]
    ws_invoke(root, *command, "preview", code=1)
    print("PASS deletion preview, same-size draft race, rollback, archived chats, memory choice and stale index suppression")


def ws_delete_batch(base):
    root = workspace_ready(base, history=True)
    command = "session-delete-batch"
    marker = base / "owned-work" / "keep.txt"
    marker.write_text("keep")
    preview = ws_invoke(root, command, "preview")
    assert preview["sessions"] == preview["eligible"] == 5 and preview["archived"] == 1
    args = (command, "confirm", preview["digest"])
    for bad in [(command,), (command, "all", "preview"), ("--stdin", command, "preview"),
                ("--revision", "1", command, "preview"), args]:
        ws_invoke(root, *bad, code=64, body=b"yes\nyes\n")
    ws_terminal(root, *args, reply=b"no\n", code=1)
    ws_terminal(root, *args, reply=b"yes\nno\n", code=1)
    for acquire, release in [(sdk.dc_identity_open, sdk.dc_identity_close), (sdk.dc_open, sdk.dc_close)]:
        handle = acquire(os.fsencode(root))
        assert handle
        try:
            ws_terminal(root, *args, reply=b"yes\nyes\n", code=69)
        finally:
            release(handle)

    def change():
        with ws_sql(root) as db:
            with db:
                db.execute("UPDATE chat_properties SET draft='private-write' WHERE chat='origin'")
    ws_terminal(root, *args, during=change, reply=b"yes\nyes\n", code=69)
    assert len(invoke(root, "sessions")["chats"]) == 5
    with ws_sql(root) as db:
        with db:
            for chat, flags in (("first", dict(active=True)), ("second", dict(pending_operation="private-write")),
                                ("third", dict(pending="private-write"))):
                state = dict(version=2, active=False, rounds=1, messages=[])
                state.update(flags)
                db.execute("UPDATE chats SET state=? WHERE id=?", (json.dumps(state), chat))
            db.execute("CREATE TRIGGER stop_one BEFORE DELETE ON chats WHEN OLD.id='origin' "
                       "BEGIN SELECT RAISE(ABORT,'private-write'); END")
    changes = root / "changes"
    changes.mkdir(exist_ok=True)
    for chat in ("origin", "other", "third"):
        (changes / (chat + ".json")).write_text("cache")
    plan = ws_invoke(root, command, "preview")
    assert plan["protected"] == 3 and plan["eligible"] == 2
    result = ws_apply(root, command, reply=b"yes\nyes\n")
    assert result["deleted"] == 1 and result["remaining"] == 4 and result["failed"] == 1
    assert {p.name for p in changes.glob("*.json")} == {"origin.json", "third.json"}
    assert result["cacheErrors"] == 0
    assert result["protected"] == 3 and result["unknown"] == 0 and not result["complete"]
    assert {r["id"] for r in invoke(root, "sessions")["chats"]} == {"first", "second", "third", "origin"}
    with ws_sql(root) as db:
        with db:
            db.execute("DROP TRIGGER stop_one")
            db.execute("UPDATE chats SET state=NULL")
    result = ws_apply(root, command, reply=b"yes\nyes\n")
    assert not list(changes.glob("*.json"))
    assert result["deleted"] == 4 and result["remaining"] == 0 and result["complete"]
    assert not invoke(root, "sessions")["chats"] and marker.read_text() == "keep"
    assert read(root, "projects.list")[0]["id"] == "proj"
    ws_invoke(root, command, "preview", code=1)
    print("PASS reviewed deletion, double confirmation, writer exclusion, draft race, protected and rolled-back rows")


def ws_invalid(base):
    root = workspace_ready(base)
    work = base / "owned-work"
    other = base / "other"
    other.mkdir()
    (base / "link").symlink_to(other)
    (other / "file").write_text("ordinary")
    original = invoke(root, "sessions")
    project = read(root, "projects.list")
    command = ("--revision", "1", "project-set", "proj", "policy", "ask", "preview")
    invoke(root, "--json", *command, code=64)
    invoke(root, "--json", "--identity", "not-local", *command, code=69)
    for flags in [("--stdin",), ("--terminal-approval",), ("--approval-default", "yes"), ("--events",),
                  ("--config", "test.json"), ("--permissions", "request")]:
        ws_invoke(root, *flags, *command, code=64)
    for args in [
        ("session-workspace",), ("session-workspace", "wrong/id"), ("project-show", "x"*65),
        ("project-set", "proj", "policy", "ask", "preview"),
        ("--revision", "1", "project-set", "proj", "policy", "full-access", "preview"),
        ("--revision", "1", "project-set", "proj", "raw", "chats.update", "preview"),
        ("--revision", "1", "project-set", "proj", "instructions", "private-instruction", "preview"),
        ("--revision", "1", "project-set", "proj", "instructions", "preview"),
        ("--revision", "1", "project-set", "proj", "name", b"\xff", "preview"),
        ("--revision", "1", "project-set", "proj", "pin", "file", "a"*63, "preview"),
        ("--revision", "1", "project-delete", "proj", "confirm", "Z"*64),
        ("--revision", "1", "project-delete", "proj", "yes"),
        ("--revision", "0", "project-delete", "proj", "preview"),
        ("--revision", "1", "project-remove", "proj", "delete", "preview"),
        ("--revision", "1", "project-expanded", "proj", "1"),
        ("--revision", "1", "project-show", "proj"),
        ("--revision", "1", "session-project", "second", "preview"),
        ("--revision", "1", "session-bind", "second", str(work), "preview"),
        ("--revision", "1", "session-delete", "second", "keep-memories", "preview"),
        ("session-delete", "first"), ("project-remove", "proj"), ("session-delete", "first", "preview"),
        ("--revision", "1", "project-remove", "proj"), ("--revision", "1", "project-delete", "proj"),
        ("session-clear", "second", "true"), ("session-edit", "second", "second", "preview"),
        ("session-project", "first", "proj", "preview"), ("session-bind", "first", "not-absolute", "preview"),
        ("project-search", "available", "yes"), ("session-search", "pinned", "1"),
        ("project-search", "limit", "101"), ("session-search", "limit", "0"),
        ("session-search", "offset", "-1"), ("session-search", "since", str(2**63)),
        ("session-search", "in", "messages"), ("session-search", "project", "/path"),
        ("session-search", "limit", "1", "limit", "5"), ("project-search", "model", "id/"),
        ("--stdin", "session-search", "test"), ("--stdin", "project-show", "proj"),
    ]:
        ws_invoke(root, *args, code=64)
    for path in (root, base, root/"Chat Workspace", base/"missing", base/"link", other/"file"):
        ws_invoke(root, "--revision", "1", "project-rebind", "proj", str(path), "preview", code=1)
        ws_invoke(root, "session-bind", "second", str(path), "preview", code=1)
    assert invoke(root, "sessions") == original and read(root, "projects.list") == project
    for i, principal in enumerate((None, b"other")):
        temp = base / ("bad-%d" % i)
        temp.mkdir()
        other_root = workspace_ready(temp, principal=principal)
        for args in (command, ("project-show", "proj"), ("session-search", "first"),
                     ("session-delete", "first", "delete-memories", "preview"),
                     ("--revision", "1", "project-expanded", "proj", "false")):
            ws_invoke(other_root, *args, code=69)
        assert read(other_root, "projects.list")[0]["expanded"]
    print("PASS invalid UTF-8, arity, option collisions, forged tokens, unbound owners, canonical and overlapping roots")


def ws_concurrency(base):
    root = workspace_ready(base, history=True)
    cmd = ("--revision", "1", "project-set", "proj", "policy", "ask")
    args = ws_review(root, *cmd)
    original = read(root, "projects.list")
    for acquire, release in [(sdk.dc_identity_open, sdk.dc_identity_close), (sdk.dc_open, sdk.dc_close)]:
        handle = acquire(os.fsencode(root))
        assert handle
        try:
            ws_terminal(root, *args, code=69)
            ws_invoke(root, "--revision", "1", "project-expanded", "proj", "false", code=69)
        finally:
            release(handle)
    assert read(root, "projects.list") == original
    def switch_back():
        handle = sdk.dc_identity_open(os.fsencode(root))
        assert handle
        try:
            rows = data(sdk.dc_identity_request(handle, encode(dict(op="create", id="other", name="Second",
                                                                    kind="person", members=[]))))
            for name in ("other", "local"):
                profile = next(row for row in rows if row["id"] == name)
                rows = data(sdk.dc_identity_request(handle, encode(dict(op="select", id=name, epoch=profile["epoch"]))))
        finally:
            sdk.dc_identity_close(handle)
    batch = ws_review(root, "session-delete-batch")
    ws_terminal(root, *args, during=switch_back, code=69)
    ws_terminal(root, *batch, prompt=False, code=69)
    assert len(invoke(root, "sessions")["chats"]) == 5
    assert read(root, "projects.list") == original
    ws_terminal(root, *args, prompt=False, code=69)
    state = encode(dict(version=1, active=True, rounds=1, messages=[dict(role="user", content="private-write")]))
    with ws_sql(root) as db:
        db.execute("UPDATE chats SET state=? WHERE id='second'", (state.decode(),))
        db.commit()
    for item in (cmd, ("--revision", "1", "project-delete", "proj"),
                 ("--revision", "1", "project-remove", "proj", "archive"),
                 ("--revision", "1", "project-rebind", "proj", str(base / "owned-work")),
                 ("session-project", "second"), ("session-bind", "second", str(base / "owned-work")),
                 ("session-edit", "second", "child"), ("session-delete", "second", "delete-memories")):
        ws_invoke(root, *item, "preview", code=1)
    assert read(root, "projects.list") == original
    assert read(root, "chats.summary", id="second")["active"]
    print("PASS identity and store lease conflicts, switch-away-and-back epoch, active checkpoint blocks reviewed changes")


def ws_pending(base):
    root = workspace_ready(base)
    change = ("--revision", "1", "project-set", "proj", "policy", "ask")
    delete = ("--revision", "1", "project-delete", "proj")
    original = read(root, "projects.list")
    args = ws_review(root, *change)
    with closing(ws_connect(root / "conversations.sqlite")) as db:
        for chat, guard in (("second", dict(pending="private-write")), ("second", dict(sealed=True)),
                            ("second", dict(pending_operation="private-write")), ("third", dict(pending="private-write"))):
            state = json.dumps(dict(version=2, active=False, rounds=1, messages=[], **guard))
            with db:
                db.execute("UPDATE chats SET state=? WHERE id=?", (state, chat))
            assert read(root, "chats.summary", id=chat)["active"] is False
            version = db.execute("PRAGMA data_version").fetchone()
            for item in (change, delete, ("session-delete", chat, "delete-memories"), ("session-project", chat)):
                ws_invoke(root, *item, "preview", code=1)
            if chat == "third":
                folder, moved = base / "owned-work", base / "moving"
                folder.rename(moved)
                ws_invoke(root, "--revision", "1", "project-rebind", "proj", str(moved), "preview", code=1)
                ws_invoke(root, "session-bind", chat, str(moved), "preview", code=1)
                moved.rename(folder)
            assert db.execute("PRAGMA data_version").fetchone() == version
            with db:
                db.execute("UPDATE chats SET state=NULL WHERE id=?", (chat,))
        def pending():
            with db:
                db.execute("INSERT INTO grant_records(id,chat,tool,args,args_hash,status,started) "
                           "VALUES(1,'first','owned','private-write','secret','awaiting',123)")
        ws_terminal(root, *args, during=pending, code=1)
        ws_apply(root, "session-delete-batch", reply=b"yes\nyes\n", code=1)
        assert len(invoke(root, "sessions")["chats"]) == 3
        assert db.execute("SELECT status FROM grant_records").fetchall() == [("awaiting",)]
        for kind in ("awaiting", "issued_once", "active", "revoking"):
            with db:
                if kind == "issued_once":
                    db.execute("UPDATE grant_records SET status='issued_once' WHERE id=1")
                if kind == "active":
                    db.execute("UPDATE grant_records SET status='denied' WHERE id=1")
                    db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires) "
                               "VALUES('lease','local','first','fixture','private-write','none',12,13)")
                    # 分页首屏全是历史记录，不能漏检下一页的未决授权。
                    db.executemany("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state) "
                                   "VALUES(?,'local','first','fixture','private-write','none',12,13,'expired')",
                                   [("archived-%d" % i,) for i in range(201)])
                if kind == "revoking":
                    db.execute("UPDATE capability_leases SET state='revoking',generation=1,revoke_started=14 WHERE id='lease'")
            version = db.execute("PRAGMA data_version").fetchone()
            ws_invoke(root, *change, "preview", code=1)
            ws_invoke(root, "--revision", "1", "project-expanded", "proj", "false", code=1)
            assert ws_invoke(root, "session-workspace", "first")["workspace"]["available"]
            assert db.execute("PRAGMA data_version").fetchone() == version
        assert db.execute("SELECT state FROM capability_leases WHERE id='lease'").fetchone() == ("revoking",)
        assert read(root, "projects.list") == original
    print("PASS pending, sealed, archived, approval and multi-page platform leases unchanged before writer startup")


def ws_stdin(base):
    root = workspace_ready(base)
    command = [cli, "--desktop-data", str(root), "--json", "--identity", "local", "--stdin",
               "--revision", "1", "project-set", "proj", "instructions", "preview"]
    # 错误身份不能等待输入，也不能把正文当作终端回答。
    with subprocess.Popen(command[:5]+["other"]+command[6:], cwd=base, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            assert child.wait(timeout=8) == 69
        finally:
            if child.poll() is None:
                child.terminate()
    reader, writer = os.pipe()
    try:
        os.write(writer, b"private-write\n")
        with subprocess.Popen(command, cwd=base, stdin=reader, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                deadline = time.monotonic()+10
                while select.select([reader], [], [], 0)[0]:
                    assert child.poll() is None and time.monotonic() < deadline
                    time.sleep(0.005)
                # 首行已消费，此刻程序必须等 EOF，其他进程应能取得两份写租约。
                assert child.poll() is None
                ws_invoke(root, "--revision", "1", "project-rename", "proj", "输入期间更名")
                os.write(writer, b"yes\n")
                os.close(writer)
                writer = -1
                out, err = child.communicate(timeout=8)
                assert child.returncode == 69 and json.loads(out)["status"] == "error" and b"private-write" not in out+err
            finally:
                if child.poll() is None:
                    child.terminate()
    finally:
        os.close(reader)
        if writer >= 0:
            os.close(writer)
    project, = read(root, "projects.list")
    assert project["name"] == "输入期间更名" and project["instructions"] == "private-instruction"
    print("PASS identity precedes stdin, writer remains available through EOF, changed revision rejected")


def ws_identities(base):
    root = workspace_ready(base, history=True)
    before = read(root, "projects.list")
    work = base / "second-work"
    work.mkdir()
    catalog = sdk.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="second", name="Second",
                                                                 kind="person", members=[]))))
        profile = next(row for row in rows if row["id"] == "second")
        folder = Path(profile["directory"])
        db = sdk.dc_open(os.fsencode(folder))
        assert db
        try:
            assert sdk.dc_bind_identity(db, b"second")
            data(sdk.dc_workspace_request(db, encode(dict(op="projects.create", id="proj", name="第二身份",
                                                         path=str(work), model="", policy="noTools", context=[],
                                                         instructions="private-instruction"))))
            assert sdk.dc_add_chat(db, b"origin", b"distinct", os.fsencode(work))
        finally:
            sdk.dc_close(db)
        data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="second", epoch=profile["epoch"]))))
    finally:
        sdk.dc_identity_close(catalog)
    def second(*args, code=0):
        return invoke(root, "--json", "--identity", "second", *args, code=code)
    ws_invoke(root, "session-delete-batch", "preview", code=69)
    assert second("session-delete-batch", "preview")["sessions"] == 1
    ws_invoke(root, "project-search", code=69)
    ws_invoke(root, "--revision", "1", "project-expanded", "proj", "false", code=69)
    assert second("project-show", "proj")["project"]["name"] == "第二身份"
    row, = second("session-search", "origin")["chats"]
    assert row["title"] == "distinct" and row["project"] == "proj"
    assert not second("session-search", "snowfalcon", "in", "messages")["hits"]
    assert second("--revision", "1", "project-expanded", "proj", "false")["identity"] == "second"
    assert read(folder, "projects.list")[0]["expanded"] is False
    for candidate in (root, root / "Chat Workspace", folder):
        second("session-bind", "origin", str(candidate), "preview", code=1)
    assert read(root, "projects.list") == before
    assert read(root, "chats.summary", id="origin")["title"] == "分叉原文"
    print("PASS two bound identities with matching IDs isolate indexed hits, projects, chat titles and writes")


if __name__ == "__main__":
    cases = {fn.__name__: fn for fn in (ws_views, ws_properties, ws_files, ws_bindings, ws_edit,
                                        ws_project_removal, ws_session_removal, ws_invalid, ws_concurrency,
                                        ws_pending, ws_stdin, ws_identities, ws_delete_batch)}
    for case in sys.argv[3:] or cases:
        with tempfile.TemporaryDirectory(prefix="cli-workspace-plus-") as tmp:
            cases[case](Path(tmp).resolve())
