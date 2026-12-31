"""持有身份目录和仓库写租约，核对索引设置只读视图。参数为 CLI、测试 SDK。"""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cli_desktop_knowledge as kb

SETTINGS = "knowledge-index-settings"
STATUS = "knowledge-index-status"


def snapshot(root):
    # SQLite 读者也会更新共享内存中的读标记，只比较持久文件与 WAL。
    return {p.relative_to(root): hashlib.sha256(p.read_bytes()).digest()
            for p in root.rglob("*") if p.is_file() and not p.name.endswith("-shm")}


def vector(db, op, **args):
    return kb.request(kb.sdk.dc_knowledge_vector_call, db, op, **args)


def compare(root, db):
    config = vector(db, "local.settings")
    usage = vector(db, "usage")
    public = {key: value for key, value in config.items() if key != "model"}
    expected = dict(identity="local", **public, **usage)
    before = snapshot(root)
    status = kb.invoke(root, STATUS)
    for _ in range(2):
        assert kb.invoke(root, SETTINGS) == expected
    assert kb.invoke(root, STATUS) == status
    assert snapshot(root) == before
    return expected, status


def exercise(root):
    kb.invoke(root, SETTINGS, identity=None, code=64)
    kb.invoke(root, SETTINGS, identity="other", code=69)
    for args in [(SETTINGS, "usage"), ("--stdin", SETTINGS), ("--revision", "1", SETTINGS)]:
        kb.invoke(root, *args, code=64)
    with kb.catalog(root), kb.store(root) as db:
        empty, status = compare(root, db)
        assert not status["enrolled"] and not empty["enabled"] and empty["bytes"] == 0
        # 原通用读取入口仍拒绝向量操作，不能借查看设置领取任务或写配额。
        for op in ("local.settings", "usage", "local.next", "quota", "local.configure"):
            raw = kb.sdk.dc_read_identity_knowledge(os.fsencode(root), b"local", json.dumps(dict(op=op)).encode())
            assert raw
            try:
                result = json.loads(kb.C.string_at(raw))
                assert result["ok"] is False and result["error"] == "unsupported_read_view"
            finally:
                kb.sdk.dc_free(raw)
        print("PASS both leases, empty state, status stable, generic vector operations denied")
        config = vector(db, "local.configure", enabled=True, wireModel="fixture", version="r1",
                        dimensions=2, port=4321, ipv6=False, requiresBearer=True)
        kb.request(kb.sdk.dc_identity_knowledge_call, db, "knowledge.add", id="book", name="Book",
                   scope="global", scopeID="", text="PRIVATE_TEXT")
        enabled, status = compare(root, db)
        assert enabled["requiresBearer"] and status["pending"] == 1
        kb.invoke(root, "--stdin", "knowledge-import", "blocked", "Book", "global", body=b"PRIVATE_TEXT", code=69)
        # 固定测试向量只经隔离 SDK 提交，不访问用户服务或密钥环。
        job = vector(db, "local.next", epoch=config["epoch"])
        assert job["node"] == "book:chunk:0"
        vector(db, "local.commit", epoch=config["epoch"], job=job["job"], ticket=job["ticket"], vector=[1, 0])
        vector(db, "quota", bytes=1)
        full, status = compare(root, db)
        assert full["bytes"] > full["quota"] == 1 and full["overQuota"] and not status["pending"]
        print("PASS bearer, queued job, writer exclusion, SDK commit, nonzero bytes and over-quota")
    assert kb.invoke(root, SETTINGS) == full
    kb.protected(root, "knowledge-index-tick")
    kb.protected(root, "knowledge-search-local", "global", "PRIVATE_QUERY")
    config = kb.terminal(root, "knowledge-index-enable", "fixture", "r2", "4321", "2", "ipv6", "anonymous")
    with kb.catalog(root), kb.store(root) as db:
        anonymous, _ = compare(root, db)
        assert anonymous == config and not anonymous["requiresBearer"] and anonymous["ipv6"]
    assert kb.terminal(root, "knowledge-index-pause")["paused"]
    assert kb.terminal(root, "knowledge-index-tick")["step"] == "paused"
    disabled = kb.terminal(root, "knowledge-index-disable")
    with kb.catalog(root), kb.store(root) as db:
        off, _ = compare(root, db)
        assert off == disabled and not off["enabled"]
    kb.switch(root, "other")
    kb.invoke(root, SETTINGS, code=69)
    assert kb.invoke(root, SETTINGS, identity="other")["epoch"] == 0
    kb.switch(root, "local")
    assert kb.invoke(root, SETTINGS) == off
    print("PASS cold read, no anonymous downgrade, IPv6, paused tick, disable, identity isolation")


with tempfile.TemporaryDirectory(prefix="q21-settings-") as temp:
    base = Path(temp).resolve()
    for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "TMPDIR"):
        os.environ[key] = str(base)
    exercise(kb.seed(base))
    for name, principal in (("unbound", None), ("mismatch", b"other")):
        folder = base / name
        folder.mkdir()
        root = kb.seed(folder, principal)
        with kb.catalog(root), kb.store(root):
            kb.invoke(root, SETTINGS, code=69)
    print("PASS unbound and mismatched stores rejected, persistent snapshots unchanged across reads")
