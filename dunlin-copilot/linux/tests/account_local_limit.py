"""从真实配置写者、独立只读连接和重开结果验证账号换代。仅使用合成引用。"""
import copy
import ctypes as C
import json
from pathlib import Path
import sys

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
root = Path(sys.argv[2]).resolve()
root.mkdir(mode=0o700)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
    ("dc_confirm_model_deployment", [P, S, C.c_int64, S], P),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("json_tokener_parse", [S], P),
    ("json_object_put", [P], C.c_int),
    ("dc_config_reference_policy", [P, S, C.c_int64, P, P, P, C.POINTER(P), S], C.c_int),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def decode(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


def accepted(reply):
    assert reply["ok"], reply.get("error")
    return reply["data"]


def exercise(kind, endpoint, protocol):
    directory = root / kind
    directory.mkdir(mode=0o700)
    path = str(directory).encode()
    store = lib.dc_open(path)
    assert store

    def call(op, **body):
        return decode(lib.dc_workspace_request(store, json.dumps(dict(body, op=op)).encode()))

    def disk():
        return accepted(decode(lib.dc_read_view(path, b'{"op":"config.list"}')))

    def save(registry):
        result = accepted(call("config.save", **registry))
        assert result["revision"] == registry["revision"] + 1 and disk() == result
        return result

    def rotate(registry):
        draft = copy.deepcopy(registry)
        for row in draft["models"] + draft["providers"]:
            row.update(credentialID="next-reference", credentialRevision=4)
        draft["models"][0]["retainLocalContextLimit"] = 8192
        return draft

    def reject(draft, old, why):
        reply = call("config.save", **draft)
        assert not reply["ok"] and reply["error"] == why, (kind, why, reply.get("error"))
        assert disk() == old and accepted(call("config.list")) == old

    def preview(registry, window, available):
        view = accepted(call("chats.model.preview", chat="limits", target="legacy",
                             revision=registry["revision"]))
        assert (view["contextSelected"], view["inputBudget"]) == (window, available)

    def authority(registry, expected):
        # 直接检验建议引擎的权威来源。仅 DeepSeek 的官方账号路线允许使用参考价。
        model = registry["models"][0]
        draft = lib.json_tokener_parse(b'{"modelLimit":8192,"deploymentLimit":0,"selectedLimit":0,'
                                       b'"outputLimit":0,"requestedOutput":256,"reserve":512}')
        assert draft
        try:
            bindings = P()
            caps = (C.c_uint64 * 7)()
            result = lib.dc_config_reference_policy(store, model["id"].encode(), registry["revision"],
                                                     draft, caps, C.byref(C.c_uint64()), C.byref(bindings),
                                                     C.create_string_buffer(65))
            assert result == expected and bool(bindings) == bool(expected)
            if expected:
                assert caps[0] == 0 and caps[1] == 4096
            lib.json_object_put(bindings)
        finally:
            lib.json_object_put(draft)

    try:
        route = dict(authentication=kind, endpoint=endpoint, protocolName=protocol,
                     credentialID="plan-reference", credentialRevision=3)
        provider = dict(route, id=kind, name="account", routeID="alias")
        profile = dict(route, id="legacy", name="local", model="synthetic", providerID=kind,
                       maxOutput=256, contextLimit=8192, chatVisible=True)
        old = save(dict(providers=[provider], models=[profile], revision=0))
        assert old["models"] == [profile]
        original = rotate(old)
        kept = save(original)
        assert kept["models"] == [dict(profile, credentialID="next-reference", credentialRevision=4)]
        assert kept["providers"] == original["providers"]
        reject(original, kept, "configuration_revision_conflict")
        cfg = accepted(call("config.model", id="legacy", revision=kept["revision"]))
        assert cfg["desktop_credential_id"] == "next-reference" and cfg["desktop_credential_revision"] == 4
        assert "desktop_context_advice" not in cfg and "capabilitiesRecord" not in cfg
        authority(kept, 0)
        lib.dc_close(store)
        store = lib.dc_open(path)
        assert store and accepted(call("config.list")) == kept
        unchanged = save(kept)
        assert unchanged["models"] == kept["models"]
        assert lib.dc_add_chat(store, b"limits", b"limits", b"")
        preview(unchanged, 8192, 8192 - 256 - 512)
        constrained = copy.deepcopy(unchanged)
        constrained["models"][0].update(deploymentLimit=4096, contextSource="explicit-deployment")
        smaller = save(constrained)
        preview(smaller, 4096, 4096 - 256 - 512)
        above = copy.deepcopy(smaller)
        above["models"][0].update(contextBudget=4097)
        reject(above, smaller, "configuration_invalid")
        unchanged["revision"] = smaller["revision"]
        unchanged = save(unchanged)
        # 较小的实际目录限制必须生效，普通写入不能重新声称保留旧值。
        catalog = accepted(call("config.capabilities", id="legacy", revision=unchanged["revision"],
                                contextLimit=3072, inputLimit=2048, outputLimit=128,
                                source="provider-model-inventory"))
        row = catalog["models"][0]
        assert (row["contextLimit"], row["inputLimit"], row["maxOutput"]) == (3072, 2048, 128)
        assert "capabilitiesRecord" not in row and disk() == catalog
        preview(catalog, 3072, 2048 - 512)
        changed = copy.deepcopy(catalog)
        for item in changed["providers"] + changed["models"]:
            item.update(credentialID="last-reference", credentialRevision=5)
        cleared = save(changed)
        assert not set(cleared["models"][0]).intersection({"contextLimit", "inputLimit", "advertisedOutputLimit"})
        print("PASS", kind, "same=stable revision=3->4 scoped=8192 restart=match catalog=3072/2048/128")

        # 重新加入同一行，负例使用同一旧快照，逐一证明拒绝后版本和磁盘完全不变。
        old = save(dict(providers=[provider], models=[dict(profile, id="new")], revision=cleared["revision"]))
        cases = [
            ({"credentialID": "plan-reference"}, {}), ({"credentialRevision": 3}, {}),
            ({"credentialRevision": 2}, {}), ({"credentialRevision": 5}, {}),
            ({"authentication": "bearer"}, {}), ({"keyEnvironment": "OTHER"}, {}),
            ({"endpoint": endpoint + "/"}, {}), ({}, {"model": "changed"}),
            ({}, {"providerID": "elsewhere"}), ({}, {"contextLimit": 12288}),
            ({}, {"contextReserve": 0}), ({}, {"maxOutput": 64}), ({}, {"inputLimit": 1000}),
            ({}, {"contextSource": "explicit-deployment"}), ({}, {"deploymentLimit": 2048}),
            ({}, {"contextBudget": 4096}), ({}, {"id": "different"}),
        ]
        for shared, model in cases:
            draft = rotate(old)
            for item in draft["models"] + draft["providers"]:
                item.update(shared)
            draft["models"][0].update(model)
            reject(draft, old, "configuration_invalid")
        for invalid in [None, True, 0, 4096, "8192", 8192.0, 2**63 - 1]:
            draft = rotate(old)
            draft["models"][0]["retainLocalContextLimit"] = invalid
            reject(draft, old, "configuration_invalid")
        # 超出有符号 64 位的整数在到达配置写者前就必须被 JSON 解析器拒绝。
        draft = rotate(old)
        draft["models"][0]["retainLocalContextLimit"] = 2**63
        reject(draft, old, "invalid_json")
        draft = rotate(old)
        draft["providers"][0]["routeID"] = "different"
        reject(draft, old, "configuration_invalid")
        # 不发出保留请求时，沿用原有换代清除语义。
        draft = rotate(old)
        del draft["models"][0]["retainLocalContextLimit"]
        baseline = save(draft)
        assert "contextLimit" not in baseline["models"][0]
        print("PASS", kind, "invalid=%d unchanged=yes ordinary=cleared" % (len(cases) + 9))

        sources = [{"contextSource": "服务模型目录声明"}, {"contextSource": "provider-model-inventory"},
                   {"contextSource": "导入配置声明（尚未联调核验）"}, {"inputLimit": 4096},
                   {"advertisedOutputLimit": 1024}, {"outputLimit": 1024}, {"inputModalities": ["text"]},
                   {"contextBudget": 4096}, {"deploymentLimit": 4096, "contextSource": "explicit-deployment"}]
        for n, fields in enumerate(sources):
            row = dict(profile, id="row%d" % n, **fields)
            snapshot = save(dict(providers=[provider], models=[row], revision=disk()["revision"]))
            reject(rotate(snapshot), snapshot, "configuration_invalid")
            stripped = rotate(snapshot)
            for key in fields:
                stripped["models"][0].pop(key)
            reject(stripped, snapshot, "configuration_invalid")
        confirmed = accepted(decode(lib.dc_confirm_model_deployment(
            store, row["id"].encode(), snapshot["revision"], b'{"contextLimit":4096,"outputLimit":0}')))
        assert "deploymentCapabilitiesRecord" in confirmed["models"][0]
        authority(confirmed, int(kind == "deepseek-account"))
        reject(rotate(confirmed), confirmed, "configuration_invalid")
        print("PASS", kind, "mixed_or_sourced=%d confirmed=blocked disk=match" % (2 * len(sources)))
        print("PASS", kind, "advice_authority=absent budgets=7424/3328/1536 above_deployment=refused")
    finally:
        lib.dc_close(store)


for account in [("kimi-account", "https://api.kimi.com/coding/v1", "chat"),
                ("chatgpt-account", "https://api.openai.com/v1", "responses"),
                ("deepseek-account", "https://api.deepseek.com/anthropic", "anthropic")]:
    exercise(*account)
