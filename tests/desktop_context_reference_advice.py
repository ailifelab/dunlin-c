"""Deterministic production Desktop RPC tests on an isolated macOS store."""
import ctypes as C
import json
import pathlib
import sqlite3
import sys

library, state = map(pathlib.Path, sys.argv[1:3])
case = sys.argv[3]
assert case in {"roundtrip", "strategy", "input"}
state.mkdir(mode=0o700)
lib = C.CDLL(str(library.resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int64
for name, args, result in (
    ("dc_open", [S], P),
    ("dc_close", [P], None),
    ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_workspace_request", [P, S], P),
    ("dc_confirm_model_deployment", [P, S, I, S], P),
    ("dc_observe_model_reference_price", [P, S, I, S], P),
    ("dc_read_model_reference_price", [P, S, I], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result


def payload(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


def decode(pointer):
    assert pointer, "desktop returned no response"
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


def request(**value):
    return decode(lib.dc_workspace_request(store, payload(value)))


def success(reply):
    assert reply["ok"], reply
    return reply.get("data")


def require_advice(preview):
    result = success(request(**preview))
    advice = result["referenceAdvice"]
    assert advice["available"], (advice, result.get("targetView"))
    return advice


model_id = "owned-model"
chat = "owned-context"
provider = dict(
    id="deepseek-account", name="Owned provider",
    endpoint="https://api.deepseek.com/anthropic", protocolName="anthropic",
    authentication="deepseek-account", credentialID="unused-owned-reference",
    credentialRevision=1,
)
model = dict(
    provider, providerID=provider["id"], id=model_id, name="Owned context",
    model="deepseek-flash", maxOutput=128, deploymentLimit=32768,
    outputLimit=4096, contextReserve=128, contextBudget=16384,
)
if case == "strategy":
    model["compactionStrategy"] = "recent"
elif case == "input":
    model["inputLimit"] = 4096
# Deterministic observation used at the trusted host seam. Network/catalog
# authenticity is verified by the native observer, outside this RPC test.
obs = dict(
    schemaVersion=1, sourceURL="https://models.dev/api.json",
    provider="deepseek", api="https://api.deepseek.com", model="deepseek-flash",
    inputRate="0.15", catalogSHA256="a" * 64,
)
store = lib.dc_open(str(state.resolve()).encode())
assert store
try:
    rev = success(request(op="config.save", revision=0, models=[model], providers=[provider]))["revision"]
    success(decode(lib.dc_confirm_model_deployment(
        store, model_id.encode(), rev, payload(dict(contextLimit=32768, outputLimit=4096)))))
    rev = success(request(op="config.list"))["revision"]
    project = state.with_name(state.name + "-project").resolve()
    project.mkdir(mode=0o700)
    success(request(op="projects.create", id="owned-project", name="Owned advice workspace",
                    path=str(project), instructions="", model=model_id, policy="noTools", context=[]))
    assert lib.dc_add_chat(store, chat.encode(), b"Owned advice roundtrip", str(project).encode())
    success(request(op="chats.update", id=chat, field="model", value=model_id))
    quote = success(decode(lib.dc_observe_model_reference_price(store, model_id.encode(), rev, payload(obs))))
    assert quote["inputRate"] == obs["inputRate"] and quote["sourceURL"] == obs["sourceURL"]
    db = state / "conversations.sqlite"
    proof = sqlite3.connect(db.resolve().as_uri() + "?mode=ro", uri=True)
    try:
        [binding] = proof.execute(
            "SELECT binding FROM configuration_reference_quotes WHERE model=?", (model_id,)).fetchone()
    finally:
        proof.close()
    assert json.loads(binding)["catalogSHA256"] == obs["catalogSHA256"]
    assert success(request(op="config.list"))["revision"] == rev
    preview = dict(
        op="context.preview", chat=chat, model=model_id, revision=rev, input="Gather local notes.",
        context=dict(modelLimit=0, deploymentLimit=32768, selectedLimit=model["contextBudget"],
                     outputLimit=4096, requestedOutput=128, reserve=128, strategy="recent",
                     automatic=True, threshold=0.8, retainTurns=2, summaryOutput=128,
                     shortenToolOutput=False, omitHistoryImages=False),
        projectContext=[], ptcOnly=False, inboxAutoTurn=False, knowledge=dict(memory=False, rag=False),
        referencePrice=quote["id"])
    if case == "input":
        preview["context"]["inputLimit"] = 8192
        short = require_advice(preview)
        assert short["maximumInput"] <= 8192
        preview["input"] = "Capture this relevant material. " * 410
        # macOS 切换为无工具短提示后，旧样本已能容纳。保留原输入作正例，
        # 用同一服务和相同计量算法验证更长草稿确实越过已保存的输入上限。
        if sys.platform == "darwin":
            # 自动策略还须低于 80% 触发线。单独测量关闭自动策略时的硬上限，
            # 原来的自动策略和输入上限始终不变。
            fitting = success(request(**dict(preview, context=dict(preview["context"], automatic=False))))
            assert fitting["canFit"] and fitting["fullInput"] < short["maximumInput"] == 4096 - 128, fitting
            assert fitting["referenceAdvice"]["available"] and fitting["toolCount"] == 0, fitting
            regular = success(request(**preview))
            assert regular["canFit"] and regular["fullInput"] == fitting["fullInput"]
            assert regular["fullInput"] >= short["maximumInput"] * preview["context"]["threshold"]
            assert not regular["referenceAdvice"]["available"]
            assert regular["referenceAdvice"]["reason"] == "confirmed_capacity_insufficient_for_strategy"
            preview["input"] = "Capture this relevant material. " * 620
        measured = success(request(**preview))
        advice = measured["referenceAdvice"]
        if sys.platform == "darwin":
            assert fitting["measure"] == measured["measure"] and fitting["scope"] == measured["scope"]
            assert measured["fullInput"] - fitting["fullInput"] == (620 - 410) * 32 // 4
            print("input_limit", short["maximumInput"], "410", fitting["fullInput"],
                  "620", measured["fullInput"], "reason", advice["reason"], flush=True)
        assert measured["fullInput"] > 4096 and measured["fullInput"] < 8000, measured
        assert short["maximumInput"] == 4096 - 128 and not advice["available"], (
            "Advice used capacity above the saved input limit")
        assert advice["reason"] == "confirmed_capacity_insufficient_for_strategy", advice
        preview["input"] = "Gather local notes."
        del preview["context"]["inputLimit"]
        assert require_advice(preview)["maximumInput"] == 4096 - 128
        preview["context"]["inputLimit"] = 2048
        assert require_advice(preview)["maximumInput"] == 2048 - 128
    elif case == "strategy":
        result = require_advice(preview)
        candidate = dict(model, contextBudget=result["selectedWindow"])
        candidate.pop("compactionStrategy")
        application = dict(model=model_id, previewRequest=payload(preview).decode(),
                           expectedFingerprint=result["fingerprint"], selectedWindow=result["selectedWindow"])
        response = request(op="config.save", revision=rev, models=[candidate], providers=[provider],
                           contextAdviceApplication=application)
        assert not response["ok"] and response["error"] == "configuration_advice_stale", (
            "Applying advice removed its explicit strategy binding")
        assert success(request(op="config.list"))["revision"] == rev
        retained = dict(candidate, compactionStrategy="recent")
        accepted = success(request(op="config.save", revision=rev, models=[retained],
                                   providers=[provider], contextAdviceApplication=application))
        assert accepted["models"][0]["contextAdviceReceipt"]["fingerprint"] == result["fingerprint"]
        rev = accepted["revision"]
        manual = success(request(op="config.save", revision=rev, models=[candidate], providers=[provider]))
        assert manual["revision"] == rev + 1 and not manual["models"][0].get("compactionStrategy")

    else:
        result = require_advice(preview)
        print(json.dumps({k: result[k] for k in (
            "selectedWindow", "minimumCandidate", "maximumCandidate", "minimumCharge", "maximumCharge", "fingerprint")}), flush=True)
        assert result["minimumCandidate"] == result["selectedWindow"] < result["maximumCandidate"]
        assert result["maximumCandidate"] == 32768

        def application():
            return dict(model=model_id, previewRequest=payload(preview).decode(),
                        expectedFingerprint=result["fingerprint"], selectedWindow=result["selectedWindow"])

        candidate = dict(model, contextBudget=result["selectedWindow"])
        bad = dict(application(), expectedFingerprint="0" * 64)
        rejected = request(op="config.save", revision=rev, models=[candidate], providers=[provider],
                           contextAdviceApplication=bad)
        assert not rejected["ok"] and rejected["error"] == "configuration_advice_stale", rejected
        assert success(request(op="config.list"))["revision"] == rev
        # A failed receipt must roll back the registry update in the same transaction.
        original = success(request(op="config.list"))
        fault = sqlite3.connect(db, isolation_level=None)
        try:
            fault.execute("CREATE TRIGGER reject_receipt BEFORE INSERT ON configuration_context_advice "
                          "BEGIN SELECT RAISE(ABORT, 'receipt write failed'); END")
            failed = request(op="config.save", revision=rev, models=[candidate], providers=[provider],
                             contextAdviceApplication=application())
            assert not failed["ok"] and failed["error"] == "configuration_advice_stale", failed
            assert success(request(op="config.list")) == original
            assert fault.execute("SELECT count(*) FROM configuration_context_advice").fetchone() == (0,)
            fault.execute("DROP TRIGGER reject_receipt")
        finally:
            fault.close()
        saved = success(request(op="config.save", revision=rev, models=[candidate], providers=[provider],
                                contextAdviceApplication=application()))
        rev = saved["revision"]
        receipt = saved["models"][0]["contextAdviceReceipt"]
        assert receipt["fingerprint"] == result["fingerprint"]
        assert receipt["selectedWindow"] == candidate["contextBudget"]
        assert "previewRequest" not in receipt and "_dataVersion" not in receipt
        lib.dc_close(store)
        store = lib.dc_open(str(state.resolve()).encode())
        assert store
        cached = success(decode(lib.dc_read_model_reference_price(store, model_id.encode(), rev)))
        assert cached == quote
        assert success(request(op="config.list"))["revision"] == rev
        assert success(request(op="config.list"))["models"][0]["contextAdviceReceipt"] == receipt
        next_config = success(request(op="config.model", id=model_id, revision=rev))
        assert next_config["desktop_context_advice"] == receipt
        manual = success(request(op="config.save", revision=rev, providers=[provider],
                                 models=[dict(candidate, contextBudget=16384, contextAdviceReceipt=receipt)]))
        assert not manual["models"][0].get("contextAdviceReceipt")
        rebound = success(request(
            op="config.save", revision=manual["revision"],
            providers=[dict(provider, credentialRevision=2)],
            models=[dict(model, credentialRevision=2)]))
        stale = decode(lib.dc_read_model_reference_price(store, model_id.encode(), rebound["revision"]))
        assert not stale["ok"] and stale["error"] == "reference_price_unavailable", stale
    print(f"PASS desktop reference advice: {case}")
finally:
    if store:
        lib.dc_close(store)
