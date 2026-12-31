"""隔离身份下，以真实 Command、SDK、终端和回环服务核对模型配置与副作用。"""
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
from desktop_fixture_sqlite import connect as fixture_connect, isolated_sqlite

cli, library = (str(Path(x).resolve()) for x in sys.argv[1:3])
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
        ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None), ("dc_bind_identity", [P, S], I),
        ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
        ("dc_confirm_model_deployment", [P, S, C.c_int64, S], P),
        ("dc_observe_model_reference_price", [P, S, C.c_int64, S], P),
        ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
        ("dc_identity_request", [P, S], P), ("dc_add_chat", [P, S, S, S], I)):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result

private = (b"PRIVATE_", b"private-route", b"secret-reference", b"credentialID", b"credentialRevision",
           b"keyEnvironment", b"capabilitiesRecord", b"deploymentCapabilitiesRecord", b"deploymentID",
           b"modelRevision", b"tokenizerRevision", b"api_key", b"systemPrompt", b"chatTemplate")


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def decode(pointer):
    assert pointer
    try:
        result = json.loads(C.string_at(pointer))
    finally:
        sdk.dc_free(pointer)
    assert result["ok"], result.get("error")
    return result.get("data")


@contextmanager
def writer(root):
    catalog = sdk.dc_identity_open(os.fsencode(root))
    assert catalog
    store = None
    try:
        store = sdk.dc_open(os.fsencode(root))
        assert store
        yield catalog, store
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def request(store, op, **fields):
    return decode(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))


def registry(root):
    return decode(sdk.dc_read_view(os.fsencode(root), b'{"op":"config.list"}'))


def seed(root, endpoint="http://127.0.0.1:9/v1"):
    root.mkdir(mode=0o700)
    route = dict(authentication="bearer", credentialID="secret-reference", credentialRevision=7,
                 keyEnvironment="PRIVATE_KEY", protocolName="chat", endpoint="http://127.0.0.1:9/private-route")
    owned = dict(route, id="p", name="合成凭据", routeID="alias", testModel="first",
                 retryPolicy=dict(mode="normal", maxRetries=2, backoff=dict(jitterRatio=0.2)))
    local = dict(endpoint=endpoint, authentication="none", protocolName="chat")
    provider = dict(local, id="localapi", name="回环", routeID="local-route", testModel="fixture")
    pair = [dict(route, id="m"+str(i), name="模型"+str(i), providerID="p", model=wire,
                 contextLimit=8192, inputLimit=6144, maxOutput=512, systemPrompt="PRIVATE_PROMPT",
                 chatTemplate="PRIVATE_TEMPLATE", chatVisible=i == 0, reasoningCapabilities=["levels"],
                 reasoningEffort="low", thinkingToggleSupported=True, inputModalities=["text", "image"])
            for i, wire in enumerate(("first", "second"))]
    row = dict(local, id="f", model="fixture", name="服务观察", maxOutput=512, providerID="localapi")
    legacy = dict(local, id="solo", model="independent", name="独立", maxOutput=256, providerID="")
    with writer(root) as (_, store):
        saved = request(store, "config.save", models=pair+[row, legacy], providers=[owned, provider], revision=0)
        work = root.parent / (root.name+"-work")
        work.mkdir(mode=0o700)
        assert sdk.dc_add_chat(store, b"chat", b"Chat", os.fsencode(work))
        request(store, "chats.update", id="chat", field="model", value="m0")
        request(store, "chats.update", id="chat", field="draft", value="PRIVATE_DRAFT")
    assert saved == registry(root)
    return saved


def command(root, args, rev=None, principal="local"):
    return ([cli, "--desktop-data", str(root), "--json"] + (["--identity", principal] if principal else []) +
            (["--revision", str(rev)] if rev is not None else []) + list(args))


def checked(proc, stdout, stderr, code, label):
    for sentinel in private:
        assert sentinel not in stdout+stderr, (label, "private field in reply", sentinel)
    assert b"http://" not in stdout and b"https://" not in stdout, label
    assert proc.returncode == code, (label, proc.returncode, code, stdout[:240], stderr[:180])
    assert stdout.endswith(b"\n") and stdout.count(b"\n") == 1, (label, stdout[:180], stderr[:100])
    obj = json.loads(stdout)
    if code:
        assert obj["status"] == "error" and obj["text"], (label, obj)
    else:
        assert obj["identity"] == "local" and type(obj["revision"]) is int
    return obj


def call(root, *args, rev=None, code=0, body=b"", principal="local"):
    proc = subprocess.run(command(root, args, rev, principal), cwd=str(root.parent), timeout=18,
                          input=body, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return checked(proc, proc.stdout, proc.stderr, code, args[0])


def terminal(root, rev, *args, answer=None, code=0, during=None, marker=None, ui_language="en-US"):
    # 只回应本夹具创建的配置变更和显式回环探测。严禁进入模型工具提案或任务审批。
    assert args[0] in {"model-update", "model-remove", "provider-update", "provider-remove", "profile-probe",
                       "profile-default-set", "profile-default-clear", "profile-import",
                       "profile-confirm", "profile-add-batch", "profile-advice-apply"}
    master, slave = pty.openpty()
    proc = subprocess.Popen(command(root, args, rev), cwd=str(root.parent), stdin=slave, stderr=slave,
                            stdout=subprocess.PIPE)
    os.close(slave)
    try:
        prompt = b""
        if answer is not None:
            deadline = time.monotonic()+12
            while b"[y/N]" not in prompt:
                assert time.monotonic() < deadline and proc.poll() is None, (args[0], proc.poll(), prompt[:200])
                if select.select([master], [], [], 0.2)[0]:
                    prompt += os.read(master, 4096)
            identity_label = {"en-US": "Identity local", "en-GB": "Identity local", "en-AU": "Identity local",
                              "es": "Identidad local", "zh-Hans": "身份 local", "zh-Hant": "身分 local"}
            assert identity_label[ui_language].encode() in prompt and args[0].encode() in prompt
            assert not any(x in prompt for x in (b"PRIVATE_", b"private-route", b"secret-reference"))
            assert b"systemPrompt" not in prompt and b"chatTemplate" not in prompt
            if marker:
                assert marker in prompt, (marker, prompt[:220])
            if during:
                during()
            os.write(master, answer)
        stdout = proc.communicate(timeout=18)[0]
        return checked(proc, stdout, b"", code, args[0])
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)


