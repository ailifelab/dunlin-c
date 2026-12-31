"""合成身份上的真实 CLI ↔ 桌面 SDK 正文归档。参数为 CLI 和 SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import stat
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import I, P, S, cli, data, encode, prepare, sdk, take
from desktop_fixture_sqlite import connect

for name, args, result in (
    ("dc_bind_identity", [P, S], I), ("dc_transcript_restore", [P, S, S, S], I),
    ("dc_transcript_preview", [S], P), ("dc_transcript_export", [P, S], P),
    ("dc_messages", [P, S], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result

EXPORT, PREVIEW, RESTORE = "transcript-export", "transcript-preview", "transcript-restore"
MARKDOWN = "transcript-export-markdown"
MIB = 1024 * 1024
VISIBLE = dict(title="备份 / chat", messages=[
    dict(role="user", content="private-body 🐦\n下一行\n"),
    dict(role="assistant", content="private-answer / 保留标点。\r\n"),
])
HIDDEN = (b"private-route", b"secret-reference", b"PRIVATE_KEY_NAME", b"PRIVATE_PROMPT",
          b"private-instruction", b"private-draft", b"private-bookmark", b"private-tool",
          b"private-system", b"private-reasoning", b"private-payload", b"private-reference")


def archive(store, chat):
    raw = sdk.dc_transcript_export(store, chat.encode())
    assert raw, chat
    try:
        return C.string_at(raw)
    finally:
        sdk.dc_free(raw)


@contextmanager
def owner(root):
    catalog = sdk.dc_identity_open(bytes(root))
    store = sdk.dc_open(bytes(root))
    assert store and catalog
    try:
        yield catalog, store
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


@contextmanager
def database(root):
    # 跨库 SQLite 仅通过辅助进程检查合成库，保留 C 写者直至查询结束。
    with owner(root), closing(connect(root / "conversations.sqlite")) as db:
        yield db


def command(root, args, identity="local"):
    flags = ["--identity", identity] if identity else []
    return [cli, "--desktop-data", str(root), "--json", *flags, *map(str, args)]


def result(args, rc, output, terminal, code):
    for marker in HIDDEN + (b"private-body", b"private-answer", b"private-file"):
        assert marker not in output, (args, marker)
        assert marker not in terminal, (args, marker)
    assert code == rc, (args, code, rc, output[:160], terminal[:220])
    assert output.count(b"\n") == 1 and output.endswith(b"\n"), (args, output[:160])
    row = json.loads(output)
    if code:
        assert set(row) == {"status", "text"} and row["status"] == "error", row
    return row


def run(root, *args, code=0, body=b"", identity="local"):
    p = subprocess.run(command(root, args, identity), cwd=root.parent, input=body,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
    return result(args, p.returncode, p.stdout, p.stderr, code)


def terminal(root, *args, code=0, answer=None, body=None, during=None, expected=None,
             limit_write=False, identity="local"):
    # 只在看到指定的本地备份提示后回应对应单词，绝不处理模型审批。
    action = args[0]
    assert action in (EXPORT, MARKDOWN, RESTORE)
    word = b"restore" if action == RESTORE else b"export"
    marker = b"Type " + word + b" to confirm [cancel] "
    options = ("--stdin", *args) if body is not None else args
    argv = command(root, options, identity)
    if limit_write:
        # 只有这个 CLI 子进程的普通文件写入上限为 1 MiB，保留系统默认超限信号行为。
        assert action in (EXPORT, MARKDOWN)
        argv = [sys.executable, "-IB", "-c",
                "import os,resource,signal,sys\n"
                "signal.signal(signal.SIGXFSZ,signal.SIG_DFL)\n"
                "resource.setrlimit(resource.RLIMIT_FSIZE,(1048576,1048576))\n"
                "os.execv(sys.argv[1],sys.argv[1:])", *argv]
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(argv, cwd=root.parent,
                              stdin=slave if body is None else subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=slave) as child:
            try:
                if body is not None:
                    child.stdin.write(body)
                    child.stdin.close()
                    child.stdin = None
                display = b""
                end = time.monotonic() + 30
                while marker not in display:
                    ready = select.select([master, child.stdout], [], [], max(0, end - time.monotonic()))[0]
                    assert master in ready, (args, child.poll(), display[:200], child.stdout.read(200) if ready else "")
                    display += os.read(master, 4096)
                assert ("Identity " + identity).encode() in display and str(args[1]).encode() in display
                if action == MARKDOWN:
                    assert b"Markdown (export only)" in display
                if body is None:
                    assert str(args[2]).encode() in display
                assert b"\x1b" not in display and b"\xe2\x80\xae" not in display
                if expected is not None:
                    assert hashlib.sha256(expected).hexdigest().encode() in display
                if during:
                    during()
                os.write(master, word + b"\n" if answer is None else answer)
                output = child.communicate(timeout=40)[0]
                return result(args, child.returncode, output, display, code)
            finally:
                if child.poll() is None:
                    child.kill()
    finally:
        os.close(slave)
        os.close(master)


def summary(raw, chat=None):
    doc = json.loads(raw)
    info = dict(identity="local", messages=len(doc["messages"]), bytes=len(raw),
                sha256=hashlib.sha256(raw).hexdigest())
    if chat:
        info["chat"] = chat
    else:
        info["title"] = doc["title"]
    return info


def seed(base):
    root, catalog, store, request, _ = prepare(base)
    try:
        assert sdk.dc_bind_identity(store, b"local")
        assert sdk.dc_transcript_restore(store, b"source", b"local", encode(VISIBLE))
        request("chats.update", id="source", field="project", value="proj")
        request("chats.update", id="source", field="draft", value="private-draft")
        request("permissions.set", chat="source", mode="agent")
        data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="备用",
                                                         kind="person", members=[]))))
        # 真实投影必须忽略系统、工具、内部参考、推理和附件请求中的隐含正文。
        messages = [
            dict(role="system", content="private-system"),
            dict(role="user", content="private-payload", _dunlin_display=VISIBLE["messages"][0]["content"]),
            dict(role="user", content="private-reference", _dunlin_reference={"source": "private-reference"}),
            dict(role="assistant", content=None, tool_calls=[dict(id="private-tool", type="function",
                 function=dict(name="write_file", arguments='{"path":"must-not-exist","text":"private-tool"}'))]),
            dict(role="tool", content="private-tool", tool_call_id="private-tool"),
            dict(VISIBLE["messages"][1], reasoning_content="private-reasoning"),
        ]
        with closing(connect(root / "conversations.sqlite")) as db, db:
            db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
            state = dict(version=1, active=False, rounds=1, messages=messages)
            db.execute("UPDATE chats SET state=? WHERE id='source'", (json.dumps(state),))
        raw = archive(store, "source")
        assert json.loads(raw) == VISIBLE and all(x not in raw for x in HIDDEN)
        return root, raw
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def roundtrip(root, raw):
    source = root.parent / "source.json"
    source.write_bytes(raw)
    backup = root.parent / "文本 backup.json"
    help_text = json.loads(subprocess.check_output([cli, "--json", "help"], cwd=root.parent))["help"]
    for name in (EXPORT, MARKDOWN, PREVIEW, RESTORE):
        assert name + " " in help_text, name
    with owner(root) as (_, store):
        plain = subprocess.check_output([cli, "--desktop-data", str(root), "--identity", "local",
                                         PREVIEW, str(source)], cwd=root.parent, timeout=15)
        assert plain.count(b"\n") == 1 and json.loads(plain) == summary(raw)
        assert run(root, PREVIEW, source) == summary(raw)
        assert run(root, "--stdin", PREVIEW, body=raw+b"\n") == summary(raw+b"\n")
        assert run(root, "--stdin", PREVIEW, body=raw.ljust(MIB)) == summary(raw.ljust(MIB))
        assert terminal(root, EXPORT, "source", backup, expected=raw) == summary(raw, "source")
        assert stat.S_IMODE(backup.stat().st_mode) == 0o600 and backup.stat().st_nlink == 1
        assert backup.read_bytes() == raw and archive(store, "source") == raw
        assert take(sdk.dc_transcript_preview(backup.read_bytes())) == dict(title=VISIBLE["title"], messages=2)
        assert sdk.dc_transcript_restore(store, b"gui-copy", b"local", backup.read_bytes())
        assert archive(store, "gui-copy") == raw
        terminal(root, RESTORE, "locked", backup, code=69)
    print("PASS SDK -> CLI locked preview/export -> SDK new chat, visible text only, 0600, writer busy 69")
    assert terminal(root, RESTORE, "from-file", source.name, expected=raw) == summary(raw, "from-file")
    assert terminal(root, RESTORE, "from-pipe", body=raw, expected=raw) == summary(raw, "from-pipe")
    with owner(root) as (_, store):
        for chat in ("source", "from-file", "from-pipe"):
            assert archive(store, chat) == raw
            permissions = data(sdk.dc_workspace_request(store, encode(dict(op="permissions.get", chat=chat))))
            assert permissions["mode"] == ("agent" if chat == "source" else "request")
        rows = take(sdk.dc_messages(store, b"from-file"))
        assert [dict(role=r["role"], content=r["content"]) for r in rows] == VISIBLE["messages"]
    with database(root) as db:
        for name in ("from-file", "from-pipe"):
            state, workspace = db.execute("SELECT state,workspace FROM chats WHERE id=?", (name,)).fetchone()
            assert json.loads(state) == dict(version=1, rounds=0, active=False, messages=VISIBLE["messages"])
            assert Path(workspace).resolve() == root / "Chat Workspace"
            assert not db.execute("SELECT * FROM run_records WHERE chat=?", (name,)).fetchone()
            assert not db.execute("SELECT * FROM chat_properties WHERE chat=? AND "
                                  "(length(project)>0 OR length(draft)>0 OR active=1)", (name,)).fetchone()
            assert db.execute("SELECT seq,text FROM index_jobs WHERE chat=? ORDER BY seq", (name,)).fetchall() == [
                (i, msg["content"]) for i, msg in enumerate(VISIBLE["messages"])]
        assert not db.execute("SELECT id FROM chats WHERE id='locked'").fetchone()
    assert not list(root.parent.rglob("must-not-exist"))
    print("PASS SDK -> CLI file and piped restore -> cold SDK and independent SQL, inactive ordinary chats, no replay")


def snapshot(root):
    with database(root) as db:
        return [db.execute("SELECT * FROM " + table + " ORDER BY rowid").fetchall()
                for table in ("chats", "chat_properties", "chat_workspace_bindings", "index_jobs",
                              "chat_permission_modes", "run_records")]


def markdown_export(root, raw):
    target = root.parent / "只读 副本.md"
    args = (MARKDOWN, "source", target)
    before = snapshot(root)
    run(root, *args, body=b"export\n", code=64)
    run(root, "--stdin", *args, code=64)
    run(root, "--revision", "0", *args, code=64)
    run(root, *args, identity="other", code=69)
    # 输入和提示分别连接不同的伪终端，即使都是终端也必须拒绝。
    a, b = pty.openpty()
    c, d = pty.openpty()
    try:
        proc = subprocess.run(command(root, args), cwd=root.parent, stdin=b, stderr=d,
                              stdout=subprocess.PIPE, timeout=10)
        result(args, proc.returncode, proc.stdout, b"", 64)
    finally:
        for fd in (a, b, c, d):
            os.close(fd)
    terminal(root, *args, answer=b"yes\n", code=1)
    assert not target.exists()
    # 固定 GUI 的空行和末尾换行，原文已有的 LF、CRLF 均不得折叠。
    expected = ("# 备份 / chat\n\n## 用户\n\nprivate-body 🐦\n下一行\n\n\n"
                "## 助手\n\nprivate-answer / 保留标点。\r\n\n").encode()
    with owner(root) as (_, store):
        receipt = terminal(root, *args, expected=expected)
        assert receipt == dict(identity="local", chat="source", messages=2, bytes=len(expected),
                               sha256=hashlib.sha256(expected).hexdigest())
        assert archive(store, "source") == raw
    run(root, *args, code=1)
    run(root, PREVIEW, target, code=1)
    run(root, RESTORE, "no-markdown", target, code=1)
    assert target.read_bytes() == expected and target.stat().st_nlink == 1
    assert stat.S_IMODE(target.stat().st_mode) == 0o600 and snapshot(root) == before
    print("PASS Markdown GUI bytes, digest, private file, split terminals, cancellation, JSON-only restore")


def rejected(root, raw):
    before = snapshot(root)
    source, output = root.parent / "source.json", root.parent / "private-file"
    for args in ((PREVIEW,), (EXPORT, "source"), (RESTORE, "copy"), (RESTORE, "", source),
                 (PREVIEW, source, "extra"), (EXPORT, "wrong/id", output), (RESTORE, "a"*65, source),
                 ("transcript-raw", "{}"), ("--stdin", EXPORT, "source", output), ("--stdin", PREVIEW, source),
                 ("--stdin", RESTORE, "copy", source), ("--revision", "0", PREVIEW, source),
                 ("--revision", "1", EXPORT, "source", output), ("--revision", "1", RESTORE, "copy", source),
                 ("--permissions", "agent", PREVIEW, source), ("--config", "other", PREVIEW, source)):
        run(root, *args, code=64)
    for args in ((EXPORT, "source", output), (PREVIEW, source), (RESTORE, "copy", source)):
        run(root, *args, code=64, identity=None)
        run(root, *args, code=69, identity="other")
    run(root, EXPORT, "absent", output, code=1)
    run(root, RESTORE, "source", source, code=1)
    run(root, EXPORT, "source", output, body=b"export\n", code=64)
    run(root, RESTORE, "copy", source, body=b"restore\n", code=64)
    run(root, "--stdin", RESTORE, "copy", body=raw, code=64)
    for answer in (b"\n", b"yes\n", b"restore \n", b"restore\x00\n"):
        terminal(root, RESTORE, "declined", source, code=1, answer=answer)
    cancelled = root.parent / "cancelled-backup.json"
    terminal(root, EXPORT, "source", cancelled, code=1, answer=b"cancel\n")
    assert not cancelled.exists()
    assert not output.exists() and snapshot(root) == before
    print("PASS strict syntax, absent/wrong principal, duplicate chat, non-terminal, blank and malformed confirmations")

    bad = root.parent / "private-file"
    for value in (b"", b"\xff", raw + b"\0", raw + b"\nrestore\n", b'{"title":"a","title":"b","messages":[]}',
                  encode(dict(VISIBLE, active=True)), encode(dict(title="x"*257, messages=[])),
                  encode(dict(title="t", messages=[dict(role="user", content="x"*(MIB+1))])),
                  encode(dict(title="t", messages=[dict(role="user", content="")]*16385)),
                  encode(dict(title="t", messages=[dict(role="user", content="a\0b")])),
                  encode(dict(title="t", messages=[dict(role="assistant", content="", tool_calls=[])])),
                  *(encode(dict(title="t", messages=[dict(role=role, content="private-tool")]))
                    for role in ("tool", "system", "developer", "reference"))):
        bad.write_bytes(value)
        run(root, PREVIEW, bad, code=1)
        run(root, RESTORE, "bad", bad, code=1)
    for value in (raw+b"\0", b"\xff", b"", b" "*(MIB+1), raw.ljust(MIB+1)):
        run(root, "--stdin", PREVIEW, body=value, code=64)
    run(root, "--stdin", RESTORE, "bad", body=raw+b"\nrestore\n", code=1)
    bad.unlink()
    for file in (root.parent, bad, source):
        run(root, EXPORT, "source", file, code=1 if file != bad else 64)
    assert source.read_bytes() == raw and not bad.exists() and snapshot(root) == before
    print("PASS malformed JSON, duplicate keys, hidden roles, extra fields, invalid UTF-8, NUL, size/count limits")


def conflicts(root, raw):
    base = root.parent
    source = base / "source.json"
    target = base / "race.json"
    before = snapshot(root)

    def compete():
        assert not target.exists()
        target.write_bytes(b"other writer")

    terminal(root, EXPORT, "source", target, during=compete, code=1)
    assert target.read_bytes() == b"other writer"
    target = base / "race.md"
    terminal(root, MARKDOWN, "source", target, during=compete, code=1)
    assert target.read_bytes() == b"other writer"
    link = base / "link"
    link.symlink_to(source)
    parent = base / "dir-link"
    parent.symlink_to(base, target_is_directory=True)
    pipe = base / "pipe"
    os.mkfifo(str(pipe))
    for item in (pipe, link, parent / source.name, base):
        run(root, PREVIEW, item, code=1)
        run(root, RESTORE, "unsafe", item, code=1)
        run(root, EXPORT, "source", item, code=1)
    dangling = base / "dangling"
    dangling.symlink_to(base / "absent")
    run(root, EXPORT, "source", dangling, code=1)
    run(root, EXPORT, "source", parent / "absent", code=1)
    run(root, MARKDOWN, "source", parent / "absent", code=1)
    run(root, MARKDOWN, "source", dangling, code=1)
    assert not (base / "absent").exists() and source.read_bytes() == raw
    folder = base / "chosen"
    folder.mkdir()

    def move_parent():
        folder.rename(base / "moved")
        folder.mkdir()

    terminal(root, EXPORT, "source", folder / "out.json", code=1, during=move_parent)
    assert not list(folder.iterdir()) and not list((base / "moved").iterdir())
    assert not list(base.rglob(".dunlin-transcript-*")) and before == snapshot(root)
    print("PASS no clobber even on target creation during review, symlink, directory swap and FIFO refusal")

    def switch_twice():
        # 提示出现后仍能独占两把锁，换出再切回也必须使本轮预览过期。
        with owner(root) as (catalog, _):
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="list"))))
            for name in ("other", "local"):
                epoch = next(row["epoch"] for row in rows if row["selected"])
                rows = data(sdk.dc_identity_request(catalog, encode(dict(op="select", id=name, epoch=epoch))))

    terminal(root, EXPORT, "source", base / "stale", during=switch_twice, code=69)
    terminal(root, MARKDOWN, "source", base / "stale.md", during=switch_twice, code=69)
    assert not (base / "stale.md").exists()
    terminal(root, RESTORE, "stale", source, during=switch_twice, code=69)
    assert not (base / "stale").exists() and before == snapshot(root)

    # 用超过管道容量的输入确保子进程已经核对过身份，并在 EOF 前切换两次。
    opts = ("--stdin", PREVIEW)
    for principal in ("other", "local"):
        with subprocess.Popen(command(root, opts, principal), cwd=base, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                if principal == "other":
                    child.wait(timeout=12)
                else:
                    child.stdin.write(raw.ljust(MIB))
                    child.stdin.flush()
                    switch_twice()
                out, err = child.communicate(timeout=15)
                result(opts, child.returncode, out, err, 69)
            finally:
                if child.poll() is None:
                    child.kill()
    print("PASS identity checked before pipe read, no writer held until EOF, stale preview suppressed")

    def occupy():
        with owner(root) as (_, store):
            assert sdk.dc_add_chat(store, b"raced", b"winning", b"")

    terminal(root, RESTORE, "raced", source, during=occupy, code=1)
    with owner(root) as (_, store):
        assert json.loads(archive(store, "raced")) == dict(title="winning", messages=[])
    print("PASS no writer held during review, identity epoch invalidation and competing chat retention")

    reviewed = encode(dict(VISIBLE, title="review\n\x1b[1m\u202e"))
    replace = base / "review.json"
    replace.write_bytes(reviewed)
    assert terminal(root, RESTORE, "reviewed", replace, expected=reviewed,
                    during=lambda: replace.write_bytes(raw)) == summary(reviewed, "reviewed")
    with owner(root) as (_, store):
        assert json.loads(archive(store, "reviewed")) == json.loads(reviewed)
    with database(root) as db, db:
        db.execute("CREATE TRIGGER transcript_fault BEFORE INSERT ON index_jobs WHEN NEW.chat='fault' "
                   "AND NEW.seq=1 BEGIN SELECT RAISE(ABORT,'private-tool'); END")
    before = snapshot(root)
    terminal(root, RESTORE, "fault", source, code=1)
    assert before == snapshot(root)
    print("PASS reviewed bytes frozen, terminal controls escaped, second index row failure rolls back all rows")


def bounds(root):
    base = root.parent
    source = base / "large.json"
    target = base / "large-copy.json"
    # 合法斜杠不必转义，重编码扩大归档将使恰好 8 MiB 的备份无法再导入。
    doc = dict(title="边界", messages=[dict(role="assistant" if i % 2 else "user", content="/"*MIB)
                                    for i in range(8)])

    def compact():
        return json.dumps(doc, ensure_ascii=False, separators=(",", ":")).encode()

    doc["messages"][-1]["content"] = "/"*(9*MIB - len(compact()))
    raw = compact()
    assert len(raw) == 8*MIB
    source.write_bytes(raw + b"\n")
    run(root, PREVIEW, source, code=1)
    run(root, RESTORE, "maximum", source, code=1)
    source.write_bytes(raw)
    assert run(root, PREVIEW, source) == summary(raw)
    assert terminal(root, RESTORE, "maximum", source, expected=raw) == summary(raw, "maximum")
    assert terminal(root, EXPORT, "maximum", target, expected=raw) == summary(raw, "maximum")
    assert target.read_bytes() == raw
    assert take(sdk.dc_transcript_preview(raw)) == dict(title=doc["title"], messages=8)
    with owner(root) as (_, store):
        assert sdk.dc_transcript_restore(store, b"maximum-copy", b"local", target.read_bytes())
        assert archive(store, "maximum-copy") == raw
    print("PASS 8388609 rejected, exactly 8388608 bytes CLI -> CLI -> SDK byte-exact, including 1 MiB rows")
    limited = base / "short.json"
    terminal(root, EXPORT, "maximum", limited, code=1, limit_write=True)
    terminal(root, MARKDOWN, "maximum", base / "short.md", code=1, limit_write=True)
    assert not (base / "short.md").exists()
    assert not limited.exists() and not list(base.glob(".dunlin-transcript-*"))
    print("PASS file size limit leaves no target or staging file")


def protected(root, raw):
    empty = root.parent / "catalog-only"
    empty.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(bytes(empty))
    assert catalog
    sdk.dc_identity_close(catalog)
    run(empty, "--stdin", PREVIEW, body=raw, code=69)
    run(empty, RESTORE, "fresh", root.parent / "source.json", code=69)
    assert not (empty / "conversations.sqlite").exists()
    other = root / "Identities" / "other"
    with owner(other) as (_, store):
        assert sdk.dc_bind_identity(store, b"other")
    for args in ((PREVIEW, root.parent / "source.json"), (RESTORE, "wrong", root.parent / "source.json"),
                 (EXPORT, "source", root.parent / "no-export")):
        run(other, *args, code=69)
    print("PASS catalog and persisted desktop owner mismatch rejected")
    alias = other / "visible.json"
    alias.write_bytes(raw)
    run(root, PREVIEW, alias, code=1)
    run(root, PREVIEW, alias.relative_to(root.parent), code=1)
    run(root, RESTORE, "foreign", alias, code=1)
    linked = root.parent / "other-owner.json"
    os.link(str(alias), str(linked))
    run(root, PREVIEW, linked, code=1)
    run(root, RESTORE, "foreign", linked, code=1)
    run(root, EXPORT, "source", root / "guest.locked", code=1)
    assert not (root / "guest.locked").exists()
    run(root, EXPORT, "source", other / "foreign.json", code=1)
    run(root, MARKDOWN, "source", other / "foreign.md", code=1)
    assert not (other / "foreign.md").exists()
    assert not (other / "foreign.json").exists()
    print("PASS desktop data and other identity folders excluded from file selection")

    with owner(root) as (catalog, store):
        current = data(sdk.dc_identity_request(catalog, encode(dict(op="list"))))
        epoch = next(row["epoch"] for row in current if row["selected"])
        data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=epoch))))
        assert archive(store, "source") == raw
    doc = encode(dict(title="另一个身份", messages=[]))
    run(root, PREVIEW, root.parent / "source.json", code=69)
    receipt = terminal(root, RESTORE, "source", body=doc, expected=doc, identity="other")
    assert receipt == dict(summary(doc, "source"), identity="other")
    with owner(other) as (_, store):
        own = archive(store, "source")
        assert json.loads(own) == json.loads(doc)
    exported = root.parent / "other.json"
    terminal(root, EXPORT, "source", exported, expected=own, identity="other")
    assert exported.read_bytes() == own
    empty_md = root.parent / "empty.md"
    terminal(root, MARKDOWN, "source", empty_md, identity="other", expected="# 另一个身份\n".encode())
    assert empty_md.read_bytes() == "# 另一个身份\n".encode()
    with owner(root) as (_, store):
        assert archive(store, "source") == raw
    print("PASS same chat ID across two identities, selected owner only, empty transcript")


def main():
    with tempfile.TemporaryDirectory(prefix="cli-transcript-") as folder:
        base = Path(folder).resolve()
        for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
                    "XDG_CACHE_HOME", "TMPDIR"):
            os.environ[key] = str(base)
        root, raw = seed(base)
        markdown_export(root, raw)
        roundtrip(root, raw)
        rejected(root, raw)
        conflicts(root, raw)
        bounds(root)
        protected(root, raw)


if __name__ == "__main__":
    main()
