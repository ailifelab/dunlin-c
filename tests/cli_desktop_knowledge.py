"""用独立 C 身份与存储读回 Command 知识操作。第二个参数为测试 SDK。"""
from contextlib import closing, contextmanager
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_fixture_sqlite import connect as fixture_connect

cli, library = (str(Path(p).resolve()) for p in sys.argv[1:3])
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P), ("dc_close", [P], None),
    ("dc_bind_identity", [P, S], I), ("dc_identity_knowledge_call", [P, S, S], P),
    ("dc_knowledge_vector_call", [P, S], P), ("dc_workspace_request", [P, S], P),
    ("dc_read_identity_knowledge", [S, S, S], P),
    ("dc_delete_chat_preserving_memories", [P, S, I], I),
    ("dc_add_chat", [P, S, S, S], I), ("dc_free", [P], None),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        reply = json.loads(C.string_at(raw))
        assert reply["ok"], reply.get("error")
        return reply["data"]
    finally:
        sdk.dc_free(raw)


def request(fn, handle, op, **fields):
    body = json.dumps(dict(op=op, **fields), ensure_ascii=False).encode()
    if fn is sdk.dc_identity_knowledge_call:
        return take(fn(handle, b"local", body))
    return take(fn(handle, body))


@contextmanager
def catalog(root):
    handle = sdk.dc_identity_open(os.fsencode(root))
    assert handle
    try:
        yield handle
    finally:
        sdk.dc_identity_close(handle)


@contextmanager
def store(root):
    handle = sdk.dc_open(os.fsencode(root))
    assert handle
    try:
        yield handle
    finally:
        sdk.dc_close(handle)


def seed(base, principal=b"local"):
    root, work = base / "data", base / "PRIVATE_WORK"
    root.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    with catalog(root) as identities, store(root) as db:
        selected, = [x for x in request(sdk.dc_identity_request, identities, "list") if x["selected"]]
        assert selected["id"] == "local" and Path(selected["directory"]) == root
        if principal:
            assert sdk.dc_bind_identity(db, principal)
        request(sdk.dc_workspace_request, db, "projects.create", id="proj", name="项目", path=str(work),
                model="", policy="noTools", context=[], instructions="PRIVATE_INSTRUCTIONS", bookmark="PRIVATE_BOOKMARK")
        assert sdk.dc_add_chat(db, b"chat", b"PRIVATE_CHAT", os.fsencode(work))
    return root


def command(root, args, identity):
    return [cli, "--json", "--desktop-data", str(root)] + (
        ["--identity", identity] if identity is not None else []) + list(args)


def check(raw, err, actual, code, reveal=False):
    for secret in (b"PRIVATE_WORK", b"PRIVATE_INSTRUCTIONS", b"PRIVATE_BOOKMARK", b"PRIVATE_CHAT",
                   b"PRIVATE_QUOTE", b"PRIVATE_FIELD", b"credentialID", b"PRIVATE_CREDENTIAL",
                   b"sourceQuote", b"queryBinding", b"ticket", b"PRIVATE_QUERY", b"private.sqlite"):
        assert secret not in raw + err, secret
    if not reveal:
        assert b"PRIVATE_TEXT" not in raw + err
    assert actual == code, (actual, code, raw[:250], err[:250])
    assert raw.endswith(b"\n") and raw.count(b"\n") == 1, raw[:250]
    result = json.loads(raw)
    if code:
        assert set(result) == {"status", "text"} and result["status"] == "error" and result["text"], result
    else:
        assert result["identity"] in ("local", "other")
    return result


def invoke(root, *args, body=b"", code=0, identity="local"):
    proc = subprocess.run(command(root, args, identity), input=body, cwd=root.parent, timeout=20,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert not proc.stderr, proc.stderr[:300]
    return check(proc.stdout, proc.stderr, proc.returncode, code)


def terminal(root, *args, response=b"yes\n", code=0, during=None, edit=None, contains=(), reveal=False):
    # 此伪终端只用于下列显式的资料管理命令，绝不进入模型工具审批、任务或聊天入口。
    assert any(str(arg).startswith("knowledge-") for arg in args)
    master, slave = pty.openpty()
    proc = subprocess.Popen(command(root, args, "local"), cwd=root.parent,
                            stdin=slave, stderr=slave, stdout=subprocess.PIPE)
    os.close(slave)
    try:
        prompt = b""
        deadline = time.monotonic() + 15
        while b"[y/N]" not in prompt:
            assert time.monotonic() < deadline and proc.poll() is None, (args[0], prompt[:300], proc.poll())
            if select.select([master], [], [], .1)[0]:
                try:
                    prompt += os.read(master, 4096)
                except OSError:
                    raise AssertionError((args[0], prompt[:300], proc.stdout.read(300)))
                if edit and b"replacement text" in prompt:
                    os.write(master, edit + b"\n")
                    edit = None
        assert b"Identity local" in prompt and all(x in prompt for x in contains), prompt[:350]
        if during:
            during()
        os.write(master, response)
        out, _ = proc.communicate(timeout=20)
        return check(out, prompt, proc.returncode, code, reveal)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=10)
        os.close(master)


