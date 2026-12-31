"""以独立临时身份和真实桌面 SDK 核对图谱只读命令。参数为命令和测试动态库。"""
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cli_desktop_knowledge as kb

GET = "knowledge-graph-get"
NEAR = "knowledge-graph-neighbors"
KEYS = {"kind", "id", "scope", "scopeID", "revision"}


def exercise(root):
    def call(*args, **kwargs):
        return kb.invoke(root, *args, **kwargs)

    def graph(op, **args):
        with kb.store(root) as db:
            return kb.request(kb.sdk.dc_identity_knowledge_call, db, op, **args)

    for args in [(GET,), (GET, "doc", "text"), (NEAR, "doc"), (NEAR, "doc", "bad type"),
                 ("--stdin", GET, "doc"), ("--revision", "1", GET, "doc"),
                 (NEAR, "doc", "related", "0"), (NEAR, "doc", "related", "101"),
                 (NEAR, "doc", "related", "1", "bad")]:
        call(*args, code=64)
    call(GET, "doc", identity=None, code=64)
    call(NEAR, "doc", "partOf", identity="other", code=69)
    call(GET, "missing", code=1)
    print("PASS typed arguments, identity required, missing root")

    work = root.parent / "PRIVATE_WORK_2"
    work.mkdir()
    with kb.store(root) as db:
        kb.request(kb.sdk.dc_workspace_request, db, "projects.create", id="second", name="Other",
                   path=str(work), model="", policy="noTools", context=[], instructions="", bookmark="")
    for name, project in (("doc", "proj"), ("twin", "proj"), ("foreign", "second")):
        graph("knowledge.add", id=name, name="PRIVATE_FIELD", scope="project", scopeID=project, text="PRIVATE_TEXT")
    chunk = "doc:chunk:0"
    direct = graph("graph.get", id=chunk)
    assert call(GET, chunk) == dict(identity="local", **{k: direct[k] for k in KEYS})
    targets = graph("graph.neighbors", id=chunk, type="partOf")
    assert len(targets) == 1 and targets[0]["id"] == "doc"
    expected = [{k: row[k] for k in KEYS} for row in targets]
    assert call(NEAR, chunk, "partOf")["rows"] == expected
    assert call(NEAR, "doc", "partOf")["rows"] == []
    assert call(GET, "foreign")["scopeID"] == "second"

    quote = "PRIVATE_QUOTE"
    state = dict(active=False, messages=[dict(role="user", content=quote)])
    path = root / "conversations.sqlite"
    with closing(kb.fixture_connect(path)) as db, db:
        db.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(state),))
        # 旧库可能混入同内容的错误文档边和跨项目边。只保留真实所属文档。
        db.executemany("INSERT INTO graph_edges(source,type,target,owner) VALUES(?,?,?,'local')",
                       [(chunk, "partOf", "foreign"), (chunk, "partOf", "twin"),
                        ("doc", "related", "foreign"), ("doc", "related", "twin")])
    assert len(graph("graph.neighbors", id=chunk, type="partOf")) == 3
    assert call(NEAR, chunk, "partOf")["rows"] == expected
    assert [r["id"] for r in call(NEAR, "doc", "related")["rows"]] == ["twin"]
    print("PASS SDK projection, outgoing direction, same-content wrong parent and cross-project edges excluded")

    digest = hashlib.sha256(quote.encode()).hexdigest()
    for name in ("m1", "m2"):
        call("--stdin", "knowledge-memory-from", name, "local", "fact", "global", "chat", "0",
             digest, body=b"PRIVATE_TEXT")
    call("--stdin", "knowledge-memory-add", "alone", "local", "fact", "global", body=b"PRIVATE_TEXT")
    evidence, = graph("graph.neighbors", id="m1", type="derivedFrom")
    assert call("--revision", "1", "knowledge-memory-evidence", "m1")["hasQuote"]
    with kb.catalog(root), kb.store(root):
        for name in ("m1", "m2"):
            node = call(GET, name)
            assert set(node) == KEYS | {"identity", "subject"} and node["subject"] == "local"
            edge = call(NEAR, name, "derivedFrom")
            assert edge["rows"] == [{k: evidence[k] for k in KEYS}]
            assert set(edge) == set(node) | {"type", "rows", "hasMore", "hostLimit", "hostLimitReached"}
        assert call(GET, evidence["id"])["kind"] == "evidence"
        assert not call(NEAR, "alone", "derivedFrom")["rows"]
    print("PASS writer coexistence, shared evidence, same subject without fabricated edges, no quote or chat data")

    # 独立宿主的关系节点和多目标边只在临时库造数，读取仍走产品接口。
    with closing(kb.fixture_connect(path)) as db, db:
        relation = dict(source="local", target="someone", type="mentor", evidenceID="PRIVATE_FIELD",
                        evidenceHash="1" * 64, extra="PRIVATE_CREDENTIAL")
        db.execute("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) "
                   "VALUES('rel/1','local','relationship','global','','mentor',?)", (json.dumps(relation),))
        db.executemany("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) "
                       "SELECT ?,owner,kind,scope,scope_id,name,body FROM graph_nodes WHERE id='alone'",
                       [(f"node{i:03}",) for i in range(101)])
        db.executemany("INSERT INTO graph_edges(source,type,target,owner) VALUES(?,?,?,'local')",
                       [("alone", "related", f"node{i:03}") for i in range(101)] +
                       [(root_id, kind, target) for root_id in ("alone", "node000")
                        for kind in ("group", "peer") for target in ("m1", "m2", "rel/1")])
    # SQL 夹具关闭后由独立 SDK 重新打开仓库并核对原始关系。
    assert graph("graph.get", id="rel/1")["body"] == relation
    assert call(GET, "rel/1") == dict(identity="local", id="rel/1", kind="relationship", scope="global",
                                     scopeID="", revision=1, source="local", target="someone", relationType="mentor")
    group = (NEAR, "alone", "group")
    first = call(*group, "1")
    cursor = first["next"]
    assert first["hasMore"] and [r["id"] for r in first["rows"]] == ["m1"]
    last = call(*group, "2", cursor)
    assert not last["hasMore"] and "next" not in last and [r["id"] for r in last["rows"]] == ["m2", "rel/1"]
    call(NEAR, "node000", "group", "1", cursor, code=1)
    call(NEAR, "alone", "peer", "1", cursor, code=1)
    call(*group, "1", "0" * 64, code=1)
    raw = graph("graph.neighbors", id="alone", type="related")
    assert len(raw) == 100
    ids, after = [], []
    while True:
        page = call(NEAR, "alone", "related", "33", *after)
        assert page["hostLimitReached"] and page["hostLimit"] == 100
        ids.extend(row["id"] for row in page["rows"])
        if not page["hasMore"]:
            break
        assert len(ids) < 100
        after = [page["next"]]
    assert ids == [row["id"] for row in raw]
    print("PASS relation metadata, root/type cursor binding, pages 33+33+33+1 match SDK first 100 of 101")

    kb.terminal(root, "--revision", "1", "knowledge-memory-remove", "m1")
    call(GET, "m1", code=1)
    call(NEAR, "m1", "derivedFrom", code=1)
    call(*group, "1", cursor, code=1)
    assert [r["id"] for r in call(*group)["rows"]] == ["m2", "rel/1"]
    assert call(NEAR, "m2", "derivedFrom")["rows"][0]["id"] == evidence["id"]
    kb.switch(root, "other")
    call(GET, "m2", code=69)
    call(GET, "m2", identity="other", code=1)
    call(NEAR, "alone", "group", identity="other", code=1)
    kb.switch(root, "local")
    assert call(GET, "m2")["subject"] == "local"
    print("PASS deleted root and target, stale cursor rejected, surviving evidence and identity isolation")


with tempfile.TemporaryDirectory(prefix="knowledge-graph-") as folder:
    base = Path(folder).resolve()
    for key in ("HOME", "TMPDIR", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"):
        os.environ[key] = str(base)
    exercise(kb.seed(base))
    for name, principal in (("unbound", None), ("mismatch", b"other")):
        folder = base / name
        folder.mkdir()
        root = kb.seed(folder, principal)
        kb.invoke(root, GET, "doc", code=69)
        kb.invoke(root, NEAR, "doc", "related", code=69)
    print("PASS unbound and mismatched persistent owners rejected by both commands")
