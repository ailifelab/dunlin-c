"""使用隔离的 Command 和共享桌面库验证批量新增模型。参数为 CLI SDK，可选用例名。"""
from contextlib import closing, contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from cli_desktop_controls import cli, data, encode, invoke, prepare, sdk
from desktop_fixture_sqlite import connect

BATCH = "model-add-batch"
A = ("addA", "org/wire-a", "中文 模型", "512")
B = ("addB", "org/wire-b", "编程🌿", "2048")
IDENTITY = ("--identity", "local")


def registry(root):
    return data(sdk.dc_read_view(os.fsencode(root), encode(dict(op="config.list"))))


def save(root, revision, *items, provider="p", code=0):
    return invoke(root, *IDENTITY, "--revision", str(revision), "--json", BATCH, provider, *items, code=code)


@contextmanager
def ready(base, setup=None):
    root, catalog, store, request, saved = prepare(base)
    try:
        if setup:
            saved = setup(request, saved)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    assert registry(root) == saved
    with closing(connect(root / "conversations.sqlite")) as db:
        with db:
            db.execute("CREATE TABLE batch_probe(old_rev INTEGER, new_rev INTEGER)")
            db.execute("CREATE TRIGGER fixture_revision AFTER UPDATE OF revision ON configuration_registry "
                       "BEGIN INSERT INTO batch_probe VALUES(OLD.revision, NEW.revision); END")
        yield root, db, saved


def writes(db):
    return db.execute("SELECT old_rev,new_rev FROM batch_probe ORDER BY rowid").fetchall()


def snapshot(root, db):
    # 公开查询之外还检查未公开的配置全文、侧表和旧连接记录，防止只回滚主版本。
    tables = ("configuration_registry", "configuration_model_visibility", "configuration_model_input_limits",
              "connection_tests", "chat_permission_modes", "chat_properties", "grant_records")
    return [registry(root)] + [db.execute("SELECT * FROM " + table + " ORDER BY rowid").fetchall()
                               for table in tables]


def configure(request, saved):
    provider = dict(saved["providers"][0], testModel="wire-0")
    other = dict(id="second", name="第二服务", endpoint="http://127.0.0.1:9/spare",
                 protocolName="chat", authentication="none")
    auto = dict(id="auto", name="自动连接", endpoint="http://127.0.0.1:9/auto", protocolName="responses")
    # 仅构造合法的本地套餐配置，绝不调用账户、发现、连接或密钥库接口。
    plan = dict(id="plan", name="套餐", endpoint="https://api.openai.com/v1", protocolName="responses",
                authentication="chatgpt-account", credentialID="secret-reference", credentialRevision=7)
    old = list(saved["models"])
    old[1] = dict(old[1], inputLimit=4096, maxRounds=6)
    return request("config.save", revision=saved["revision"], models=old, providers=[provider, other, auto, plan])


def connection(db, provider, status):
    # 仅生成共享只读视图能够匹配的合成记录，避免联网制造测试结果。
    fields = ("id", "endpoint", "protocolName", "testModel", "authentication", "credentialID", "credentialRevision")
    payload = json.dumps({k: provider[k] for k in fields}, separators=(",", ":")).replace("/", "\\/")
    digest = sha256(payload.encode()).hexdigest()
    with db:
        db.execute("INSERT INTO connection_tests(id,provider,fingerprint,model,started,finished,status) "
                   "VALUES('fixture','p',?,'wire-0',42,?,?)", (digest, None if status == "running" else 43, status))


def single(base):
    with ready(base) as (root, db, old):
        result = invoke(root, *IDENTITY, "--revision", "1", "--json", "model-add", "p", *A)
        assert result == dict(identity="local", revision=2, id=A[0])
        assert writes(db) == [(1, 2)] and registry(root)["models"][:-1] == old["models"]
        invoke(root, *IDENTITY, "--revision", "2", "model-add", "p", *A, *B, code=64)
        assert writes(db) == [(1, 2)]
    print("PASS original model-add receipt, one update and old arity")