def invalid(root):
    invoke(root, "knowledge-list", identity=None, code=64)
    invoke(root, "knowledge-collections", identity="other", code=69)
    for args in [
        ("knowledge-add", "PRIVATE_QUERY"), ("knowledge-list", "project:../bad"),
        ("knowledge-list", "all", "-1"), ("knowledge-list", "global", "0", "0"),
        ("knowledge-list", "global", "0", "101"), ("knowledge-import", "d", "label", "global"),
        ("--stdin", "knowledge-import", "d", "/PRIVATE_WORK/private.sqlite", "global"),
        ("--stdin", "knowledge-import", "d", "name", "chat:chat"),
        ("--stdin", "knowledge-import", "d", "name\n\x1b", "global"),
        ("--stdin", "knowledge-list"), ("--revision", "1", "knowledge-list"),
        ("--revision", "0", "knowledge-reindex", "d"), ("knowledge-reindex", "d"),
        ("knowledge-search", "global", "PRIVATE_QUERY", "bad-cursor"),
        ("knowledge-search", "all", "PRIVATE_QUERY"), ("knowledge-search", "global", "x" * 4097),
        ("--stdin", "knowledge-search-local", "global"), ("--revision", "1", "knowledge-index-status"),
        ("knowledge-index-status", "raw"), ("knowledge-index-enable", "https://example.invalid", "v", "8", "2", "ipv4", "anonymous"),
        ("--stdin", "knowledge-memory-add", "m", "local", "confirmed", "global"),
        ("--stdin", "knowledge-memory-from", "m", "local", "fact", "global", "chat", "-1", "0" * 64),
        ("--stdin", "knowledge-memory-add", "m", "local", "fact", "global", "9223372036854775808"),
        ("--stdin", "knowledge-memory-add", "m", "local", "fact", "global", "0", "PRIVATE_QUERY"),
        ("--revision", "1", "knowledge-memory-set", "m", "approved"),
        ("--permissions", "request", "knowledge-list"), ("--approval-default", "yes", "knowledge-list"),
    ]:
        invoke(root, *args, body=b"PRIVATE_TEXT", code=64)
    for body in (b"", b"    \t\n", b"a\0b", b"\xff", b"x" * 262145):
        invoke(root, "--stdin", "knowledge-import", "bad", "Notes", "global", body=body, code=64)
    invoke(root, "--stdin", "knowledge-import", "bad", "Notes", "project:absent", body=b"PRIVATE_TEXT", code=1)
    assert not invoke(root, "knowledge-list")["rows"]
    print("PASS required current identity, typed commands, stdin, scope, revision, UTF-8 and input limits")