def basic(root):
    original = seed(root)
    help_text = subprocess.check_output([cli, "help"], cwd=str(root.parent), timeout=12)
    assert b"profile-pricing MODEL" in help_text and b"per million input tokens" in help_text
    assert b"system-prompt|chat-template" in help_text and b"model-add-batch" in help_text
    assert b"systemPrompt" not in help_text and b"chatTemplate" not in help_text
    with writer(root) as (_, store):
        view = call(root, "profile-provider", "p")
        assert view == dict(identity="local", revision=1, provider=dict(
            id="p", name="合成凭据", routeID="alias", protocolName="chat", authentication="bearer",
            testModel="first", retryPolicy="normal"))
        detail = call(root, "profile-capabilities", "m0")["profile"]
        assert detail["hasPrompt"] and detail["hasTemplate"] and not detail["serviceObserved"]
        assert not call(root, "profile-default")["available"]
        call(root, "model-update", "m0", "temperature", "0.4", rev=1, code=69)
        assert request(store, "config.list") == original
    call(root, "profile-provider", "p", principal=None, code=64)
    call(root, "profile-provider", "p", principal="other", code=69)
    call(root, "profile-provider", "p", rev=1, code=64)
    call(root, "profile-provider", "alias", code=1)
    call(root, "profile-capabilities", "absent", code=1)
    call(root, "model-update", "m0", "temperature", "2", code=64)
    call(root, "model-update", "m0", "temperature", "2", rev=0, code=69)
    call(root, "profile-unrecognized", code=64)
    call(root, "--stdin", "profile-capabilities", "m0", code=64, body=b"PRIVATE_BAD")
    call(root, "--permissions", "agent", "profile-default", code=64)
    for key, value in [("op", "config.save"), ("sql", "PRIVATE_BAD"), ("credentialID", "PRIVATE_KEY"),
                       ("providerID", "localapi"), ("credentialRevision", "8"), ("keyEnvironment", "PRIVATE_KEY"),
                       ("contextLimit", "9000"), ("inputLimit", "4000"), ("advertisedOutputLimit", "2048"),
                       ("deploymentCapabilitiesRecord", "{}"), ("reasoningCapabilities", "high,high"),
                       ("contextSource", "service_reported"), ("reasoningCapabilities", "unknown"),
                       ("temperature", "-1"), ("temperature", "2.1"), ("temperature", "NaN"),
                       ("temperature", "0.2x"), ("maxRounds", "4294967296"), ("contextReserve", "-1"),
                       ("taskTimeoutMs", "3600001"), ("requestTimeoutMs", "0"), ("toolTimeoutMs", "0"),
                       ("systemPrompt", "PRIVATE_ARG"), ("chatTemplate", "PRIVATE_ARG"), ("name", "bad\nname"),
                       ("chatVisible", "1"), ("inputModalities", "image")]:
        call(root, "model-update", "m0", key, value, rev=1, code=64)
    for key, value in [("endpoint", "https://user:PRIVATE_BAD@example.com"), ("endpoint", "http://example.org/?q=x"),
                       ("protocolName", "unsupported"), ("routeID", "a.b"), ("apiKey", "PRIVATE_BAD"),
                       ("authentication", "chatgpt-account"), ("retryPolicy", '{"mode":"always"}')]:
        call(root, "provider-update", "p", key, value, rev=1, code=64)
    call(root, "model-update", "m0", "name", "可选", "name", "重复键", rev=1, code=64)
    call(root, "model-update", "m0", "name", "second", rev=1, code=1)
    call(root, "model-update", "m0", "contextBudget", "512", rev=1, code=1)
    call(root, "model-update", "m0", "reasoningEffort", "xhigh", rev=1, code=1)
    call(root, "profile-batch", "p", "m0,m0", "maxOutput", "256", rev=1, code=64)
    call(root, "profile-batch", "p", "m0,f", "maxOutput", "256", rev=1, code=1)
    call(root, "profile-batch", "p", "m0,m1", "maxOutput", "8000", rev=1, code=1)
    for args in [("provider-update", "p", "routeID", "new"), ("provider-remove", "p"), ("model-remove", "m0"),
                 ("profile-probe", "f"), ("model-update", "m0", "model", "new"),
                 ("model-update", "m0", "inputModalities", "text,image")]:
        call(root, *args, body=b"yes\n", rev=1, code=64)
    assert registry(root) == original
    print("PASS read-only public views under both leases, invalid/foreign/stale/ambiguous values, no piped confirmation")

    values = dict(name="新名称", maxRounds=4294967295, taskTimeoutMs=0, requestTimeoutMs=3600000, toolTimeoutMs=1,
                  contextReserve=256, deploymentLimit=7000, outputLimit=3000, contextBudget=5000,
                  contextPlanningInputLimit=3000, compactionStrategy="recent", temperature=0.6,
                  reasoningEffort="high", chatVisible=True)
    fields = [part for key, val in values.items() for part in (key, str(val).lower() if isinstance(val, bool) else str(val))]
    assert call(root, "model-update", "m0", *fields, rev=1) == dict(identity="local", revision=2, id="m0")
    before = registry(root)
    assert before["models"][0] == dict(original["models"][0], **values, enableThinking=True)
    assert before["models"][1:] == original["models"][1:] and before["providers"] == original["providers"]
    result = call(root, "profile-batch", "p", "m1,m0", "maxOutput", "1024", "contextBudget", "4200",
                  "reasoningEffort", "thinking-off", rev=2)
    assert result == dict(identity="local", revision=3, ids=["m1", "m0"], providerID="p")
    saved = registry(root)
    for old, new in zip(before["models"][:2], saved["models"][:2]):
        expected = dict(old, maxOutput=1024, contextBudget=4200, enableThinking=False)
        del expected["reasoningEffort"]
        assert new == expected
    assert saved["models"][2:] == before["models"][2:]
    assert call(root, "model-update", "m0", "reasoningCapabilities", "levels,xhigh", "reasoningEffort", "xhigh",
                "temperature", "default", "maxRounds", "default", "contextReserve", "default", rev=3)["revision"] == 4
    changed = registry(root)["models"][0]
    assert changed["reasoningCapabilities"] == ["levels", "xhigh"] and changed["reasoningEffort"] == "xhigh"
    assert not set(changed).intersection(("temperature", "maxRounds", "contextReserve", "contextBudget"))
    assert call(root, "model", "alias", "first")["profile"]["id"] == "m0"
    print("PASS typed multi-field edits, atomic selected-model updates, unselected peers, defaults and real registry guards")