def batch(base):
    with ready(base) as (root, db, old):
        result = save(root, 1, *A, *B)
        assert result == dict(identity="local", providerID="p", revision=2, ids=[A[0], B[0]])
        after = registry(root)
        assert writes(db) == [(1, 2)]
        assert after["models"][:-2] == old["models"] and after["providers"] == old["providers"]
        for args, profile in zip((A, B), after["models"][-2:]):
            assert profile["id"] == args[0] and profile["model"] == args[1]
            assert profile["name"] == args[2] and profile["maxOutput"] == int(args[3])
            assert invoke(root, "model", "route", args[1])["profile"]["id"] == args[0]
        assert not (root / "command-server.json").exists()
    print("PASS two selected models, a single revision and exact route lookup")


def preservation(base):
    with ready(base, configure) as (root, db, config):
        provider = config["providers"][0]
        connection(db, provider, "passed")
        before = snapshot(root, db)
        old = before[0]
        assert old["connectionTests"][0]["status"] == "passed"
        assert old["models"][1]["inputLimit"] == 4096 and not old["models"][1]["chatVisible"]
        assert invoke(root, "session", "first")["session"]["model"] == "m0"
        result = save(root, 2, *A, *B)
        assert result == dict(identity="local", providerID="p", revision=3, ids=[A[0], B[0]])
        inherited = ("endpoint", "protocolName", "authentication", "credentialID", "credentialRevision", "keyEnvironment")
        expected = [dict({k: provider[k] for k in inherited}, id=a, model=m, name=n, maxOutput=int(t), providerID="p")
                    for a, m, n, t in (A, B)]
        after = snapshot(root, db)
        assert after[0] == dict(old, revision=3, models=old["models"] + expected)
        assert before[2:] == after[2:] and writes(db) == [(2, 3)]
        assert invoke(root, "session", "first")["session"]["model"] == "m0"
        # 允许不同服务商的同名路由，原服务商的精确查询仍然唯一。
        save(root, 3, "more", *A[1:], provider="second")
        assert invoke(root, "model", "second", A[1])["profile"]["id"] == "more"
        assert invoke(root, "model", "p", A[1])["profile"]["id"] == A[0]
        save(root, 4, "default", "default", "default", "32", provider="auto")
        tail = registry(root)["models"][-2:]
        assert tail[0]["authentication"] == "none" and "authentication" not in tail[1]
        assert all("credentialID" not in m and "keyEnvironment" not in m for m in tail)
        assert writes(db) == [(2, 3), (3, 4), (4, 5)], (writes(db), registry(root)["revision"])
    print("PASS full private registry, credential references, visibility, order, bindings and connection state preserved")


def running(base):
    with ready(base, configure) as (root, db, old):
        connection(db, old["providers"][0], "running")
        before = snapshot(root, db)
        assert before[0]["connectionTests"][0]["status"] == "running"
        for provider in ("p", "second"):
            save(root, 2, *A, *B, provider=provider, code=1)
            assert snapshot(root, db) == before and writes(db) == []
    print("PASS no writer startup recovery while a current provider connection test is running")


def rollback(base):
    with ready(base, configure) as (root, db, saved):
        before = snapshot(root, db)
        with db:
            db.execute("CREATE TRIGGER fixture_late_failure BEFORE INSERT ON configuration_model_visibility "
                       "WHEN NEW.model='m1' AND (SELECT revision FROM configuration_registry)=3 "
                       "BEGIN SELECT RAISE(ABORT,'private-write'); END")
        save(root, 2, *A, *B, code=1)
        assert snapshot(root, db) == before and not writes(db)
        with db:
            db.execute("DROP TRIGGER fixture_late_failure")
        assert save(root, 2, *A, *B)["revision"] == 3 and writes(db) == [(2, 3)]
        assert registry(root)["models"][:3] == saved["models"]
    print("PASS injected side-table failure after registry update rolls back both models, explicit retry succeeds")