def documents(root):
    assert invoke(root, "knowledge-collections")["collections"] == [
        dict(scope="global", scopeID=""), dict(scope="project", scopeID="proj", name="项目")]
    source = root.parent / "PRIVATE_WORK" / "private.sqlite"
    body = ("  PRIVATE_TEXT 中文海港信标\r\n" + "中" * 1200 + "结尾\n").encode()
    source.write_bytes(body)
    hashed = hashlib.sha256(body).hexdigest()
    args = ("--stdin", "knowledge-import", "manual", "航海指南", "global")
    with source.open("rb") as stream:
        proc = subprocess.run(command(root, args, "local"), stdin=stream, cwd=root.parent,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=12)
    doc = check(proc.stdout, proc.stderr, proc.returncode, 0)
    assert doc == dict(identity="local", id="manual", kind="document", name="航海指南", revision=1,
                       scope="global", scopeID="", sourceHash=hashed, bytes=len(body))
    assert invoke(root, "knowledge-get", "manual") == doc
    invoke(root, *args, body=b"replacement", code=69)
    with store(root) as db:
        raw = request(sdk.dc_identity_knowledge_call, db, "graph.get", id="manual")
        assert raw["body"]["text"].encode() == body and raw["sourceHash"] == hashed
    query = ("knowledge-search", "global", "海港")
    hits = invoke(root, *query)
    assert hits["retrieval"] == "lexical" and hits["rows"] and hits["related"]
    assert invoke(root, "--stdin", "knowledge-search", "global", body="海港".encode()) == hits
    hit = hits["rows"][0]
    assert hit["sourceHash"] == hashed and hit["id"] == "manual:chunk:0" and hit["revision"] == 1
    assert hits["related"][0]["relatedTo"] == hit["id"]
    rev = ("--revision", "1")
    ref = (*rev, "knowledge-source", hit["id"], hashed)
    verified = invoke(root, *ref, "global")
    assert verified == dict(hit["sourceLocation"], id=hit["id"], identity="local", revision=1, sourceHash=hashed)
    assert verified["startByte"] == 0 and hit["bytes"] == verified["endByte"] <= 2048
    invoke(root, *ref, "global", "text", body=b"yes\n", code=64)
    excerpt = terminal(root, *ref, "global", "text", reveal=True)
    assert excerpt["text"].encode() == body[verified["startByte"]:verified["endByte"]]
    invoke(root, *rev, "knowledge-source", hit["id"], "0" * 64, "global", code=1)
    invoke(root, *rev, "knowledge-read", "manual", body=b"yes\n", code=64)
    terminal(root, *rev, "knowledge-read", "manual", response=b"\n", code=1)
    assert terminal(root, *rev, "knowledge-read", "manual", reveal=True)["text"].encode() == body
    invoke(root, "knowledge-get", hit["id"], code=1)
    terminal(root, *rev, "knowledge-remove", hit["id"], code=1)
    terminal(root, *rev, "knowledge-memory-remove", "manual", code=1)
    assert invoke(root, *query) == hits
    # 故意破坏此夹具的词项索引，须从原分片修复，不能只检查返回值。
    with closing(fixture_connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("DELETE FROM knowledge_fts WHERE node=?", (hit["id"],))
    # 辅助 Python SQLite 作为最后写者退出可能删除 WAL 和共享索引。
    # 原生宿主重开后独立验证缺失，保留 CLI 的故障和修复两端断言。
    with store(root) as db:
        assert not request(sdk.dc_identity_knowledge_call, db, "knowledge.search.page",
                           scope="global", scopeID="", kind="chunk", query="海港")["rows"]
    assert not invoke(root, *query)["rows"]
    assert invoke(root, *rev, "knowledge-reindex", "manual") == doc and invoke(root, *query) == hits
    change = (*rev, "knowledge-move", "manual", "project:proj")
    terminal(root, *change, response=b"no\n", code=1)
    assert invoke(root, "knowledge-get", "manual") == doc
    moved = terminal(root, *change, contains=(b"manual", b"proj", b"revision=1"))
    assert moved == dict(doc, scope="project", scopeID="proj", revision=2)
    assert not invoke(root, *query)["rows"] and not invoke(root, "knowledge-list", "global")["rows"]
    assert invoke(root, "knowledge-list", "project:proj")["rows"][0]["revision"] == 2
    assert invoke(root, "knowledge-search", "project:proj", "海港")["rows"][0]["revision"] == 2
    invoke(root, *ref, "global", code=1)
    invoke(root, *rev, "knowledge-reindex", "manual", code=69)
    terminal(root, *change, code=69)
    terminal(root, *rev, "knowledge-remove", "manual", code=69)
    current = ("--revision", "2", "knowledge-remove", "manual")
    invoke(root, *current, body=b"yes\n", code=64)
    terminal(root, *current, response=b"no\n", code=1)
    assert invoke(root, "knowledge-get", "manual") == moved
    assert terminal(root, *current)["removed"]
    assert not invoke(root, "knowledge-list")["rows"] and source.read_bytes() == body
    assert not invoke(root, "knowledge-search", "project:proj", "海港")["rows"]
    invoke(root, "knowledge-get", "manual", code=1)
    print("PASS file bytes, SDK reopen, metadata projection, verified chunks, repair, CAS, move, removal and TTY refusal")


def paging(root):
    payload = ("航" * 87380 + "full").encode()
    assert len(payload) == 262144
    saved = invoke(root, "--stdin", "knowledge-import", "max", "Maximum", "global", body=payload)
    assert saved["bytes"] == 262144 and saved["sourceHash"] == hashlib.sha256(payload).hexdigest()
    with store(root) as db:
        for i in range(23):
            request(sdk.dc_identity_knowledge_call, db, "knowledge.add", id="doc" + str(i), scope="global",
                    scopeID="", name="Doc " + str(i), text="lighthouse PRIVATE_TEXT")
    first = invoke(root, "knowledge-list", "all", "0", "3")
    assert first["hasMore"] and [r["id"] for r in first["rows"]] == ["max", "doc0", "doc1"]
    rest = invoke(root, "knowledge-list", "all", str(first["next"]), "100")
    assert not rest["hasMore"] and [r["id"] for r in rest["rows"]] == ["doc" + str(i) for i in range(2, 23)]
    query = ("knowledge-search", "global", "lighthouse")
    page = invoke(root, *query)
    assert len(page["rows"]) == 20 and not page["related"]
    tail = invoke(root, *query, page["next"])
    assert [row["id"] for row in tail["rows"]] == ["doc2:chunk:0", "doc1:chunk:0", "doc0:chunk:0"]
    assert "next" not in tail
    assert tail == invoke(root, "--stdin", "knowledge-search", "global", page["next"], body=b"lighthouse")
    invoke(root, "knowledge-search", "project:proj", "lighthouse", page["next"], code=1)
    invoke(root, "knowledge-search", "global", "PRIVATE_QUERY", page["next"], code=1)
    invoke(root, "--revision", "1", "knowledge-reindex", "doc0")
    invoke(root, *query, page["next"], code=1)
    assert invoke(root, *query)["next"] != page["next"]
    print("PASS 256 KiB exact bound, document paging, lexical 20+3, identity/scope/query and stale cursor checks")


def memories(root):
    add = ("knowledge-memory-subject-add", "reader", "person", "Reader")
    invoke(root, *add, code=64, body=b"yes\n")
    terminal(root, *add, response=b"n\n", code=1)
    assert terminal(root, *add)["name"] == "Reader"
    terminal(root, *add[:-1], "Other", code=69)
    assert dict(id="reader", name="Reader", kind="person") in invoke(root, "knowledge-memory-subjects")["subjects"]
    manual = ("--stdin", "knowledge-memory-add", "m", "reader", "preference", "project:proj")
    invoke(root, *manual, body=b"x" * 4097, code=64)
    text = b"PRIVATE_TEXT preference signal" + b" " * (4096 - len(b"PRIVATE_TEXT preference signal"))
    candidate = invoke(root, *manual, body=text)
    assert candidate["bytes"] == 4096 and candidate["status"] == "proposed" and candidate["independent"]
    assert candidate["subject"] == "reader" and candidate["assertionKind"] == "preference"
    assert invoke(root, "knowledge-memory-get", "m") == candidate
    assert invoke(root, "knowledge-memory-list", "project:proj")["rows"] == [
        {key: value for key, value in candidate.items() if key != "identity"}]
    invoke(root, "knowledge-get", "m", code=1)
    rev = ("--revision", "1")
    query = ("knowledge-memory-search", "project:proj", "signal")
    assert not invoke(root, *query)["rows"]
    terminal(root, *rev, "knowledge-remove", "m", code=1)
    consent = (*rev, "knowledge-memory-set", "m", "confirmed")
    invoke(root, *consent, body=b"yes\n", code=64)
    terminal(root, *consent, response=b"\n", code=1)
    assert not invoke(root, *query)["rows"]
    assert terminal(root, *consent, contains=(b"confirmed", b"revision=1"))["revision"] == 2
    assert invoke(root, *query)["rows"][0]["status"] == "confirmed"
    assert not invoke(root, "knowledge-memory-search", "global", "signal")["rows"]
    terminal(root, *consent, code=69)
    terminal(root, *rev, "knowledge-memory-read", "m", code=69)
    edit = ("--revision", "2", "knowledge-memory-edit", "m")
    terminal(root, *edit, edit=b"corrected signal", response=b"no\n", code=1)
    assert terminal(root, "--revision", "2", "knowledge-memory-read", "m", reveal=True)["text"].encode() == text
    changed = terminal(root, *edit, edit=b"revised lighthouse")
    assert changed["status"] == "confirmed" and changed["revision"] == 3 and not invoke(root, *query)["rows"]
    assert invoke(root, "knowledge-memory-search", "project:proj", "lighthouse")["rows"][0]["id"] == "m"
    assert terminal(root, "--revision", "3", "knowledge-memory-set", "m", "proposed")["revision"] == 4
    assert not invoke(root, "knowledge-memory-search", "project:proj", "lighthouse")["rows"]
    assert terminal(root, "--revision", "4", "knowledge-memory-set", "m", "rejected")["status"] == "rejected"
    assert terminal(root, "--revision", "5", "knowledge-memory-remove", "m")["removed"]
    assert not invoke(root, "knowledge-memory-list")["rows"]
    # 把合成来源消息写在私有夹具里。来源和候选不同，机器输出不能混入出处原文。
    quote = "PRIVATE_QUOTE synthetic assistant message"
    state = dict(active=False, messages=[dict(role="assistant", content=quote)])
    with closing(fixture_connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(state),))
    with store(root) as db:
        assert request(sdk.dc_identity_knowledge_call, db, "memory.source.policy", chat="chat")["enabled"]
    source = ("--stdin", "knowledge-memory-from", "linked", "local", "fact", "chat:chat", "chat", "0")
    digest = hashlib.sha256(quote.encode()).hexdigest()
    body = b"PRIVATE_TEXT assistantcandidate"
    invoke(root, *source, "0" * 64, body=body, code=1)
    saved = invoke(root, *source, digest, body=body)
    assert not saved["independent"] and saved["sourceHash"] == digest and not saved["userSource"]
    assert saved["sourceChat"] == "chat" and saved["sourceSequence"] == 0
    evidence = invoke(root, *rev, "knowledge-memory-evidence", "linked")
    assert evidence["linked"] and evidence["hasQuote"] and not evidence["userSource"]
    assert evidence["sourceHash"] == digest and "text" not in evidence
    terminal(root, *rev, "knowledge-memory-set", "linked", "confirmed")
    search = ("knowledge-memory-search", "chat:chat", "assistantcandidate")
    assert invoke(root, *search)["rows"][0]["id"] == "linked"
    policy = ("knowledge-memory-source", "chat")
    assert invoke(root, *policy)["enabled"]
    assert not terminal(root, *policy, "pause")["enabled"]
    assert not invoke(root, *policy)["enabled"] and not invoke(root, *search)["rows"]
    invoke(root, *source[:2], "other", *source[3:], digest, body=body, code=1)
    assert terminal(root, *policy, "resume")["enabled"]
    assert invoke(root, *search)["rows"][0]["id"] == "linked"
    invoke(root, "--stdin", "knowledge-memory-add", "old", "local", "fact", "global", "1", body=b"obsolete")
    terminal(root, *rev, "knowledge-memory-set", "old", "confirmed")
    assert not invoke(root, "knowledge-memory-search", "global", "obsolete")["rows"]
    print("PASS subjects, proposed/confirmed/paused/rejected, correction, source hash and speaker, pause, expiry and removal")