def routes(root):
    before = seed(root)
    for response in (b"\n", b"n\n", b"yes please\n"):
        terminal(root, 1, "provider-update", "p", "routeID", "new", answer=response, code=1)
    terminal(root, 1, "model-update", "m0", "model", "second", code=1)
    terminal(root, 1, "model-update", "m0", "endpoint", "http://127.0.0.1:9/v2", code=1)
    terminal(root, 1, "provider-update", "p", "routeID", "localapi", code=1)
    terminal(root, 1, "provider-update", "localapi", "authentication", "bearer", code=1)
    assert registry(root) == before
    assert terminal(root, 1, "provider-update", "p", "routeID", "new", "testModel", "second",
                    answer=b"yes\n", marker=b"alias -> new")["revision"] == 2
    after = registry(root)
    assert after["models"] == before["models"]
    assert after["providers"] == [dict(before["providers"][0], routeID="new", testModel="second"),
                                  before["providers"][1]]
    assert call(root, "model", "new", "first")["profile"]["id"] == "m0"
    call(root, "model", "alias", "first", code=1)
    call(root, "provider-update", "p", "name", "工作", "retryPolicy", "off", rev=2)
    assert registry(root)["providers"][0] == dict(after["providers"][0], name="工作", retryPolicy="off")
    terminal(root, 3, "provider-update", "p", "retryPolicy", "always", answer=b"y\n")
    assert registry(root)["providers"][0]["retryPolicy"] == {"mode": "always"}
    call(root, "provider-update", "p", "retryPolicy", "automatic", rev=4)
    assert "retryPolicy" not in registry(root)["providers"][0]
    target = "http://127.0.0.1:10/v2"
    change = ("provider-update", "p", "endpoint", target, "protocolName", "responses", "authentication", "auto")
    terminal(root, 5, *change, answer=b"n\n", marker=b"127.0.0.1:10", code=1)
    assert registry(root)["revision"] == 5
    terminal(root, 5, *change, answer=b"y\n", marker=b"history")
    saved = registry(root)
    assert saved["revision"] == 6 and saved["providers"][0]["routeID"] == "new"
    for item in [saved["providers"][0], *saved["models"][:2]]:
        assert item["endpoint"] == target and item["protocolName"] == "responses"
        assert item["credentialID"] == "secret-reference" and item["credentialRevision"] == 7
        assert item["keyEnvironment"] == "PRIVATE_KEY" and item["authentication"] == "auto"
    for item in saved["models"][:2]:
        assert item["systemPrompt"] == "PRIVATE_PROMPT" and item["maxOutput"] == 512
        assert not set(item).intersection({"inputLimit", "contextLimit", "reasoningCapabilities",
                                           "reasoningEffort", "inputModalities", "chatTemplate"})
    assert saved["models"][2:] == before["models"][2:]
    assert saved["providers"][1:] == before["providers"][1:]
    terminal(root, 6, "model-update", "m0", "model", "replacement", answer=b"yes\n", marker=b"replacement")
    assert registry(root)["models"][0] == dict(saved["models"][0], model="replacement")
    terminal(root, 7, "model-update", "solo", "endpoint", target, "protocolName", "anthropic", answer=b"y\n")
    assert registry(root)["models"][3] == dict(before["models"][3], endpoint=target, protocolName="anthropic")
    call(root, "model-update", "solo", "temperature", "1", rev=8, code=1)
    terminal(root, 8, "model-update", "m0", "inputModalities", "text,image", answer=b"y\n")
    assert registry(root)["models"][0]["inputModalities"] == ["text", "image"]
    print("PASS typed terminal route review, refusal, alias collision, linked fan-out, capability expiry and saved keys")

    def racing_write():
        with writer(root) as (_, store):
            current = request(store, "config.list")
            current["models"][0]["maxOutput"] = 444
            request(store, "config.save", revision=9, providers=current["providers"], models=current["models"])

    terminal(root, 9, "provider-remove", "p", answer=b"y\n", code=69, during=racing_write)
    assert registry(root)["models"][0]["maxOutput"] == 444
    old = registry(root)
    terminal(root, 10, "model-remove", "m0", answer=b"n\n", code=1)
    assert registry(root) == old
    removed = terminal(root, 10, "model-remove", "m1", answer=b"yes\n")
    assert removed["removedModels"] == ["m1"] and registry(root)["providers"] == old["providers"]
    assert terminal(root, 11, "provider-remove", "p", answer=b"yes\n", marker=b"m0")["removedModels"] == ["m0"]
    assert registry(root)["models"] == old["models"][2:] and registry(root)["providers"] == old["providers"][1:]
    with writer(root) as (_, store):
        assert request(store, "chats.metadata", id="chat") == dict(draft="PRIVATE_DRAFT", model="m0")
    print("PASS no leases while confirming, revision race rejected, exact profile and provider deletion without chat loss")


def defaults(root):
    original = seed(root)
    fresh = call(root, "profile-default")
    first = terminal(root, 1, "profile-default-set", "m0", fresh["etag"], answer=b"y\n")
    assert first == call(root, "profile-default") and first["defaultProfileID"] == "m0" and first["available"]
    assert first["etag"] != fresh["etag"] and first["revision"] == 1
    file = root / ("settings.json" if sys.platform == "darwin" else "linux-settings.ini")
    assert file.stat().st_mode & 0o777 == 0o600
    terminal(root, 1, "profile-default-set", "f", fresh["etag"], code=69)
    terminal(root, 1, "profile-default-set", "m1", first["etag"], code=1)
    terminal(root, 1, "provider-remove", "p", code=1)
    terminal(root, 1, "model-remove", "m0", code=1)
    call(root, "model-update", "m0", "chatVisible", "false", rev=1, code=1)
    if sys.platform == "darwin":
        data = json.loads(file.read_bytes())
        assert data == dict(defaultProfileID="m0", profileID="", theme="system", showReasoning=False)
        data.update(profileID="m0", theme="dark", showReasoning=True, general={"extra": "PRIVATE_LOCAL"})
        del data["defaultProfileID"]
        raw = encode(data)
    else:
        raw = b"[general]\nother=PRIVATE_LOCAL\n[interface]\ntheme=dark\n  default-model = m0\n[trailing]\nkey=value\n"
    file.write_bytes(raw)
    old = call(root, "profile-default")
    assert old["defaultProfileID"] == "m0"
    terminal(root, 1, "profile-default-set", "f", old["etag"], answer=b"n\n", code=1)
    assert file.read_bytes() == raw
    changed = raw.replace(b"dark", b"light")
    terminal(root, 1, "profile-default-set", "f", old["etag"], answer=b"y\n", code=69,
             during=lambda: file.write_bytes(changed))
    assert file.read_bytes() == changed
    result = terminal(root, 1, "profile-default-set", "f", old["etag"], answer=b"y\n")
    assert result == call(root, "profile-default") and result["defaultProfileID"] == "f"
    if sys.platform == "darwin":
        assert json.loads(file.read_bytes()) == dict(data, defaultProfileID="f", theme="light")
    else:
        assert file.read_bytes() == changed.replace(b"= m0", b"= f")
    cleared = terminal(root, 1, "profile-default-clear", result["etag"], answer=b"yes\n")
    assert cleared == call(root, "profile-default") and not cleared["defaultProfileID"] and not cleared["available"]
    shadow = root.parent / "other-settings"
    file.rename(shadow)
    file.symlink_to(shadow)
    snapshot = shadow.read_bytes()
    call(root, "profile-default", code=1)
    terminal(root, 1, "profile-default-set", "m0", cleared["etag"], code=1)
    assert shadow.read_bytes() == snapshot
    file.unlink()
    file.write_bytes(b"invalid input")
    terminal(root, 1, "profile-default-set", "m0", cleared["etag"], code=1)
    assert file.read_bytes() == b"invalid input" and registry(root) == original
    print("PASS GUI default file create, fallback, visible-only CAS, unrelated preference edits, reject bad files and links")