def invalid(base):
    with ready(base, configure) as (root, db, config):
        before = snapshot(root, db)
        for item in ((), A[:1], A[:3], A + B[:2], A + B + ("extra",)):
            save(root, 2, *item, code=64)
        for provider in ("missing", "route", "plan"):
            save(root, 2, *A, *B, provider=provider, code=1)
        save(root, 2, *A, "m0", *B[1:], provider="second", code=1)
        for key, value, code in (
                (0, A[0], 1), (0, "m1", 1), (1, A[1], 1), (1, "wire-1", 1),
                (2, A[2], 1), (2, "模型 0", 1), (1, "m0", 1), (2, A[0], 1),
                (0, "", 64), (0, "x"*65, 64), (0, "../id", 64), (1, "", 64),
                (1, "x"*513, 64), (2, "🌿"*65, 64), (2, "  ", 64), (1, "id\nnext", 64),
                (2, "bad\x1b[2J", 64), (1, b"\xff", 64), (3, "", 64), (3, "-1", 64),
                (3, "2.3", 64), (3, "1e6", 64), (3, "2147483648", 64), (3, "4194305", 1)):
            bad = list(B)
            bad[key] = value
            error = save(root, 2, *A, *bad, code=code)
            if value == "4194305":
                assert error["status"] == "error" and "batch rejected" in error["text"], error
            assert not writes(db), (key, value)
        assert snapshot(root, db) == before
        assert config["revision"] == 2 and len(config["models"]) == 3
    print("PASS incomplete groups, accounts, invalid UTF-8, syntax, limits and duplicate route keys reject whole batch")


def guards(base):
    with ready(base) as (root, db, old):
        before = snapshot(root, db)
        flags = ("--revision", "1")
        args = (BATCH, "p", *A, *B)
        for options in ((), IDENTITY, flags, IDENTITY + flags + ("--stdin",),
                        IDENTITY + flags + ("--events",), IDENTITY + flags + ("--terminal-approval",),
                        IDENTITY + flags + ("--model", "m1"), IDENTITY + flags + ("--permissions", "full-access")):
            invoke(root, *options, *args, stdin=b"private-write", code=64)
        invoke(root, "--identity", "other", *flags, *args, code=69)
        save(root, 0, *A, *B, code=1)
        for acquire, release in ((sdk.dc_identity_open, sdk.dc_identity_close), (sdk.dc_open, sdk.dc_close)):
            lease = acquire(os.fsencode(root))
            assert lease
            try:
                save(root, 1, *A, *B, code=69)
                assert not writes(db) and registry(root) == old
            finally:
                release(lease)
        assert snapshot(root, db) == before
        # 普通管道中的发现结果不能暗中增加或修改所选项，也不会触发批准。
        result = invoke(root, *IDENTITY, *flags, *args, stdin=b'{"models":[{"id":"private-write"}]}\nyes\n')
        assert result["ids"] == [A[0], B[0]] and len(registry(root)["models"]) == len(old["models"])+2
        after = snapshot(root, db)
        save(root, 1, "late", "late", "late", "512", code=1)
        assert snapshot(root, db) == after and writes(db) == [(1, 2)]
    print("PASS explicit selected identity, revision, independent leases and argv choices only, no stale overwrite")


def race(base):
    with ready(base) as (root, db, old):
        pairs = [(A, B), (("c", "wc", "C", "128"), ("d", "wd", "D", "256"))]
        commands = [[cli, "--desktop-data", str(root), *IDENTITY, "--revision", "1", "--json",
                     BATCH, "p", *a, *b] for a, b in pairs]
        procs = [subprocess.Popen(cmd, cwd=base, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) for cmd in commands]
        results = [p.communicate(timeout=20) for p in procs]
        codes = [p.returncode for p in procs]
        assert sorted(codes) in ([0, 1], [0, 69]), codes
        winner = codes.index(0)
        ids = [item[0] for item in pairs[winner]]
        assert json.loads(results[winner][0]) == dict(identity="local", revision=2, providerID="p", ids=ids)
        assert json.loads(results[1-winner][0])["status"] == "error"
        after = registry(root)
        assert after["models"][:-2] == old["models"] and [m["id"] for m in after["models"][-2:]] == ids
        assert after["revision"] == 2 and writes(db) == [(1, 2)]
    print("PASS competing batches at the same revision commit exactly one complete selection", codes)