def evidence(root):
    query = ("--revision", "1", "knowledge-memory-evidence")
    invoke(root, "--stdin", "knowledge-memory-add", "own", "local", "fact", "global", body=b"PRIVATE_TEXT")
    own = invoke(root, *query, "own")
    assert not own["linked"] and not own["hasQuote"] and "text" not in own
    terminal(root, *query, "own", "text", code=1)
    invoke(root, "--stdin", "knowledge-import", "doc", "Book", "global", body=b"PRIVATE_TEXT")
    invoke(root, *query, "doc", code=1)
    invoke(root, "knowledge-memory-evidence", "own", code=64)
    invoke(root, *query, "own", "raw", code=64)
    original = "PRIVATE_TEXT 海港信标".ljust(8192 - 8, "x")
    assert len(original.encode()) == 8192
    sources = [original, original + "x"]
    state = dict(active=False, messages=[dict(role="user", content="PRIVATE_FIELD", _dunlin_display=q) for q in sources])
    with closing(fixture_connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(state),))
    with store(root):
        pass
    for i, quote in enumerate(sources):
        item = "from" + str(i)
        digest = hashlib.sha256(quote.encode()).hexdigest()
        invoke(root, "--stdin", "knowledge-memory-from", item, "local", "fact", "global", "chat", str(i),
               digest, body=b"PRIVATE_TEXT assertion")
        with catalog(root), store(root):
            saved = invoke(root, *query, item)
            assert saved["linked"] and saved["userSource"] and saved["sourceSequence"] == i
            assert saved["hasQuote"] == (i == 0) and saved["sourceHash"] == digest and "text" not in saved
            invoke(root, *query, item, "text", body=b"yes\n", code=64)
            terminal(root, *query, item, "text", response=b"n\n", code=1)
            if i == 0:
                assert terminal(root, *query, item, "text", contains=(b"quotation",), reveal=True)["text"] == quote
            else:
                terminal(root, *query, item, "text", code=1)
    with store(root) as db:
        assert sdk.dc_delete_chat_preserving_memories(db, b"chat", 1)
    invoke(root, *query, "from0", code=69)
    kept = ("--revision", "2", "knowledge-memory-evidence", "from0")
    assert terminal(root, *kept, "text", reveal=True)["text"] == original
    # 只破坏出处节点，记忆本身仍然可见。不得以记忆里冗余的旧引文代替核验。
    with closing(fixture_connect(root / "conversations.sqlite")) as db:
        with db:
            assert db.execute("UPDATE graph_nodes SET body=json_set(body,'$.quote','PRIVATE_FIELD') "
                              "WHERE kind='evidence' AND source_seq=0").rowcount == 1
    with store(root):
        assert invoke(root, "knowledge-memory-get", "from0")["revision"] == 2
        invoke(root, *kept, code=1)
        terminal(root, *kept, "text", code=1)
    print("PASS verified memory provenance under writer, 8192-byte display text, omitted quote, retained sources and tamper rejection")