def stdin_and_import(root):
    original = seed(root)
    for key, body in [("systemPrompt", b"PRIVATE_NUL\0bad"), ("chatTemplate", b"a"*4097),
                      ("systemPrompt", b"\xff"), ("systemPrompt", b"a"*65537), ("chatTemplate", b"")]:
        call(root, "--stdin", "model-update", "m0", key, rev=1, code=64, body=body)
    assert registry(root) == original
    text = "PRIVATE_PROMPT 多行\n第二行\n\n"
    call(root, "--stdin", "model-update", "m0", "system-prompt", rev=1, body=text.encode())
    call(root, "--stdin", "model-update", "m0", "chat-template", rev=2, body=b"a"*4096)
    assert registry(root)["models"][0] == dict(original["models"][0], systemPrompt=text, chatTemplate="a"*4096)
    terminal(root, 3, "model-update", "m0", "system-prompt", "default", "systemPrompt", "default", code=64)
    terminal(root, 3, "model-update", "m0", "chat-template", "default", "system-prompt", "default", answer=b"y\n")
    saved = registry(root)
    assert "chatTemplate" not in saved["models"][0] and "systemPrompt" not in saved["models"][0]
    text = ("PRIVATE_LONG"+"t"*65536)[:65536]
    call(root, "--stdin", "model-update", "m0", "systemPrompt", rev=4, body=text.encode())
    before = registry(root)
    assert before["models"][0]["systemPrompt"] == text
    source = b"""providers:
  alias:
    displayName: imported
    baseURL: http://127.0.0.1:9/private-route
    api: openai-completions
    apiKey: PRIVATE_NEVER_SAVE
    apiKeyEnv: PRIVATE_TEST_ENV
    models:
      - id: added
        contextWindow: 32768
        maxTokens: 4096
        input: [text, image]
        reasoning: true
      - id: added-two
        contextWindow: 16384
defaultModel: alias/added
"""
    file = root.parent / "fixture.yaml"
    file.write_bytes(source)
    alias = root.parent / "alias.yaml"
    alias.symlink_to(file)
    for invalid in [b"x: 1\nx: 2", b"!!js bad", b"op: config.save", b"a: &a [1,2]\nb: *a"]:
        call(root, "--stdin", "profile-import-preview", rev=5, body=invalid, code=1)
    call(root, "--stdin", "profile-import-preview", rev=5, body=b"x"*1048577, code=64)
    call(root, "profile-import", str(file), rev=5, body=b"yes\n", code=64)
    terminal(root, 5, "profile-import", str(alias), code=64)
    preview = call(root, "--stdin", "profile-import-preview", rev=5, body=source)
    assert not preview["applied"] and preview["revision"] == 5 and preview["warningCount"] >= 2
    assert len(preview["models"]) == 2 and preview["providers"][0]["routeID"].startswith("alias-imported-")
    terminal(root, 5, "profile-import", str(file), answer=b"n\n", code=1)
    assert registry(root) == before

    def swap():
        # 必须按已展示的计划提交，中途替换文件不改变计划。
        with writer(root) as (_, store):
            assert request(store, "config.list") == before
        file.write_bytes(b"invalid")

    result = terminal(root, 5, "profile-import", str(file), answer=b"yes\n", marker=b"added-two", during=swap)
    assert result["revision"] == 6 and result["applied"]
    saved = registry(root)
    assert saved["models"][:4] == before["models"] and saved["providers"][:2] == before["providers"]
    new = saved["providers"][2]
    assert new["routeID"] == result["providers"][0]["routeID"] and new["routeID"].startswith("alias-imported-")
    assert [m["model"] for m in saved["models"][-2:]] == ["added", "added-two"]
    assert [m["id"] for m in saved["models"][-2:]] == [m["id"] for m in result["models"]]
    assert all(m["providerID"] == new["id"] and "credentialID" not in m for m in saved["models"][-2:])
    assert call(root, "model", new["routeID"], "added")["profile"]["inputModalities"] == ["text", "image"]
    with closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        assert "PRIVATE_NEVER_SAVE" not in "\n".join(db.iterdump())
    print("PASS bounded private UTF-8, template and prompt clear, static preview and exact confirmed two-model import, alias and key isolation")


def protections(root):
    before = seed(root)

    def switch():
        with writer(root) as (catalog, _):
            def change(**args):
                return decode(sdk.dc_identity_request(catalog, encode(args)))
            rows = change(op="create", id="other", name="Other", kind="person", members=[])
            target = next(item for item in rows if item["id"] == "other")
            switch.rows = change(op="select", id="other", epoch=target["epoch"])
            switch.directory = Path(target["directory"])

    terminal(root, 1, "model-remove", "m0", answer=b"y\n", code=69, during=switch)
    call(root, "profile-default", code=69)
    assert before == registry(root)
    with writer(root) as (catalog, _):
        local = next(item for item in switch.rows if item["id"] == "local")
        decode(sdk.dc_identity_request(catalog, encode(dict(op="select", id="local", epoch=local["epoch"]))))
    # 按仓库现有夹具约定，仅在本次新建的实例中注入运行中的聊天状态。
    with writer(root), closing(fixture_connect(root / "conversations.sqlite")) as db:
        db.execute("UPDATE chats SET state=? WHERE id='chat'", (json.dumps(dict(active=True, messages=[])),))
        db.commit()
        assert db.execute("SELECT active,model FROM chat_properties WHERE chat='chat'").fetchone() == (1, "m0")
    assert registry(root) == before
    terminal(root, 1, "model-remove", "m0", answer=b"yes\n", code=1)
    terminal(root, 1, "provider-remove", "p", answer=b"yes\n", code=1)
    assert registry(root) == before
    print("PASS identity changed during review and active model prevent removal, no partial cascade or credential edits")


