"""参数为 Command 和桌面测试库。只对临时身份造数，不连接模型。"""
import ctypes as C
import json
import os
import tempfile
from pathlib import Path
from contextlib import closing
from cli_desktop_controls import sdk, P, S, I, data, encode, invoke, take
from desktop_fixture_sqlite import connect

for name, args, ret in (
    ("dc_bind_identity", [P, S], I), ("dc_helper_cancel", [P, S, C.c_longlong], I),
    ("dc_read_identity_view", [S, S, S], P),
    ("dc_open_agent_worker", [P], P),
    ("dc_helper_execute", [P, S, C.c_longlong, S, P], P),
    ("dc_helpers_native", [P, S, P, S], P), ("dunlin_json_parse", [S, C.c_size_t], P),
    ("json_object_to_json_string_ext", [P, I], S), ("json_object_put", [P], I),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, ret

Cancelled = C.CFUNCTYPE(I, P)
class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", P), ("approve", P), ("cancelled", Cancelled)]

failures = []
def check(label, passed):
    print("PASS" if passed else "FAIL", label)
    if not passed:
        failures.append(label)

system = '你是任务标题生成器。把用户给的任务说明总结成一条简短标题：不超过 40 个汉字（英文按词），只输出标题本身，不要引号、不要句末句号、不要解释、不要 Markdown。'
payload = dict(provider="dunlin-native", model="fixture", maxTokens=400, effort="",
               purpose="dsh-project-manager:task-title", system=system, session="chat",
               input="任务说明：\nprivate-task", _sequence=1)

def key(n):
    return f"{n:032x}"

def exercise(root, owner, sql):
    def native(n, method="submit", **args):
        raw = encode(dict(payload, **args) if method == "submit" else args)
        req = sdk.dunlin_json_parse(raw, len(raw))
        assert req
        result = sdk.dc_helpers_native(owner, ("helper." + method).encode(), req, key(n).encode())
        assert result
        try:
            return json.loads(sdk.json_object_to_json_string_ext(result, 0))
        finally:
            sdk.json_object_put(req)
            sdk.json_object_put(result)

    def read(*args, code=0, user="local"):
        out = invoke(root, "--identity", user, "--json", *args, code=code)
        assert "private-" not in json.dumps(out)
        return out

    assert sdk.dc_add_chat(owner, b"chat", b"private-history", b"")
    profile = dict(id="fixture", name="Fixture", endpoint="http://127.0.0.1:9/v1",
                   model="fixture", protocolName="chat", maxOutput=256, authentication="auto",
                   credentialRevision=1, contextLimit=8192, contextBudget=8192)
    data(sdk.dc_workspace_request(owner, encode(dict(op="config.save", revision=0, models=[profile], providers=[]))))
    config = data(sdk.dc_workspace_request(owner, encode(dict(op="config.model", id="fixture", revision=1))))
    config.pop("system_prompt", None)
    with sql:
        sql.execute("INSERT INTO extension_versions(source,package,version,digest,manifest,path,files) "
                    "VALUES('owned','dsh-project-manager','owned','owned','{}',?,'[]')", (str(root),))
        sql.execute("INSERT INTO extension_bindings(source,package,version,enabled,runtime_instance) "
                    "VALUES('owned','dsh-project-manager','owned',1,'owned')")
        for n in range(1, 201):
            call = key(n)
            sql.execute("INSERT INTO extension_calls(id,source,package,version,method,args_hash,status) "
                        "VALUES(?,'owned','dsh-project-manager','owned','http','owned','running')", (call,))
            sql.execute("INSERT INTO extension_native_scopes(call,instance,chat,surface,operation) "
                        "VALUES(?,'owned','chat','','none')", (call,))
            sql.execute("INSERT INTO extension_native_effects(call,sequence,method,args_hash,status) "
                        "VALUES(?,1,'helper.submit','owned','reported')", (call,))
            sql.execute("INSERT INTO extension_requests(id,call,source,package,version,instance,surface,chat) "
                        "VALUES(?,?,'owned','dsh-project-manager','owned','owned','','chat')", (call, call))
            sql.execute("INSERT INTO model_helper_plans(call,model,revision,config,input,session,effort,state) "
                        "VALUES(?,'fixture',1,?,'private-task','chat','','handed_off')", (call, json.dumps(config)))
            if n > 65:
                sql.execute("INSERT INTO model_helper_jobs(id,call,sequence,attempt,tokens,effort,state,text) "
                            "VALUES(?,?,1,1,256,'','reported','private-result')", (key(n+500), call))
    ids = [native(n)["data"]["id"] for n in range(1, 65)]
    assert len(set(ids)) == len(read("helper-list")["helpers"]) == 64
    assert not native(1, input="foreign")["ok"] and not native(2, "cancel", id=ids[0])["ok"]
    check("duplicate at capacity returns original ID", native(1).get("data") == {"id":ids[0]})
    with sql:
        sql.execute("UPDATE model_helper_jobs SET state='running' WHERE call IN (?,?)", (key(1),key(2)))
    assert not read("helper-list")["helpers"]
    worker = sdk.dc_open_agent_worker(owner)
    assert worker
    try:
        hooks = Hooks(None, None, None, Cancelled(lambda _: 1))
        assert not take(sdk.dc_helper_execute(worker, ids[1].encode(), 1, None, C.byref(hooks)))["ok"]
        check("cancelled duplicate claimant cannot stop running peer",
              native(2,"poll",id=ids[1])["data"]["state"] == "running")
        assert not take(sdk.dc_helper_execute(worker, ids[2].encode(), 1, None, None))["ok"]
        assert native(3,"poll",id=ids[2])["data"]["state"] == "queued"
    finally:
        sdk.dc_close(worker)
    check("in-flight cancel remains pending", native(1,"cancel",id=ids[0])["data"]["state"] == "cancel_requested")
    check("finished result remains reported", native(66,"cancel",id=key(566))["data"]["state"] == "reported")
    assert native(65)["error"] == "native_helper_queue_full"
    check("stale cancellation refused", not sdk.dc_helper_cancel(owner, ids[2].encode(), 2))
    assert sdk.dc_helper_cancel(owner, ids[2].encode(), 1)
    check("repeat cancellation refused", not sdk.dc_helper_cancel(owner, ids[2].encode(), 1))
    assert native(65)["ok"]
    check("64 active including pending cancellation, released slot refilled", not read("helper-list")["helpers"])
    assert sdk.dc_helper_cancel(owner, ids[3].encode(), 1)
    check("same sequence cannot become second attempt", not native(66, maxTokens=1600)["ok"])
    assert sdk.dc_helper_cancel(owner, ids[4].encode(), 1)
    check("new sequence can retry reported first attempt", native(66, maxTokens=1600, _sequence=2)["ok"])
    try:
        page = read("helper-history")
    except AssertionError as err:
        print(str(err)[:180])
        check("history available at saturation", False)
    else:
        expected = [r[0] for r in sql.execute("SELECT id FROM model_helper_jobs ORDER BY rowid DESC")]
        # 窗口和 Command 对相同快照只能读到同一份脱敏结果，通用无身份入口不能读历史。
        for query, target in ((dict(op="helpers.history"), {k:v for k,v in page.items() if k!="identity"}),
                              (dict(op="helpers.status", id=expected[0]), page["helpers"][0])):
            raw = encode(query)
            assert data(sdk.dc_read_identity_view(os.fsencode(root), b"local", raw)) == target
            assert not take(sdk.dc_read_identity_view(os.fsencode(root), b"other", raw))["ok"]
            assert not take(sdk.dc_read_view(os.fsencode(root), raw))["ok"]
        check("identity-bound GUI helper history and status match Command", True)
        assert native(67, maxTokens=1600, _sequence=2)["ok"]
        found = []
        while True:
            rows = page["helpers"]
            assert page["identity"] == "local" and 0 < len(rows) <= 64
            assert all(set(r) == {"id","revision","state","model"} for r in rows)
            found.extend(r["id"] for r in rows)
            if not page.get("before"):
                break
            assert page["before"] == found[-1] and len(rows) == 64 and len(found) < len(expected)
            page = read("helper-history", found[-1])
        assert read("helper-show", found[-1])["helper"]["state"] == "reported"
        read("helper-history", "bad", code=64)
        read("helper-history", "f"*32, code=1)
        read("helper-history", user="other", code=69)
        assert read("helper-history", found[-1])["helpers"] == []
        read("--revision", "1", "helper-history", code=64)
        read("helper-history", found[0], found[1], code=64)
        with sql:
            sql.execute("DELETE FROM model_helper_jobs WHERE id=?", (found[-1],))
        read("helper-history", found[-1], code=1)
        check("saturated history, stable cursor despite insert, redaction, identity", found == expected)
    return ids

with tempfile.TemporaryDirectory() as base:
    root = Path(base) / "identity"
    root.mkdir(mode=0o700)
    user = os.fsencode(root)
    catalog = sdk.dc_identity_open(user)
    assert catalog
    try:
        owner = sdk.dc_open(user)
        assert owner and sdk.dc_bind_identity(owner, b"local")
        try:
            with closing(connect(root / "conversations.sqlite")) as sql:
                ids = exercise(root, owner, sql)
        finally:
            sdk.dc_close(owner)
        owner = sdk.dc_open(user)
        assert owner
        try:
            with closing(connect(root / "conversations.sqlite")) as sql:
                states = dict(sql.execute("SELECT id,state FROM model_helper_jobs"))
                check("reopen clears interrupted running and cancelling without replay",
                      states[ids[0]] == states[ids[1]] == "unknown" and states[ids[5]] == "cancelled"
                      and not set(states.values()).intersection({"running","queued","cancel_requested"}))
        finally:
            sdk.dc_close(owner)
    finally:
        sdk.dc_identity_close(catalog)
assert not failures, failures