def switch(root, target):
    with catalog(root) as handle:
        rows = request(sdk.dc_identity_request, handle, "list")
        if target not in {row["id"] for row in rows}:
            rows = request(sdk.dc_identity_request, handle, "create", id=target, name="Other", kind="person", members=[])
        entry, = [row for row in rows if row["id"] == target]
        with store(Path(entry["directory"])) as db:
            assert sdk.dc_bind_identity(db, target.encode())
            request(sdk.dc_identity_request, handle, "select", id=target, epoch=entry["epoch"])


def concurrency(root):
    args = ("--stdin", "knowledge-import", "switch", "Notes", "global")
    r, w = os.pipe()
    try:
        os.write(w, b"PRIVATE_TEXT")
        # 先核对当前主体，选错身份时即使输入管道未关闭也必须立即拒绝。
        bad = subprocess.run(command(root, args, "other"), cwd=root.parent, stdin=r,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=8)
        check(bad.stdout, bad.stderr, bad.returncode, 69)
        assert select.select([r], [], [], 0)[0]
        with subprocess.Popen(command(root, args, "local"), cwd=root.parent, stdin=r,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                deadline = time.monotonic() + 10
                while select.select([r], [], [], 0)[0]:
                    assert proc.poll() is None and time.monotonic() < deadline
                    time.sleep(.01)
                assert proc.poll() is None
                switch(root, "other")
                assert not invoke(root, "knowledge-list", identity="other")["rows"]
                switch(root, "local")
            finally:
                os.close(w)
                w = None
                out, err = proc.communicate(timeout=15)
            check(out, err, proc.returncode, 69)
    finally:
        os.close(r)
        if w is not None:
            os.close(w)
    assert not invoke(root, "knowledge-list")["rows"]
    with catalog(root):
        invoke(root, *args, body=b"PRIVATE_TEXT", code=69)
    with store(root):
        invoke(root, *args, body=b"PRIVATE_TEXT", code=69)
    assert not invoke(root, "knowledge-list")["rows"]
    invoke(root, *args, body=b"PRIVATE_TEXT")
    terminal(root, "--revision", "1", "knowledge-remove", "switch",
             during=lambda: switch(root, "other"), code=69)
    invoke(root, "knowledge-get", "switch", code=69)
    assert not invoke(root, "knowledge-list", identity="other")["rows"]
    switch(root, "local")
    assert invoke(root, "knowledge-get", "switch")["revision"] == 1
    print("PASS independent writer leases, input and confirmation without leases, selection epoch and two domains")


def busy_reads(root):
    with catalog(root), store(root) as db:
        request(sdk.dc_identity_knowledge_call, db, "knowledge.add", id="manual", name="Test",
                text="PRIVATE_TEXT lighthouse", scope="global", scopeID="")
        assert invoke(root, "knowledge-collections")["collections"][1]["scopeID"] == "proj"
        assert invoke(root, "knowledge-list")["rows"][0]["id"] == "manual"
        assert invoke(root, "knowledge-get", "manual")["revision"] == 1
        hit, = invoke(root, "knowledge-search", "global", "lighthouse")["rows"]
        assert invoke(root, "--revision", "1", "knowledge-source", hit["id"], hit["sourceHash"],
                      "global")["document"] == "manual"
        assert invoke(root, "knowledge-index-status")["pending"] == 0
        assert invoke(root, "knowledge-memory-subjects")["subjects"][0]["id"] == "local"
        assert not invoke(root, "knowledge-memory-list")["rows"]
        assert invoke(root, "knowledge-memory-source", "chat")["enabled"]
        assert invoke(root, "--stdin", "knowledge-search", "global", body=b" " * 4086 + b"lighthouse")["rows"]
        maximum = b'{"op":"knowledge.index.status"}'.ljust(65536)
        assert take(sdk.dc_read_identity_knowledge(os.fsencode(root), b"local", maximum))["pending"] == 0
        assert not sdk.dc_read_identity_knowledge(os.fsencode(root), b"local", maximum + b" ")
        for fields in (dict(op="knowledge.remove", id="manual", revision=1), dict(op="local.settings"),
                       dict(op="local.query", query="PRIVATE_QUERY"), dict(op="knowledge.index.pause", value=True),
                       dict(op="memory.source.policy", chat="chat", enabled=False),
                       dict(op="memory.source.policy", chat="chat", enabled=None),
                       dict(op="knowledge.index.status\0junk"), dict(op="projects.list")):
            raw = sdk.dc_read_identity_knowledge(os.fsencode(root), b"local", json.dumps(fields).encode())
            try:
                assert raw and json.loads(C.string_at(raw))["ok"] is False, fields["op"]
            finally:
                sdk.dc_free(raw)
        assert invoke(root, "knowledge-memory-source", "chat")["enabled"]
        assert not invoke(root, "knowledge-index-status")["paused"]
        invoke(root, "--revision", "1", "knowledge-reindex", "manual", code=69)
        invoke(root, "--stdin", "knowledge-import", "other", "Other", "global", body=b"PRIVATE_TEXT", code=69)
        assert request(sdk.dc_identity_knowledge_call, db, "graph.get", id="manual")["body"]["text"] == "PRIVATE_TEXT lighthouse"
    print("PASS all eight original knowledge read operations beside the native writer, 64 KiB boundary, no write takeover")


def settings_race(root):
    def change():
        with catalog(root), store(root) as db:
            request(sdk.dc_knowledge_vector_call, db, "local.configure", enabled=True,
                    port=9, wireModel="other", version="r2", requiresBearer=True, ipv6=True, dimensions=2)

    terminal(root, "knowledge-index-enable", "new", "v", "9", "3", "ipv4", "anonymous",
             during=change, code=69)
    saved = invoke(root, "knowledge-index-settings")
    assert saved["wireModel"] == "other" and saved["requiresBearer"] and saved["ipv6"] and saved["epoch"] == 1
    terminal(root, "knowledge-index-disable", during=change, code=69)
    assert invoke(root, "knowledge-index-settings")["enabled"]
    print("PASS stale terminal confirmation never replaces newer local settings or disables the new binding")


def malformed(root):
    invoke(root, "--stdin", "knowledge-memory-add", "candidate", "local", "fact", "global", body=b"PRIVATE_TEXT")
    invoke(root, "--stdin", "knowledge-import", "manual", "Guide", "global", body=b"PRIVATE_TEXT")
    with closing(fixture_connect(root / "conversations.sqlite")) as db:
        with db:
            for name in ("manual", "candidate"):
                body = json.loads(db.execute("SELECT body FROM graph_nodes WHERE id=?", (name,)).fetchone()[0])
                body["extra"] = {"credentialID": "PRIVATE_CREDENTIAL"}
                if name == "candidate":
                    body["subject"] = {"id": "PRIVATE_FIELD"}
                db.execute("UPDATE graph_nodes SET body=? WHERE id=?", (json.dumps(body), name))
    with store(root) as db:
        assert request(sdk.dc_identity_knowledge_call, db, "graph.get", id="candidate")["revision"] == 1
    assert invoke(root, "knowledge-get", "manual")["name"] == "Guide"
    invoke(root, "knowledge-memory-get", "candidate", code=1)
    terminal(root, "--revision", "1", "knowledge-memory-set", "candidate", "confirmed", code=1)
    with store(root) as db:
        after = request(sdk.dc_identity_knowledge_call, db, "graph.get", id="candidate")
        assert after["body"]["status"] == "proposed" and after["revision"] == 1, (after["body"]["status"], after["revision"])
    print("PASS extra private data omitted, malformed candidate refused before mutation")


def unbound(base):
    for i, owner in enumerate((None, b"foreign")):
        temp = base / str(i)
        temp.mkdir(mode=0o700)
        root = seed(temp, principal=owner)
        for args in [("knowledge-list",), ("knowledge-index-settings",), ("knowledge-collections",),
                     ("--stdin", "knowledge-import", "no", "Test", "global")]:
            invoke(root, *args, body=b"PRIVATE_TEXT", code=69)
        r, w = os.pipe()
        try:
            os.write(w, b"PRIVATE_TEXT")
            proc = subprocess.run(command(root, ("--stdin", "knowledge-import", "no", "Test", "global"), "local"),
                                  cwd=root.parent, stdin=r, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=12)
            check(proc.stdout, proc.stderr, proc.returncode, 69)
            assert select.select([r], [], [], 0)[0] and os.read(r, 12) == b"PRIVATE_TEXT"
        finally:
            os.close(r)
            os.close(w)
        with store(root) as db:
            if owner is None:
                assert sdk.dc_bind_identity(db, b"other")
            else:
                assert not sdk.dc_bind_identity(db, b"local")
    print("PASS no implicit binding or relabelling of missing or mismatched persisted owner")


class EmbeddingStub(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.received.append((self.path, self.headers.get("Authorization"), payload))
        result = {"model": payload["model"], "data": [{"index": 0, "embedding": [1.0, 0.0]}]}
        encoded = json.dumps(result).encode()
        self.send_response(self.server.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(encoded)))
        self.end_headers()
        self.wfile.write(encoded)


def protected(root, *args):
    # 受保护的模型配置不能开始匿名请求，连批准提示也不得出现。
    master, slave = pty.openpty()
    try:
        proc = subprocess.run(command(root, args, "local"), cwd=root.parent, stdin=slave,
                              stderr=slave, stdout=subprocess.PIPE, timeout=10)
        assert not select.select([master], [], [], 0)[0]
        assert "anonymous" in check(proc.stdout, b"", proc.returncode, 1)["text"]
    finally:
        os.close(slave)
        os.close(master)


def vectors(root):
    with http.server.HTTPServer(("127.0.0.1", 0), EmbeddingStub) as server:
        server.received, server.status = [], 200
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            exercise_vectors(root, server)
        finally:
            server.shutdown()
            worker.join(timeout=5)
            assert not worker.is_alive()


def exercise_vectors(root, server):
    port = str(server.server_port)
    enable = ("knowledge-index-enable", "fixture", "r1", port, "2", "ipv4", "anonymous")
    tick = ("knowledge-index-tick",)
    hybrid = ("knowledge-search-local", "global", "PRIVATE_QUERY")
    doc = "PRIVATE_TEXT harbor lights"
    settings = invoke(root, "knowledge-index-settings")
    assert not settings["enabled"] and settings["epoch"] == 0 and settings["bytes"] == 0
    status = invoke(root, "knowledge-index-status")
    assert not status["enrolled"] and not status["paused"] and status["pending"] == 0
    for args in (enable, tick, hybrid, ("knowledge-index-quota", "8192"), ("knowledge-index-disable",),
                 ("knowledge-index-sweep",), ("knowledge-index-rebuild",), ("knowledge-index-resume",)):
        invoke(root, *args, body=b"yes\n", code=64)
    for pos, value in ((1, "https://example.invalid"), (3, "0"), (3, "65536"), (4, "4097"),
                       (5, "external"), (6, "PRIVATE_CREDENTIAL")):
        invalid = list(enable)
        invalid[pos] = value
        result = invoke(root, *invalid, code=64)
        assert "invalid knowledge command" in result["text"]
    invoke(root, "knowledge-index-quota", "4294967297", code=64)
    invoke(root, "knowledge-index-quota", "0", code=64)
    terminal(root, *enable, response=b"n\n", code=1)
    assert invoke(root, "knowledge-index-settings") == settings
    active = terminal(root, *enable, contains=(b"127.0.0.1:" + port.encode(), b"fixture", b"r1"))
    assert active["enabled"] and not active["requiresBearer"] and active["epoch"] == 1
    assert active["wireModel"] == "fixture" and active["dimensions"] == 2 and active["port"] == int(port)
    invoke(root, "--stdin", "knowledge-import", "harbor", "Book", "global", body=doc.encode())
    assert invoke(root, "knowledge-index-status")["pending"] == 1
    assert not invoke(root, "knowledge-search", "global", "unmatched")["rows"]
    assert invoke(root, "knowledge-search", "global", "harbor")["retrieval"] == "lexical"
    assert terminal(root, "knowledge-index-pause")["paused"]
    assert terminal(root, *tick)["step"] == "paused"
    assert terminal(root, *hybrid)["retrieval"] == "lexical_fallback"
    assert not terminal(root, "knowledge-index-resume")["paused"]
    terminal(root, *tick, response=b"\n", code=1)
    terminal(root, *hybrid, response=b"no\n", code=1)
    assert not server.received

    def change_epoch():
        with catalog(root), store(root) as db:
            request(sdk.dc_knowledge_vector_call, db, "local.configure", enabled=True,
                    port=int(port), wireModel="fixture", version="r1", requiresBearer=False, ipv6=False, dimensions=2)

    terminal(root, *tick, code=69, during=change_epoch)
    assert not server.received
    assert invoke(root, "knowledge-index-settings")["epoch"] > active["epoch"]
    # 只有明确同意这次回环传输后，才可进入真实嵌入适配器。固定向量只供测试。
    server.status = 503
    terminal(root, *tick, code=1)
    assert invoke(root, "knowledge-index-status")["pending"] == 1
    assert terminal(root, *hybrid)["retrieval"] == "lexical_fallback"
    server.status = 200
    assert terminal(root, "knowledge-index-quota", "1")["quota"] == 1
    terminal(root, *tick, code=1)
    assert invoke(root, "knowledge-index-settings")["bytes"] == 0
    assert invoke(root, "knowledge-index-status")["pending"] == 1
    assert terminal(root, "knowledge-index-quota", "4294967296")["quota"] == 4294967296
    published = terminal(root, *tick)
    assert published["step"] == "published" and not published["pending"]
    assert invoke(root, "knowledge-index-settings")["bytes"] > 0
    assert terminal(root, *tick)["step"] == "idle"
    found = terminal(root, *hybrid)
    assert found["retrieval"] == "hybrid" and found["rows"][0]["match"] == "semantic"
    assert found["rows"][0]["sourceLocation"]["document"] == "harbor"
    assert not found["indexing"] and not found["vectorPartial"] and not found["resultPartial"]
    assert terminal(root, "knowledge-index-rebuild")["scanUntil"] >= 2
    assert terminal(root, "knowledge-index-sweep")["visited"] == 1
    assert not terminal(root, "knowledge-index-disable")["enabled"]
    assert invoke(root, "knowledge-index-status")["enrolled"]
    assert invoke(root, "knowledge-search", "global", "harbor")["rows"]
    rotated = terminal(root, *enable[:-1], "bearer")
    assert rotated["enabled"] and rotated["requiresBearer"]
    protected(root, *hybrid)
    protected(root, *tick)
    assert server.received == [("/v1/embeddings", None, dict(model="fixture", input=payload, encoding_format="float"))
                               for payload in [doc, "PRIVATE_QUERY", doc, doc, "PRIVATE_QUERY"]]
    print("PASS zero default requests, TTY and epoch gates, 503 and quota retention, exact five loopback bodies, protected route refused")
    # 独立数据域避免上一轮的资料重建任务混入记忆队列。
    folder = root.parent / "mem"
    folder.mkdir(mode=0o700)
    root = seed(folder)
    terminal(root, *enable)
    statement = b"sunset travel"
    invoke(root, "--stdin", "knowledge-memory-add", "linked", "local", "fact", "chat:chat", body=statement)
    assert terminal(root, *tick)["step"] == "removed"
    assert len(server.received) == 5
    terminal(root, "--revision", "1", "knowledge-memory-set", "linked", "confirmed")
    assert terminal(root, *tick)["step"] == "published"
    recall = terminal(root, "knowledge-memory-search-local", "chat:chat", "PRIVATE_QUERY")
    assert recall["retrieval"] == "hybrid" and recall["rows"][0]["id"] == "linked"
    terminal(root, "--revision", "2", "knowledge-memory-remove", "linked")
    assert terminal(root, *tick)["step"] == "removed"
    assert invoke(root, "knowledge-index-settings")["bytes"] == 0
    assert server.received[5:] == [("/v1/embeddings", None, dict(model="fixture", input=payload, encoding_format="float"))
                                   for payload in [statement.decode(), "PRIVATE_QUERY"]]
    print("PASS proposed memory not sent, confirmed semantic recall, removal clears the vector with no extra transfer")


def exercise():
    with tempfile.TemporaryDirectory(prefix="dunlin-cli-knowledge-") as temp:
        base = Path(temp).resolve()
        (base / "home").mkdir(mode=0o700)
        (base / "tmp").mkdir(mode=0o700)
        for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"):
            os.environ[key] = str(base / "home")
        os.environ["TMPDIR"] = str(base / "tmp")
        help_text = json.loads(subprocess.check_output([cli, "--json", "help"], cwd=base, timeout=10))["help"]
        assert all(s in help_text for s in ("knowledge-import", "knowledge-index-enable", "knowledge-memory-add",
                                            "knowledge-search-local", "knowledge-source"))
        for fn in (invalid, documents, paging, memories, evidence, concurrency, unbound, busy_reads, settings_race, malformed, vectors):
            folder = base / fn.__name__
            folder.mkdir(mode=0o700)
            fn(folder if fn is unbound else seed(folder))
        print("PASS Command knowledge CLI and desktop SDK")


if __name__ == "__main__":
    exercise()