def capacity(base):
    with ready(base) as (root, db, old):
        # 先超出一个名额，再恰好补到 1000。与共享注册表相同，计算整个身份的模型总数。
        items = [s for i in range(998) for s in ("n%d" % i, "w%d" % i, "N%d" % i, "256")]
        save(root, 1, *items, code=1)
        assert registry(root) == old and not writes(db)
        result = save(root, 1, *items[:-4])
        assert result == dict(identity="local", revision=2, providerID="p", ids=items[:-4:4])
        after = registry(root)
        assert after["models"][:3] == old["models"] and len(after["models"]) == 1000
        assert [m["id"] for m in after["models"][3:]] == result["ids"]
        save(root, 2, *items[-4:], code=1)
        assert registry(root) == after and writes(db) == [(1, 2)]
    print("PASS capacity 3+998 refused, 3+997 committed once, 1001st refused")


def byte_limit(base):
    def large(request, saved):
        models = [dict(saved["models"][0], id="m%d" % i, name="old%d" % i, model="wire-%d" % i,
                       systemPrompt="PRIVATE_PROMPT" + "x"*64000) for i in range(16)]
        return request("config.save", revision=saved["revision"], providers=saved["providers"], models=models)

    with ready(base, large) as (root, db, old):
        before = snapshot(root, db)
        # 总数远未达到 1000，最后一批会超过注册表的序列化大小上限。
        models, providers = db.execute("SELECT models,providers FROM configuration_registry").fetchone()
        assert 1024000 < len(models.encode()) + len(providers.encode()) < 1048576
        items = [s for i in range(48) for s in ("long%d" % i, "w"*500+str(i), "N"*240+str(i), "1024")]
        error = save(root, old["revision"], *A, *items, code=1)
        assert error["status"] == "error" and "batch rejected" in error["text"], error
        assert not writes(db) and snapshot(root, db) == before
        assert save(root, old["revision"], *A)["ids"] == [A[0]]
        assert registry(root)["models"][:-1] == old["models"] and writes(db) == [(2, 3)]
    print("PASS shared aggregate byte limit rejects the whole batch, original revision works for one fitting row")


def identities(base):
    with ready(base) as (root, db, old):
        catalog = sdk.dc_identity_open(os.fsencode(root))
        assert catalog
        try:
            rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="Other",
                                                                       kind="person", members=[]))))
            other = next(row for row in rows if row["id"] == "other")
            target = Path(other["directory"])
            store = sdk.dc_open(os.fsencode(target))
            assert store
            provider = dict(id="p", name="同名服务", endpoint="http://127.0.0.1:9/other",
                            protocolName="chat", authentication="none")
            try:
                saved = data(sdk.dc_workspace_request(store, encode(dict(op="config.save", providers=[provider],
                                                                         models=[], revision=0))))
            finally:
                sdk.dc_close(store)
            data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=other["epoch"]))))
        finally:
            sdk.dc_identity_close(catalog)
        save(root, 1, *A, *B, code=69)
        assert registry(target) == saved
        result = invoke(root, "--identity", "other", "--revision", "1", BATCH, "p", *A, *B)
        assert result == dict(identity="other", providerID="p", revision=2, ids=[A[0], B[0]])
        profiles = registry(target)["models"]
        assert len(profiles) == 2 and all(m["endpoint"] == provider["endpoint"] and
                                         m["authentication"] == "none" and "credentialID" not in m for m in profiles)
        assert registry(root) == old and not writes(db)
    print("PASS same provider ID in two identities uses only the selected connection and changes no sibling state")


if __name__ == "__main__":
    # Python 和测试库可能链接不同 SQLite，隔离辅助连接以免一个库关闭另一个库的进程锁。
    os.environ["DUNLIN_TEST_SQL_PROCESS"] = "1"
    cases = dict(single=single, batch=batch, preservation=preservation, running=running, rollback=rollback,
                 invalid=invalid, guards=guards, race=race, capacity=capacity,
                 byte_limit=byte_limit, identities=identities)
    for name in sys.argv[3:] or cases:
        with tempfile.TemporaryDirectory(prefix="cli-batch-") as folder:
            cases[name](Path(folder).resolve())