def races(root):
    saved = seed(root)
    proc = subprocess.Popen(command(root, ("--stdin", "model-update", "m0", "systemPrompt"), 1),
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        proc.stdin.write(b"PRIVATE_TEXT" + b"x"*32768)
        proc.stdin.flush()
        call(root, "model-update", "m0", "name", "另一个写者", rev=1)
        out, err = proc.communicate(timeout=12)
        checked(proc, out, err, 69, "stale-input")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    expected = dict(saved["models"][0], name="另一个写者")
    assert registry(root)["models"][0] == expected
    processes = [subprocess.Popen(command(root, ("model-update", "m0", "name", name), 2),
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) for name in ("甲", "乙")]
    results = [p.communicate(timeout=15) for p in processes]
    assert sorted(p.returncode for p in processes) == [0, 69]
    for child, (out, err) in zip(processes, results):
        checked(child, out, err, child.returncode, "racing write")
    winner = "甲" if processes[0].returncode == 0 else "乙"
    assert registry(root)["revision"] == 3 and registry(root)["models"][0] == dict(expected, name=winner)
    print("PASS no writer held during stdin, stale input rejected, exactly one racing writer committed")


def probes(root):
    requests = []

    class Inventory(http.server.BaseHTTPRequestHandler):
        failure = 0

        def log_message(self, *args):
            pass

        def do_GET(self):
            requests.append((self.command, self.path, "Authorization" in self.headers))
            rows = [dict(id="fixture", context_window=65536, input_token_limit=32768, max_output_tokens=2048,
                         input_modalities=["text", "image"], model_revision="PRIVATE_REVISION",
                         tokenizer_revision="PRIVATE_TOKENIZER"),
                    dict(id="item-a", context_window=8192, input_token_limit=4096, max_output_tokens=512,
                         input_modalities=["text"], reasoning_capabilities=["low", "high", "bogus"]),
                    dict(id="item-b", context_window=12288, input_modalities=["text", "image"])]
            body = encode({"error": "PRIVATE_HTTP"} if self.failure else {"data": rows})
            self.send_response(self.failure or 200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            requests.append((self.command, self.path, True))
            self.send_error(405)

    server = http.server.HTTPServer(("127.0.0.1", 0), Inventory)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        original = seed(root, "http://127.0.0.1:{}/v1".format(server.server_port))
        with writer(root) as (_, store):
            assert sdk.dc_bind_identity(store, b"local")
            assert call(root, "profile-pricing", "f") == dict(
                identity="local", revision=1, profileID="f", kind="input-price-reference",
                actualUsage=False, available=False, reason="reference_price_unavailable")
            assert not requests and request(store, "config.list") == original
        call(root, "model-update", "f", "deploymentLimit", "32768", "outputLimit", "2048",
             "contextBudget", "16384", rev=1)
        assert not call(root, "profile-capabilities", "f")["profile"]["deploymentConfirmed"]
        terminal(root, 2, "profile-confirm", "f", "0", "2048", code=1)
        terminal(root, 2, "profile-confirm", "f", "32768", "2048", answer=b"n\n", code=1)
        confirmation = terminal(root, 2, "profile-confirm", "f", "32768", "2048", answer=b"yes\n",
                                marker=b"32768 context and 2048 output")
        assert confirmation["profile"]["deploymentConfirmed"] and not confirmation["profile"]["serviceObserved"]
        assert confirmation["revision"] == 3 and not requests
        terminal(root, 2, "profile-probe", "f", code=69)
        terminal(root, 3, "profile-probe", "f", answer=b"n\n", code=1)
        assert not requests
        result = terminal(root, 3, "profile-probe", "f", marker=b"catalog", answer=b"yes\n")
        assert result["revision"] == 4 and result["profile"]["serviceObserved"]
        assert result["profile"]["deploymentStale"] and not result["profile"]["deploymentConfirmed"]
        assert result["profile"]["inputModalities"] == ["text", "image"]
        assert (result["profile"]["contextLimit"], result["profile"]["inputLimit"],
                result["profile"]["advertisedOutputLimit"]) == (65536, 32768, 2048)
        assert requests == [("GET", "/v1/models", False)]
        current = registry(root)
        observed = current["models"][2]
        assert observed["capabilitiesRecord"]["source"]["kind"] == "service_reported"
        assert current["models"][:2] == original["models"][:2]
        terminal(root, 4, "model-update", "f", "inputModalities", "text", code=1)
        Inventory.failure = 503
        outage = terminal(root, 4, "profile-probe", "f", answer=b"yes\n", code=1)
        assert "temporar" in outage["text"] and "credential" not in outage["text"]
        assert registry(root) == current and len(requests) == 2
        Inventory.failure = 0
        call(root, "model-update", "f", "name", "改名后", rev=4)
        assert registry(root)["models"][2] == dict(observed, name="改名后")
        terminal(root, 5, "provider-update", "localapi", "routeID", "retained", answer=b"y\n")
        assert registry(root)["models"][2] == dict(observed, name="改名后")
        terminal(root, 6, "profile-confirm", "f", "32768", "2048", answer=b"yes\n")
        current = registry(root)
        assert current["models"][2]["capabilitiesRecord"] == observed["capabilitiesRecord"]
        assert current["models"][2]["deploymentCapabilitiesRecord"]["source"]["kind"] == "deployment_confirmed"
        print("PASS exact deployment review, no unrequested HTTP, bound service and deployment records, HTTP 503, immutable observation")
        batch = ("profile-add-batch", "localapi", "a", "item-a", "选项甲", "4096", "b", "item-b", "选项乙", "128")
        terminal(root, 7, *batch, answer=b"n\n", code=1, marker=b"item-b requested output 128")
        assert len(requests) == 2
        terminal(root, 7, *(batch[:7]+("missing",)+batch[8:]), answer=b"y\n", code=1)
        assert registry(root) == current and len(requests) == 3
        result = terminal(root, 7, *batch, answer=b"yes\n")
        assert result == dict(identity="local", revision=8, providerID="localapi", ids=["a", "b"])
        saved = registry(root)
        assert saved["models"][:4] == current["models"]
        a, b = saved["models"][-2:]
        assert a["maxOutput"] == a["advertisedOutputLimit"] == 512
        assert a["contextLimit"] == 8192 and a["inputLimit"] == 4096
        assert a["reasoningCapabilities"] == ["low", "high"] and a["inputModalities"] == ["text"]
        assert b["maxOutput"] == 128 and b["contextLimit"] == 12288 and b["inputModalities"] == ["text", "image"]
        assert "capabilitiesRecord" not in a and "capabilitiesRecord" not in b
        assert requests == [("GET", "/v1/models", False)]*4
        terminal(root, 8, "model-update", "f", "model", "changed", answer=b"yes\n")
        moved = call(root, "profile-capabilities", "f")["profile"]
        assert moved["serviceStale"] and moved["deploymentStale"]
        assert not moved["serviceObserved"] and not moved["deploymentConfirmed"]
        assert not set(moved).intersection(("contextLimit", "inputLimit", "deploymentLimit", "inputModalities"))
        terminal(root, 9, "model-update", "f", "model", "fixture", answer=b"y\n")
        assert not call(root, "profile-capabilities", "f")["profile"]["serviceObserved"]
        assert len(requests) == 4
        print("PASS catalog-selected batch GET only, missing model rollback, caps and effort hints, old route facts cannot revive")
        current = registry(root)
        for status, word in ((401, "authentication"), (402, "payment"), (403, "access"), (429, "quota")):
            Inventory.failure = status
            failure = terminal(root, 10, "profile-probe", "f", answer=b"y\n", code=1)
            assert str(status) in failure["text"] and word in failure["text"]
        Inventory.failure = 503
        failed_batch = terminal(root, 10, "profile-add-batch", "localapi", "c", "unused", "丙", "120",
                                answer=b"y\n", code=1)
        assert failed_batch["text"] == outage["text"]
        assert registry(root) == current and requests == [("GET", "/v1/models", False)]*9
        print("PASS 401, 402, 403, 429 and 503 distinguished, no retries or key changes, exactly nine local GETs in total")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=4)


def budgets(root):
    original = seed(root)
    with writer(root):
        result = call(root, "profile-budget", "m0", "200", "2048")
        assert result == dict(identity="local", id="m0", revision=1, available=True, canFit=True,
                              minimumWindow=1225, maximumWindow=8192, selectedWindow=8192, outputReserve=512,
                              protocolReserve=512, inputBudget=5632, recommendedWindow=2560)
        assert call(root, "profile-budget", "m0", "5631")["canFit"]
        assert not call(root, "profile-budget", "m0", "5632")["canFit"]
        assert call(root, "profile-budget", "f") == dict(identity="local", id="f", revision=1, available=False)
        call(root, "profile-budget", "m0", "0", "0", code=64)
        call(root, "profile-budget", "m0", "-1", code=64)
        call(root, "profile-advice", "f", "chat", rev=1, principal="other", code=69)
        call(root, "profile-advice", "f", "chat", rev=1, code=69)
    # 未绑定仓库不能借只读查询建立归属。绑定后仍应拒绝不存在的聊天。
    with writer(root) as (_, store):
        assert sdk.dc_bind_identity(store, b"local")
        call(root, "profile-advice", "f", "chat", rev=1, code=1)
    call(root, "profile-advice", "f", "chat", rev=1, code=1)
    assert registry(root) == original
    print("PASS local budget calculations under writer, explicit input allowance, protected floor and unknown caps")


def advice(root):
    # 只在原生接口构造已知来源的测试观察。这里不登录账号，不读取凭据，不连接外部报价源。
    root.mkdir(mode=0o700)
    work = root.parent / "context-project"
    work.mkdir(mode=0o700)
    provider = dict(id="deepseek-account", name="参考服务", endpoint="https://api.deepseek.com/anthropic",
                    protocolName="anthropic", authentication="deepseek-account",
                    credentialID="secret-reference", credentialRevision=1)
    model = dict(provider, id="advised", providerID=provider["id"], model="deepseek-flash", maxOutput=128,
                 deploymentLimit=32768, outputLimit=4096, contextReserve=128, contextBudget=16384,
                 compactionStrategy="recent", contextPlanningInputLimit=12000)
    obs = dict(schemaVersion=1, sourceURL="https://models.dev/api.json", provider="deepseek",
               api="https://api.deepseek.com", model="deepseek-flash", inputRate="0.15", catalogSHA256="a"*64)
    with writer(root) as (_, store):
        request(store, "config.save", revision=0, providers=[provider], models=[model])
        declared = decode(sdk.dc_confirm_model_deployment(store, b"advised", 1,
                                                          encode(dict(contextLimit=32768, outputLimit=4096))))
        request(store, "projects.create", id="proj", name="Project", path=str(work), instructions="",
                model="advised", policy="noTools", context=[])
        assert sdk.dc_add_chat(store, b"topic", b"Topic", os.fsencode(work))
        request(store, "chats.update", id="topic", field="model", value="advised")
        request(store, "chats.update", id="topic", field="draft", value="PRIVATE_DRAFT")
    assert declared["revision"] == 2
    terminal(root, 2, "provider-update", provider["id"], "endpoint", "https://example.org", code=1)
    terminal(root, 2, "profile-probe", "advised", code=1)
    with writer(root) as (_, store):
        assert sdk.dc_bind_identity(store, b"local")
    pricing = ("profile-pricing", "advised")
    missing = dict(identity="local", revision=2, profileID="advised", kind="input-price-reference",
                   actualUsage=False, available=False, reason="reference_price_unavailable")
    assert call(root, *pricing) == missing
    call(root, *pricing, principal=None, code=64)
    call(root, *pricing, principal="other", code=69)
    call(root, *pricing, rev=2, code=64)
    call(root, "--stdin", *pricing, body=encode(obs), code=64)
    call(root, "profile-pricing", code=64)
    call(root, *pricing, "extra", code=64)
    call(root, "profile-pricing", "deepseek-flash", code=1)
    terminal(root, 2, "profile-probe", "advised", answer=b"n\n", code=1, marker=b"no refresh")
    preview = call(root, "profile-advice", "advised", "topic", rev=2)
    assert preview["measure"] == "heuristic-token-estimate" and not preview["adviceAvailable"]
    with writer(root):
        assert call(root, "profile-advice", "advised", "topic", rev=2) == preview
    assert preview["maximumWindow"] == 32768 and preview["canFit"]
    assert preview["minimumWindow"] == preview["protectedInput"] + preview["protocolReserve"] + preview["outputReserve"] + 1
    with writer(root) as (_, store):
        quote = decode(sdk.dc_observe_model_reference_price(store, b"advised", 2, encode(obs)))
        assert quote["inputRate"] == "0.15"
        # 保持写者在线，直接对照宿主观察回执。参考价不能混入用量、私有连接字段或猜测的输出价。
        expected = {k: quote[k] for k in ("provider", "model", "inputRate", "currency", "scenario",
                                           "observedAt", "validUntil", "sourceHash")}
        expected.update(identity="local", revision=2, profileID="advised", kind="input-price-reference",
                        actualUsage=False, available=True, source="models.dev/api.json", unit="per-million-input-tokens")
        assert call(root, *pricing) == expected
        assert expected["validUntil"] - expected["observedAt"] == 21600
    assert call(root, *pricing) == expected
    print("PASS offline profile-pricing, exact SDK input quote while writer open and after close, no usage or fallback")
    preview = call(root, "profile-advice", "advised", "topic", rev=2)
    assert preview["adviceAvailable"] and preview["advice"]["maximumInput"] <= 12000
    item = preview["advice"]
    assert item["currency"] == "USD" and item["minimumCandidate"] == item["selectedWindow"] < item["maximumCandidate"]
    assert registry(root) == declared
    apply = ("profile-advice-apply", "advised", "topic", str(item["selectedWindow"]), item["fingerprint"])
    call(root, *apply, rev=2, body=b"yes\n", code=64)
    terminal(root, 2, *apply, answer=b"n\n", code=1)
    terminal(root, 2, *(apply[:-1]+("0"*64,)), answer=b"y\n", code=69)
    assert registry(root) == declared

    if sys.platform == "darwin":
        # 相同草稿及目录修订下，仅改变所保留的内容也必须作废费用建议。
        prefs = root / "settings.json"
        assert not prefs.exists()
        settings = dict(profileID="advised", theme="system", showReasoning=False,
                        context=dict(strategy="semantic", automatic=True, threshold=.8,
                                     retainTurns=2, summaryOutput=1024))
        prefs.write_bytes(encode(settings))
        assert call(root, "profile-advice", "advised", "topic", rev=2) == preview

        # 确认前后只有默认回复语言变化也会改变请求。必须拒绝旧指纹且不写模型。
        saved_language = os.environ.pop("DUNLIN_LANGUAGE", None)
        try:
            def language(code):
                prefs.write_bytes(encode(dict(settings, general={"language": code})))
            language("en-GB")
            source = call(root, "profile-advice", "advised", "topic", rev=2)["advice"]
            old_advice = ("profile-advice-apply", "advised", "topic", str(source["selectedWindow"]), source["fingerprint"])
            terminal(root, 2, *old_advice, answer=b"yes\n", code=69, during=lambda: language("es"), ui_language="en-GB")
            assert registry(root) == declared
            target = call(root, "profile-advice", "advised", "topic", rev=2)["advice"]
            assert source["fingerprint"] != target["fingerprint"]
            os.environ["DUNLIN_LANGUAGE"] = "en-GB"
            assert call(root, "profile-advice", "advised", "topic", rev=2)["advice"] == source
            print("PASS reply language included in exact advice fingerprint, preference race rejected, explicit override retained")
        finally:
            os.environ.pop("DUNLIN_LANGUAGE", None)
            if saved_language is not None:
                os.environ["DUNLIN_LANGUAGE"] = saved_language
            prefs.write_bytes(encode(settings))

        def change_policy():
            settings["context"]["shortenToolOutput"] = True
            prefs.write_bytes(encode(settings))

        terminal(root, 2, *apply, answer=b"yes\n", code=69, during=change_policy)
        assert registry(root) == declared
        updated = call(root, "profile-advice", "advised", "topic", rev=2)["advice"]
        assert updated["fingerprint"] != item["fingerprint"]
        prefs.unlink()
        assert call(root, "profile-advice", "advised", "topic", rev=2) == preview

    def change_draft():
        with writer(root) as (_, store):
            request(store, "chats.update", id="topic", field="draft", value="PRIVATE_NEW_DRAFT")

    terminal(root, 2, *apply, answer=b"yes\n", code=69, during=change_draft)
    assert registry(root) == declared
    changed = call(root, "profile-advice", "advised", "topic", rev=2)["advice"]
    assert changed["fingerprint"] != item["fingerprint"]
    accepted = terminal(root, 2, "profile-advice-apply", "advised", "topic",
                        str(changed["selectedWindow"]), changed["fingerprint"], answer=b"yes\n")
    assert accepted["revision"] == 3 and accepted["fingerprint"] == changed["fingerprint"]
    after = registry(root)
    saved = after["models"][0]
    assert saved["contextAdviceReceipt"]["fingerprint"] == changed["fingerprint"]
    assert after["providers"] == declared["providers"]
    assert saved == dict(declared["models"][0], contextBudget=changed["selectedWindow"],
                         contextAdviceReceipt=saved["contextAdviceReceipt"])
    assert call(root, "profile-capabilities", "advised")["profile"]["hasSavedAdvice"]
    with writer(root) as (_, store):
        assert request(store, "chats.metadata", id="topic") == dict(model="advised", draft="PRIVATE_NEW_DRAFT")
    # 合成库保留已采用的建议，撤销独立报价后不得继续展示旧价。
    with writer(root) as (_, store):
        with closing(fixture_connect(root / "conversations.sqlite")) as db:
            assert db.execute("UPDATE configuration_reference_quotes SET invalidated=1 WHERE model='advised'").rowcount == 1
            db.commit()
        assert request(store, "config.list") == after
        assert call(root, *pricing) == dict(missing, revision=3)
    print("PASS invalidated quote stays unavailable despite historical advice")
    print("PASS actual saved draft estimate, no quote vs fixture reference advice, stale draft/fingerprint, exact applied receipt")


def invariants(root):
    before = seed(root)
    target = "http://127.0.0.1:11/private-route"
    terminal(root, 1, "provider-update", "p", "endpoint", target, answer=b"n\n", code=1, marker=b"127.0.0.1:11")
    assert registry(root) == before
    call(root, "provider-update", "p", "retryPolicy", "normal", "name", "策略不变", rev=1)
    after = registry(root)
    assert after["providers"] == [dict(before["providers"][0], name="策略不变"), before["providers"][1]]
    assert after["models"] == before["models"]
    call(root, "model-update", "f", "enableThinking", "true", rev=2, code=1)
    terminal(root, 2, "model-update", "solo", "protocolName", "ollama", answer=b"yes\n")
    terminal(root, 3, "model-update", "solo", "inputModalities", "text,image", code=1)
    call(root, "model-update", "solo", "reasoningCapabilities", "xhigh", rev=3, code=1)
    assert registry(root)["revision"] == 3
    call(root, "model-update", "m0", "reasoningCapabilities", "default", rev=3)
    changed = registry(root)["models"][0]
    assert "reasoningEffort" not in changed and "reasoningCapabilities" not in changed
    assert changed["thinkingToggleSupported"] and changed["inputModalities"] == ["text","image"]
    if sys.platform == "darwin":
        # 重写为单档时，原选择仍合法就保留。新档位不属于当前协议时整次拒绝。
        for unsupported in ("minimal", "ultra"):
            call(root, "model-update", "solo", "reasoningCapabilities", unsupported, rev=4, code=1)
        call(root, "model-update", "m1", "reasoningCapabilities", "low,high", rev=4)
        assert registry(root)["models"][1]["reasoningEffort"] == "low"
        call(root, "model-update", "m1", "reasoningCapabilities", "high", rev=5)
        assert "reasoningEffort" not in registry(root)["models"][1]
    print("PASS redacted review, existing retry details retained, protocol-specific controls and declaration removal")


def bound_owner(root):
    before = seed(root)
    with writer(root) as (_,store):
        assert sdk.dc_bind_identity(store, b"other")
    call(root, "profile-capabilities", "m0", code=69)
    call(root, "profile-pricing", "m0", code=69)
    call(root, "model-update", "m0", "maxOutput", "450", rev=1, code=69)
    assert registry(root) == before
    print("PASS bound owner mismatch blocks reads and writes without fallback")


def route_options(root):
    before = seed(root)
    call(root, "model-update", "m0", "enableThinking", "false", "temperature", "0.5", rev=1)
    terminal(root, 2, "model-update", "m0", "model", "changed", answer=b"y\n")
    current = registry(root)
    model = current["models"][0]
    assert model["chatTemplate"] == "PRIVATE_TEMPLATE" and model["enableThinking"] is False
    assert not set(model).intersection({"contextLimit","inputLimit","temperature","reasoningCapabilities"})
    assert current["models"][1:] == before["models"][1:]
    terminal(root, 3, "provider-update", "p", "authentication", "none", answer=b"yes\n")
    current = registry(root)
    assert current["models"][0] == dict(model, authentication="none")
    peer = dict(before["models"][1], authentication="none")
    for expired in ("contextLimit", "inputLimit", "inputModalities"):
        del peer[expired]
    assert current["models"][1] == peer
    terminal(root, 4, "provider-update", "p", "authentication", "bearer", answer=b"n\n", code=1)
    assert registry(root) == current
    terminal(root, 4, "provider-update", "p", "endpoint", "http://127.0.0.1:9/v2", answer=b"y\n")
    changed = registry(root)
    for row in changed["models"][:2]:
        assert not set(row).intersection({"enableThinking","chatTemplate","reasoningEffort","reasoningCapabilities"})
        assert row["credentialRevision"] == 7 and row["authentication"] == "none"
    assert changed["models"][2:] == before["models"][2:]
    print("PASS Chat model changes, auth-only changes and provider destinations reset only their associated settings")


def file_guards(root):
    original = seed(root)
    info = call(root, "profile-default")
    prefs = root / ("settings.json" if sys.platform == "darwin" else "linux-settings.ini")
    for bad in (b"", b"\0", b"\xff", b"x"*1048577):
        prefs.write_bytes(bad)
        call(root, "profile-default", code=1)
        terminal(root, 1, "profile-default-set", "m0", info["etag"], code=1)
        assert prefs.read_bytes() == bad
    valid = (b'{"theme":"system","showReasoning":false,"profileID":"m0"}' if sys.platform == "darwin"
             else b"[interface]\r\ndefault-model=m0\r\n")
    prefs.write_bytes(valid)
    link = root.parent / "hard-linked-preferences"
    os.link(str(prefs), str(link))
    call(root, "profile-default", code=1)
    terminal(root, 1, "profile-import", str(link), code=64)
    assert link.read_bytes() == prefs.read_bytes() == valid
    link.unlink()
    assert call(root, "profile-default")["defaultProfileID"] == "m0"
    os.mkfifo(str(link), mode=0o600)
    terminal(root, 1, "profile-import", str(link), code=64)
    assert prefs.read_bytes() == valid and registry(root) == original
    print("PASS empty, NUL, malformed UTF-8, over-limit, hard-linked and FIFO files fail closed")


def scale(root):
    seed(root)
    with writer(root) as (_,store):
        current = request(store, "config.list")
        template = current["models"][2]
        extra = [dict(template, id="mid"+str(i), model="wire"+str(i), name="名称"+str(i)) for i in range(996)]
        models = current["models"]+extra
        full = request(store, "config.save", revision=1, providers=current["providers"], models=models)
    assert len(full["models"]) == 1000 and full == registry(root)
    assert call(root, "profile-capabilities", "mid995")["profile"]["model"] == "wire995"
    terminal(root, 2, "profile-add-batch", "localapi", "overflow", "extra", "额外", "128", code=1)
    call(root, "model-update", "mid0", "name", "wire995", rev=2, code=1)
    assert registry(root) == full
    ids = [item["id"] for item in extra]
    summary = call(root, "profile-batch", "localapi", ",".join(ids), "maxOutput", "128", rev=2)
    assert summary == dict(identity="local", revision=3, providerID="localapi", ids=ids)
    after = registry(root)
    assert after["models"] == full["models"][:4]+[dict(item,maxOutput=128) for item in extra]
    assert after["providers"] == full["providers"]
    print("PASS 1000-model registry, last-selector collision, overflow and atomic edit of exactly 996 selected profiles")


def run():
    os.umask(0o077)
    assert __debug__, "模型配置测试必须启用断言"
    print("system", sys.platform, os.uname().release, os.uname().machine, "python", sys.version.split()[0])
    for path in (cli, library):
        print(hashlib.sha256(Path(path).read_bytes()).hexdigest(), path)
    with tempfile.TemporaryDirectory(prefix="dunlin-cli-models-") as directory:
        base = Path(directory).resolve()
        for name in ("home", "tmp", "config", "data", "cache", "state"):
            (base / name).mkdir(mode=0o700)
        for name in list(os.environ):
            if name.lower() in {"all_proxy", "http_proxy", "https_proxy"}:
                del os.environ[name]
        os.environ.update(HOME=str(base/"home"), CFFIXED_USER_HOME=str(base/"home"), TMPDIR=str(base/"tmp"),
                          XDG_CONFIG_HOME=str(base/"config"), XDG_DATA_HOME=str(base/"data"),
                          XDG_CACHE_HOME=str(base/"cache"), XDG_STATE_HOME=str(base/"state"),
                          NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
        for test in (basic, routes, defaults, stdin_and_import, protections, races, budgets, advice, probes,
                     invariants, bound_owner, route_options, file_guards, scale):
            test(base / test.__name__)
    print("PASS cli_desktop_models")


if __name__ == "__main__":
    # 默认断言英文审批词及命令名。语言切换用例在受控范围内撤销并恢复此覆盖。
    if sys.platform == "darwin":
        os.environ["DUNLIN_LANGUAGE"] = "en-US"
    run()
