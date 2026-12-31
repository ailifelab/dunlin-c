"""隔离两个真实 C 身份域，核验 Command 的桌面读写边界与本地任务协议。"""
from contextlib import contextmanager
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import threading
import time

cli, library = (str(Path(p).resolve()) for p in sys.argv[1:3])
sdk = C.CDLL(library)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None),
    ("dc_identity_request", [P, S], P), ("dc_open", [S], P), ("dc_close", [P], None),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
    ("dc_free", [P], None), ("dc_add_chat", [P, S, S, S], I),
    ("dc_native_service_open_modes", [S, I, I], P),
    ("dc_native_service_close", [P], None), ("dc_native_service_catalog", [P, S, I], I),
    ("dc_native_service_take", [P], P),
    ("dc_native_service_bind", [P, S, S, S, S], I),
    ("dc_native_service_finish", [P, S, S, S, C.c_size_t, I], I),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def data(raw):
    reply = take(raw)
    assert reply["ok"], reply
    return reply.get("data")


def invoke(root, *args, code=0, stdin=b""):
    cmd = [cli, "--desktop-data", str(root), *args]
    process = subprocess.run(cmd, cwd=root.parent, input=stdin, timeout=12,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    for secret in [b"private-route", b"secret-reference", b"PRIVATE_KEY_NAME", b"PRIVATE_PROMPT",
                   b"private-instruction", b"private-draft", b"private-bookmark", b"127.0.0.1",
                   b"private-write", b"credentialID", b"credentialRevision", b"systemPrompt", b"keyEnvironment"]:
        assert secret not in process.stdout + process.stderr, (args, secret)
    assert process.returncode == code, (args, process.returncode, process.stdout[:640], process.stderr[:180])
    if process.stdout:
        assert len(process.stdout.splitlines()) == 1, args
        return json.loads(process.stdout)
    assert code and process.stderr, args


def prepare(base, count=3, large=False):
    root = base / "identity"
    root.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(os.fsencode(root))
    store = sdk.dc_open(os.fsencode(root))
    assert catalog and store

    def request(op, **fields):
        return data(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))

    work = base / "owned-work"
    work.mkdir(mode=0o700)
    route = dict(endpoint="http://127.0.0.1:9/private-route", protocolName="chat",
                 authentication="bearer", credentialID="secret-reference", credentialRevision=7,
                 keyEnvironment="PRIVATE_KEY_NAME")
    provider = dict(route, id="p", name="已配置", routeID="route")
    prompt = "PRIVATE_PROMPT" + ("X" * 60000 if large else "")
    profiles = [dict(route, id="m" + str(i), name="模型 " + str(i), model="wire-" + str(i),
                     providerID="p", maxOutput=512, contextLimit=8192, systemPrompt=prompt,
                     chatVisible=i != 1, reasoningCapabilities=["levels"], reasoningEffort="low")
                for i in range(count)]
    saved = request("config.save", providers=[provider], models=profiles, revision=0)
    request("projects.create", id="proj", name="项目", path=str(work), model="m0", policy="readOnly",
            instructions="private-instruction", bookmark="private-bookmark", context=[])
    for chat in ("first", "second", "third"):
        assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
        request("chats.update", id=chat, field="model", value="m0")
        request("chats.update", id=chat, field="draft", value="private-draft")
    request("chats.update", id="first", field="pinned", value=True)
    request("chats.update", id="third", field="archived", value=True)
    request("permissions.set", chat="first", mode="agent")
    return root, catalog, store, request, saved


def permission_options(base):
    # 目录刻意不存在。可用选项会走到身份检查，混用选项须在读取输入或查找宿主之前拒绝。
    root = base / "missing"
    target = ("--desktop-data", str(root))
    start = ("start", "p", "m", "id", "PRIVATE_PROMPT", "proj")
    follow = ("followup", "chat", "id", "PRIVATE_PROMPT", "ask")
    modes = ("request", "read-only", "strict", "agent", "full-access")
    options = [("--permissions", m) for m in modes] + [
        ("--permissions", "agent", "--permissions", "request"),
        ("--approval-default", "no"), ("--approval-default", "yes"),
        ("--approval-default", "yes", "--approval-default", "NO"),
        ("--config", "dunlin.json"), ("--config", "other", "--config", "dunlin.json")]
    for task in (start, follow):
        for opt in options:
            for flags in (target + opt, opt + target):
                result = subprocess.run([cli, "--json", *flags, *task], cwd=base, input=b"",
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=8)
                assert result.returncode == 64, (flags, task[0], result.returncode)
                assert not result.stderr and b"PRIVATE_PROMPT" not in result.stdout
                reply = json.loads(result.stdout)
                assert reply["status"] == "error" and opt[0] in reply["text"], reply
                if opt[0] != "--config":
                    assert "permissions CHAT_ID MODE" in reply["text"] and "--terminal-approval" in reply["text"]
        for flags in ((), ("--terminal-approval",)):
            assert invoke(root, "--json", *flags, *task, code=69)["status"] == "error"
    for args in [("models",), ("--identity", "local", "session-add", "new", "title"),
                 ("--terminal-approval", *follow), ("--stdin", "followup", "chat", "id", "ask")]:
        reply = invoke(root, "--json", "--permissions", "request", *args, code=64)
        assert "--permissions" in reply["text"] and "--identity" in reply["text"]
    invoke(root, "--permissions", "request", *follow, code=64)
    invoke(root, "--terminal-approval", "followup", "chat", "id", "text", "none", code=64)
    assert not root.exists()
    print("PASS Compact-only settings rejected before desktop lookup, both orders, defaults, repeats and terminal review")
    # 只装载权限和时钟插件，不启动模型、工具或工作区注册。
    def compact(*args):
        return json.loads(subprocess.check_output([cli, "--json", *args], cwd=base, timeout=8))

    assert compact("init") == {"config": "dunlin.json"}
    config = base / "dunlin.json"
    fixture = json.loads(config.read_text())
    fixture["plugins"] = ["permission", "clock"]
    config.write_text(json.dumps(fixture))
    assert compact("validate") == {"status": "valid"}
    for mode in modes:
        for default in ("yes", "no"):
            assert compact("--config", "dunlin.json", "--permissions", mode, "--approval-default", default,
                           "validate") == {"status": "valid"}
    print("PASS Compact default and explicit config, original permission names, aliases and approval defaults")


def offline(base):
    root, catalog, store, request, saved = prepare(base, count=132)
    try:
        assert invoke(root, "providers")["revision"] == 1
        page = invoke(root, "models", "99", "2")
        assert page["identity"] == "local" and page["revision"] == 1
        assert (page["next_offset"], page["has_more"]) == (101, True)
        assert [m["id"] for m in page["models"]] == ["m99", "m100"]
        last = invoke(root, "models", "131", "2")
        assert len(last["models"]) == 1 and last["next_offset"] == 132 and not last["has_more"]
        assert invoke(root, "models", "132")["models"] == []
        assert len(invoke(root, "models")["models"]) == 25
        providers = invoke(root, "providers", "0", "1")
        assert providers["providers"][0]["routeID"] == "route" and "models" not in providers
        detail = invoke(root, "model", "route", "wire-1")
        assert detail["revision"] == 1 and detail["identity"] == "local"
        profile = detail["profile"]
        assert profile["id"] == "m1" and profile["providerID"] == "p" and profile["maxOutput"] == 512
        assert profile["reasoningEffort"] == "low" and not profile["chatVisible"]
        assert profile["reasoningCapabilities"] == ["levels"] and profile["contextLimit"] == 8192
        assert invoke(root, "model", "p", "wire-1") == detail
        for selector in [("route", "missing"), ("unknown", "wire-1")]:
            invoke(root, "--json", "model", *selector, code=1)
        project, = invoke(root, "projects")["projects"]
        assert project["id"] == "proj" and project["policy"] == "readOnly" and project["available"]
        assert not ({"path", "instructions", "bookmark", "context", "inode", "device"} & project.keys())
        assert invoke(root, "permissions", "first") == {"identity": "local", "chat": "first", "mode": "agent"}
        assert invoke(root, "--identity", "local", "permissions", "second")["mode"] == "request"
        assert invoke(root, "progress", "first")["progress"]["todos"] == []
        assert invoke(root, "messages", "first")["messages"] == []
        for operation in ("permissions", "progress", "messages"):
            invoke(root, "--json", operation, "absent", code=1)
        for args in [("models", "-1"), ("models", "1", "101"), ("projects", "1", "0"),
                     ("sessions", "1", "9223372036854775808"), ("messages", "first", "+1"),
                     ("permissions", "first", "bad"), ("--permissions", "full-access", "models"),
                     ("--terminal-approval", "models"), ("--stdin", "models")]:
            invoke(root, *args, code=64)
        assert request("config.list") == saved
        assert request("chats.metadata", id="first") == {"draft": "private-draft", "model": "m0"}
        print("PASS paged models >128, exact provider/model resolution, limits, redaction, project, mode and progress")
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="other", name="Other",
                                                                  kind="person", members=[]))))
        other = next(row for row in rows if row["id"] == "other")
        second = sdk.dc_open(os.fsencode(other["directory"]))
        assert second
        try:
            data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="other", epoch=other["epoch"]))))
            assert invoke(root, "models")["models"] == []
            invoke(root, "--identity", "local", "--json", "models", code=69)
            invoke(root, "--json", "permissions", "first", code=1)
            assert invoke(root, "--identity", "other", "models")["identity"] == "other"
        finally:
            sdk.dc_close(second)
        print("PASS live GUI writer leases, selected identity switch and stale identity refusal")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def selected_path(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        rows = data(sdk.dc_identity_request(catalog, encode(dict(op="create", id="secondary",
                                                                  name="Second", kind="person", members=[]))))
        other = next(row for row in rows if row["id"] == "secondary")
        data(sdk.dc_identity_request(catalog, encode(dict(op="select", id="secondary", epoch=other["epoch"]))))
        # 所有路径均属于此测试。目录别名不能让其他身份读到本地模型。
        directory = Path(other["directory"])
        directory.rename(directory.with_name("secondary.original"))
        directory.symlink_to(root, target_is_directory=True)
        invoke(root, "--identity", "secondary", "--json", "models", code=69)
        assert request("config.list") == saved
        print("PASS selected identity with an aliased data directory fails closed")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def actions(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        empty = dict(chat="first", identity="local", actions=[], has_more=False, next_before=0)
        assert invoke(root, "actions", "first") == empty
        assert invoke(root, "actions", "first", "9223372036854775807") == empty
        for invalid in ("-1", "1.0", "0", "+1", "9223372036854775808", ""):
            invoke(root, "actions", "first", invalid, code=64)
        invoke(root, "actions", "absent", code=1)
        assert request("config.list") == saved
        print("PASS tool action read-only page accepts 64-bit IDs, no writes on malformed input")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def sessions(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        page = invoke(root, "sessions", "0", "1")
        assert page["identity"] == "local" and page["next_offset"] == 1 and page["has_more"]
        first, = page["chats"]
        assert first["id"] == "first" and first["pinned"] and not first["active"]
        assert first["model"] == "m0" and first["title"] == "first" and isinstance(first["updated"], int)
        assert set(first) == {"id", "model", "project", "active", "archived", "pinned", "updated", "title"}
        page = invoke(root, "sessions", "1", "2")
        assert not page["has_more"] and page["next_offset"] == 3
        assert {c["id"] for c in page["chats"]} == {"second", "third"}
        assert [c["id"] for c in page["chats"] if c["archived"]] == ["third"]
        assert invoke(root, "sessions", "3")["chats"] == []
        assert request("config.list") == saved
        print("PASS C chat page cursor, order, archived/pinned, no paths or drafts with concurrent writer")
        work = base / "extra-chats"
        work.mkdir(mode=0o700)
        extra = ["extra-{:03d}".format(i) for i in range(100)]
        for chat in extra:
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
        assert len(invoke(root, "sessions")["chats"]) == 25
        page = invoke(root, "sessions", "0", "100")
        assert len(page["chats"]) == 100 and page["has_more"] is True and page["next_offset"] == 100
        last = invoke(root, "sessions", str(page["next_offset"]), "100")
        assert len(last["chats"]) == 3 and last["has_more"] is False and last["next_offset"] == 103
        all_chats = page["chats"] + last["chats"]
        assert {row["id"] for row in all_chats} == {"first", "second", "third", *extra}
        for row in all_chats:
            assert all(isinstance(row[key], str) for key in ("id", "title", "model", "project"))
            assert all(type(row[key]) is bool for key in ("active", "archived", "pinned"))
            assert type(row["updated"]) is int
            if row["id"] in extra:
                assert row["model"] == row["project"] == ""
        assert invoke(root, "sessions", "2147483647")["chats"] == []
        for values in [("-1",), ("2147483648",), ("0", "0"), ("0", "101")]:
            invoke(root, "sessions", *values, code=64)
        print("PASS CLI 103 chats, 25 default, 100+3 pages, exact field types, empty bindings, INT_MAX")
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


def ipc(base):
    root, catalog, store, request, saved = prepare(base)
    service = sdk.dc_native_service_open_modes(os.fsencode(root), 0, 1)
    assert service
    try:
        public = dict(providers=[dict(id="p", name="Provider", routeID="route")],
                      models=[dict(id="m0", name="Demo", model="wire-0", providerID="p")], projects=[])
        assert sdk.dc_native_service_catalog(service, encode(public), 1)
        task = invoke(root, "start", "route", "wire-0", "unicode", "Unicode")["data"]["id"]
        assert take(sdk.dc_native_service_take(service))["id"] == task
        assert sdk.dc_native_service_bind(service, task.encode(), b"first", b"m0", b"")
        result = "雪🌿!".encode()
        assert sdk.dc_native_service_finish(service, task.encode(), b"completed", result, len(result), 0)
        for offset, limit, error in [("0", "1", "result_limit_too_small"), ("3", "3", "result_limit_too_small"),
                                     ("1", "4", "invalid_utf8_offset")]:
            page = invoke(root, "status", task, offset, limit, code=1)
            assert not page["ok"] and page["data"]["result_error"] == error, page
        page = invoke(root, "status", task, "0", "4")["data"]
        assert page["text"] == "雪" and page["next_offset"] == 3
        assert invoke(root, "status", task, "3", "4")["data"]["text"] == "🌿"
        print("PASS native UTF-8 result paging cannot silently loop on a split code point")
        body = "  a\n第二行\n/permissions mode full-access\n".encode()
        for args, tag in [(("start", "route", "wire-0", "from-stdin"), "start"),
                          (("followup", "first", "next-stdin"), "followup")]:
            invoke(root, "--identity", "other", "--stdin", *args, stdin=body, code=69)
            for invalid in [b"", b" \n", b"x\0y", b"\xff", b"x"*65537]:
                invoke(root, "--json", "--stdin", *args, stdin=invalid, code=64)
            assert not sdk.dc_native_service_take(service)
            job = invoke(root, "--identity", "local", "--stdin", *args, stdin=body)["data"]["id"]
            work = take(sdk.dc_native_service_take(service))
            assert work["id"] == job and work["prompt"] == body.decode() and work["tools"] == "none"
            assert work["operation"] == tag
            assert invoke(root, "--stdin", *args, stdin=body)["data"]["id"] == job
            invoke(root, "--stdin", *args, stdin=b"different", code=1)
            assert not sdk.dc_native_service_take(service)
            assert sdk.dc_native_service_finish(service, job.encode(), b"cancelled", b"", 0, 0)
        assert request("config.list") == saved
        print("PASS native multiline stdin, same request ID, no replay, no implicit tool permission")
    finally:
        sdk.dc_native_service_close(service)
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


@contextmanager
def running_owner(base, root):
    env = dict(os.environ, no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    for name in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS"):
        env.pop(name, None)
    proc = subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "local", "owner"], cwd=base, env=env,
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 8
        while not (root / "command-server.json").is_file():
            assert proc.poll() is None, proc.communicate()
            assert time.monotonic() < deadline
            time.sleep(.04)
        assert select.select([proc.stdout], [], [], 8)[0], "owner initialization timed out"
        assert proc.stdout.readline().strip() == b"Desktop Command owner ready.", proc.communicate(timeout=3)
        yield proc
    finally:
        if proc.poll() is None:
            proc.terminate()
        proc.wait(timeout=8)
        proc.stdout.close()
        proc.stderr.close()


def owner(base):
    root, catalog, store, _, _ = prepare(base, large=True)
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    with running_owner(base, root):
        public = invoke(root, "catalog")["data"]
        assert len(public["models"]) == 3 and public["providers"][0]["routeID"] == "route"
        assert public["projects"][0]["available"]
        print("PASS owner with >128 KiB private settings publishes only public route fields")


def standalone(base):
    root, catalog, store, request, saved = prepare(base)
    try:
        model = dict(id="legacy", name="兼容配置", model="wire-old", providerID="", authentication="none",
                     protocolName="chat", endpoint="http://127.0.0.1:9/private-route", maxOutput=256)
        request("config.save", providers=saved["providers"], models=saved["models"]+[model], revision=1)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    with running_owner(base, root):
        public = invoke(root, "catalog")["data"]
        assert len(public["models"]) == 4 and public["models"][-1]["id"] == "legacy"
        assert invoke(root, "model", "legacy")["profile"]["model"] == "wire-old"
        assert invoke(root, "model", "route", "wire-0")["profile"]["id"] == "m0"
        print("PASS standalone profile with empty provider binding coexists with usable routed models")


def limits(base):
    root, catalog, store, _, saved = prepare(base)
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    identity = ("--identity", "local")
    def change(rev, key, value, code=0):
        return invoke(root, *identity, "--revision", str(rev), "model-edit", "m0", key, value, code=code)

    change(1, "maxRounds", "0", code=1)
    change(1, "requestTimeoutMs", "3600001", code=1)
    change(1, "maxRounds", "4294967296", code=64)
    change(1, "credentialID", "default", code=64)
    detail = invoke(root, "model", "m0")
    assert detail == invoke(root, "model", "p", "wire-0") and detail["revision"] == 1
    invoke(root, "model", "missing-id", code=1)
    expected = {"maxRounds": 16, "requestTimeoutMs": 23000, "toolTimeoutMs": 33000,
                "taskTimeoutMs": 0, "contextBudget": 4096}
    rev = 1
    for key, value in expected.items():
        assert change(rev, key, str(value))["revision"] == rev + 1
        rev += 1
    updated = invoke(root, "model", "m0")["profile"]
    assert updated == dict(detail["profile"], **expected)
    for key in expected:
        assert change(rev, key, "default")["revision"] == rev + 1
        rev += 1
    restored = data(sdk.dc_read_view(os.fsencode(root), b'{"op":"config.list"}'))
    assert restored == dict(saved, revision=rev)
    print("PASS exact model ID, explicit round and time limits, restored defaults, protected credentials")

    commands = [[cli, "--desktop-data", str(root), *identity, "--revision", str(rev), "model-edit", "m0", "name", label]
                for label in ("竞争一", "竞争二")]
    procs = [subprocess.Popen(cmd, cwd=base, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) for cmd in commands]
    results = [proc.communicate(timeout=12) for proc in procs]
    codes = [proc.returncode for proc in procs]
    assert sorted(codes) in ([0, 1], [0, 69]), (codes, results)
    winner = commands[codes.index(0)][-1]
    current = data(sdk.dc_read_view(os.fsencode(root), b'{"op":"config.list"}'))
    assert current["revision"] == rev+1 and current["models"][0] == dict(saved["models"][0], name=winner)
    print("PASS racing writers commit exactly one revision with no lost update")


def settings(base):
    root, catalog, store, request, saved = prepare(base)
    identity = ("--identity", "local")
    update = ("model-edit", "m0", "name", "换名")
    try:
        invoke(root, *identity, "--revision", "1", *update, code=69)
        assert request("config.list") == saved
        sdk.dc_identity_close(catalog)
        catalog = None
        invoke(root, *identity, "--revision", "1", *update, code=69)
        assert request("config.list") == saved
    finally:
        sdk.dc_close(store)
        if catalog:
            sdk.dc_identity_close(catalog)

    def registry():
        return data(sdk.dc_read_view(os.fsencode(root), b'{"op":"config.list"}'))

    def configure(revision, *args, code=0):
        return invoke(root, *identity, "--revision", str(revision), "--json", *args, code=code)

    assert registry() == saved
    invoke(root, "--revision", "1", *update, code=64)
    invoke(root, *identity, *update, code=64)
    invoke(root, "--identity", "other", "--revision", "1", *update, code=69)
    configure(0, *update, code=1)
    for field in ("authentication", "credentialID", "credentialRevision", "providerID", "endpoint", "model"):
        configure(1, "model-edit", "m0", field, "forbidden", code=64)
    configure(1, "model-edit", "m0", "maxOutput", "-3000", code=64)
    configure(1, "model-edit", "m0", "chatVisible", "1", code=64)
    configure(1, "model-edit", "m0", "maxOutput", "65535", code=1)
    configure(1, "model-add", "p", "m0", "wire-0", "重复", "512", code=1)
    configure(1, "provider-add", "p2", "本地", "chat", "http://user:pass@127.0.0.1:9/v1", code=1)
    assert registry() == saved
    print("PASS either active writer blocks edits, stale/foreign/unsafe changes preserve all saved settings")
    assert configure(1, *update) == {"identity": "local", "revision": 2, "id": "m0"}
    configured = registry()
    assert configured["models"][0] == dict(saved["models"][0], name="换名")
    assert configured["models"][1:] == saved["models"][1:] and configured["providers"] == saved["providers"]
    configure(1, "provider-rename", "p", "过时修改", code=1)
    assert registry() == configured
    assert configure(2, "provider-rename", "p", "我的供应商")["revision"] == 3
    assert configure(3, "model-add", "p", "m3", "wire-added", "复用连接", "512")["revision"] == 4
    assert configure(4, "model-edit", "m3", "chatVisible", "false")["revision"] == 5
    assert configure(5, "model-edit", "m3", "maxOutput", "768")["revision"] == 6
    configured = registry()
    assert configured["providers"] == [dict(saved["providers"][0], name="我的供应商")]
    added = configured["models"][-1]
    for key in ("credentialID", "credentialRevision", "endpoint", "protocolName", "authentication", "keyEnvironment"):
        assert added[key] == saved["providers"][0][key], key
    assert added["providerID"] == "p" and added["maxOutput"] == 768 and not added["chatVisible"]
    assert invoke(root, "model", "route", "wire-added")["profile"]["id"] == "m3"
    assert configure(6, "provider-add", "new", "本地", "chat", "http://127.0.0.1:9/v1")["revision"] == 7
    assert configure(7, "model-add", "new", "m4", "local-wire", "本地模型", "256")["revision"] == 8
    after = registry()
    assert after["providers"][-1]["authentication"] == "none" and after["models"][-1]["authentication"] == "none"
    assert "credentialID" not in after["models"][-1]
    assert after["models"][:4] == configured["models"]
    assert not (root / "command-server.json").exists()
    print("PASS shared revision CAS, per-row edits and new routes retain existing credentials and unrelated models")


def chat_settings(base):
    root, catalog, store, _, _ = prepare(base)
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    identity = ("--identity", "local")
    switch = ("--revision", "1", "switch-model", "first", "m1")

    def metadata():
        return data(sdk.dc_read_view(os.fsencode(root), b'{"op":"chats.metadata","id":"first"}'))

    def confirm(args, response, code=0, during=None):
        import pty
        master, slave = pty.openpty()
        child = subprocess.Popen([cli, "--desktop-data", str(root), *identity, *args],
                                 cwd=base, stdin=slave, stderr=slave, stdout=subprocess.PIPE)
        os.close(slave)
        try:
            prompt = b""
            deadline = time.monotonic()+8
            while b"[y/N]" not in prompt:
                assert time.monotonic() < deadline and child.poll() is None, (args, prompt)
                if select.select([master], [], [], .2)[0]:
                    prompt += os.read(master, 4096)
            assert b"first" in prompt and b"local" in prompt
            assert all(value not in prompt for value in (b"secret-reference", b"private-draft", b"private-route"))
            if during:
                during()
            os.write(master, response)
            output, _ = child.communicate(timeout=8)
            assert child.returncode == code, (args, child.returncode, output, prompt)
            if not code:
                return json.loads(output)
        finally:
            if child.poll() is None:
                child.terminate()
                child.wait(timeout=8)
            os.close(master)

    for args in [("permissions", "first", "full-access"), switch]:
        invoke(root, *identity, *args, stdin=b"yes\n", code=64)
    assert invoke(root, "permissions", "first")["mode"] == "agent"
    confirm(("permissions", "first", "full-access"), b"\n", code=1)
    assert invoke(root, "permissions", "first")["mode"] == "agent"
    confirm(("permissions", "first", "request"), b"y\n")
    assert invoke(root, "permissions", "first")["mode"] == "request"
    original = dict(draft="private-draft", model="m0")
    confirm(switch, b"n\n", code=1)
    assert metadata() == original
    # 预览等待期间另一写者必须能打开，确认时不能抢占它。
    leases = []
    def open_while_waiting():
        leases.append(sdk.dc_identity_open(os.fsencode(root)))
        assert leases[-1]
    try:
        confirm(switch, b"y\n", code=69, during=open_while_waiting)
        assert metadata() == original
    finally:
        for lease in leases:
            sdk.dc_identity_close(lease)
    assert confirm(switch, b"y\n")["model"] == "m1"
    assert metadata() == dict(original, model="m1")
    assert invoke(root, "permissions", "first")["mode"] == "request"
    print("PASS manual setting review, no write lease during review, refusal on busy owner, draft survives model switch")


def refused_action(base, root, workspace):
    import pty
    with running_owner(base, root) as owner_process:
        def start(req):
            return invoke(root, "--identity", "local", "--stdin", "--terminal-approval",
                          "start", "test", "wire", req, "proj", stdin=b"deny-write")["data"]["id"]

        def wait_for(task, states):
            deadline = time.monotonic()+10
            while True:
                assert owner_process.poll() is None
                row = invoke(root, "status", task)["data"]
                if row["state"] in states:
                    return row
                assert time.monotonic() < deadline, row
                time.sleep(.05)

        tiny = invoke(root, "--terminal-approval", "start", "test", "tiny", "tiny-budget",
                      "too small for tools", "proj")["data"]["id"]
        exhausted = wait_for(tiny, {"failed", "completed", "waiting_budget", "waiting_approval"})
        assert exhausted["state"] == "failed" and "budget" in exhausted["text"], exhausted
        invoke(root, "continue", tiny, "not-resumable", code=1)
        print("PASS exhausted context budget is explicit and cannot be mistaken for a resumable pause")
        task = start("deny-tool")
        pending = wait_for(task, {"waiting_approval"})
        chat = pending["chat_id"]
        invoke(root, "review", task, stdin=b"no\n", code=64)
        assert invoke(root, "status", task)["data"]["state"] == "waiting_approval"
        assert not (workspace / "private-write.txt").exists()
        master, slave = pty.openpty()
        reviewer = subprocess.Popen([cli, "--desktop-data", str(root), "--identity", "local", "review", task],
                                    cwd=base, stdin=slave, stderr=slave, stdout=subprocess.PIPE)
        os.close(slave)
        try:
            shown = b""
            deadline = time.monotonic()+8
            while b"[y/N]" not in shown:
                assert reviewer.poll() is None and time.monotonic() < deadline, shown
                if select.select([master], [], [], .2)[0]:
                    shown += os.read(master, 4096)
            assert b"write_file" in shown and b"private-write.txt" in shown
            # 只拒绝这一次模型调用。任何成功执行的写入都应使测试失败。
            os.write(master, b"no\n")
            reviewer.wait(timeout=12)
        finally:
            if reviewer.poll() is None:
                reviewer.terminate()
                reviewer.wait(timeout=5)
            os.close(master)
        wait_for(task, {"completed", "failed"})
        assert not (workspace / "private-write.txt").exists()
        page = invoke(root, "actions", chat)
        action, = page["actions"]
        assert action["name"] == "write_file" and (action["stage"] == "denied" or action.get("outcome") == "denied"), page
        assert not ({"arguments", "result", "actionSummary", "diagnostic", "grantID"} & action.keys())
        assert action["id"] == page["next_before"] and not page["has_more"]
        assert invoke(root, "actions", chat, str(action["id"]))["actions"] == []
        assert all(m["role"] in {"user", "assistant"} for m in invoke(root, "messages", chat)["messages"])
        cancelled = start("cancel-tool")
        wait_for(cancelled, {"waiting_approval"})
        invoke(root, "cancel", cancelled)
        wait_for(cancelled, {"cancelled"})
        assert not (workspace / "private-write.txt").exists()
        print("PASS terminal review fails closed on pipes, denial recorded, private arguments omitted, cancel without effects")


def roundtrip(base):
    root = base / "data"
    root.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(os.fsencode(root))
    store = sdk.dc_open(os.fsencode(root))
    assert catalog and store
    sdk.dc_close(store)
    sdk.dc_identity_close(catalog)
    identity = ("--identity", "local")
    calls = []
    prompts = ["你好\n第二行", "请保留上一轮"]
    replies = ["第一轮🌿", "第二轮🌸"]

    class Loopback(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            calls.append((self.path, self.headers.get("Authorization"), body))
            message = dict(role="assistant", content=replies[min(len(calls), 2)-1])
            last = body["messages"][-1]
            reason = "stop"
            if last["role"] == "user" and last.get("content") == "deny-write":
                reason = "tool_calls"
                args = json.dumps(dict(path="private-write.txt", text="private-write", expected_sha256="new"))
                call = dict(type="function", id="deny-proposal", function=dict(name="write_file", arguments=args))
                if body.get("stream"):
                    call["index"] = 0
                message = dict(role="assistant", content=None, tool_calls=[call])
            payload = encode(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
            content_type = "application/json"
            if body.get("stream"):
                delta = dict(choices=[dict(index=0, delta=message, finish_reason=None)])
                end = dict(choices=[dict(index=0, delta={}, finish_reason=reason)])
                payload = b"data: " + encode(delta) + b"\n\ndata: " + encode(end) + b"\n\ndata: [DONE]\n\n"
                content_type = "text/event-stream"
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    def turn(owner_process, n, *args):
        def submit():
            return invoke(root, *identity, "--stdin", *args, stdin=prompts[n].encode())["data"]["id"]
        task = submit()
        deadline = time.monotonic() + 12
        while True:
            assert owner_process.poll() is None
            status = invoke(root, *identity, "status", task)["data"]
            if status["state"] in {"completed", "failed", "cancelled", "unknown", "interrupted"}:
                break
            assert time.monotonic() < deadline, status
            time.sleep(.05)
        assert status["state"] == "completed" and status["text"] == replies[n], status
        assert status["bound_model_id"] == "profile"
        assert submit() == task and len(calls) == n+1
        path, auth, body = calls[n]
        assert path == "/v1/chat/completions" and auth is None
        assert body["model"] == "wire" and not body.get("tools")
        assert [m["content"] for m in body["messages"] if m["role"] == "user"] == prompts[:n+1]
        return status["chat_id"]

    with http.server.HTTPServer(("127.0.0.1", 0), Loopback) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = "http://127.0.0.1:{}/v1".format(server.server_port)
            assert invoke(root, "models") == dict(identity="local", revision=0, models=[], next_offset=0, has_more=False)
            assert invoke(root, *identity, "--revision", "0", "provider-add", "test", "回环", "chat", url)["revision"] == 1
            assert invoke(root, *identity, "--revision", "1", "model-add", "test", "profile",
                          "wire", "本地", "256")["revision"] == 2
            assert not calls and not (root / "command-server.json").exists()
            with running_owner(base, root) as proc:
                invoke(root, *identity, "--revision", "2", "provider-rename", "test", "busy", code=69)
                assert invoke(root, "providers")["revision"] == 2
                chat = turn(proc, 0, "start", "test", "wire", "request-1")
                assert invoke(root, "permissions", chat)["mode"] == "request"
                assert invoke(root, "sessions")["chats"][0]["id"] == chat
            invoke(root, *identity, "--json", "catalog", code=69)
            with running_owner(base, root) as proc:
                assert turn(proc, 1, "followup", chat, "request-2") == chat
            assert len(calls) == 2
            assert [m["content"] for m in calls[1][2]["messages"] if m["role"] == "assistant"] == [replies[0]]
            assert invoke(root, "progress", chat)["progress"]["runStatus"] == "completed"
            rows = []
            for offset in (0, 2):
                page = invoke(root, "messages", chat, str(offset), "2")
                assert page["has_more"] == (offset == 0) and page["next_offset"] == offset+2
                rows.extend(page["messages"])
            assert [m["content"] for m in rows] == [prompts[0], replies[0], prompts[1], replies[1]]
            assert [m["role"] for m in rows] == ["user", "assistant"]*2
            assert all(set(m) <= {"sequence", "role", "content", "modelName"} for m in rows)
            assert invoke(root, "messages", chat, "4")["messages"] == []
            print("PASS CLI configuration to owner, no tools or key, two HTTP turns across restart, no replay, committed history")
            workspace = base / "project"
            workspace.mkdir(mode=0o700)
            catalog = sdk.dc_identity_open(os.fsencode(root))
            store = sdk.dc_open(os.fsencode(root))
            assert catalog and store
            try:
                saved = data(sdk.dc_workspace_request(store, encode(dict(op="config.list"))))
                small = dict(saved["models"][0], id="tiny-profile", name="小窗口", model="tiny",
                             contextLimit=65536, contextBudget=1024)
                data(sdk.dc_workspace_request(store, encode(dict(op="config.save", revision=saved["revision"],
                     models=saved["models"]+[small], providers=saved["providers"]))))
                create = dict(op="projects.create", id="proj", name="隔离项目", path=str(workspace),
                              model="profile", policy="ask", instructions="", context=[])
                data(sdk.dc_workspace_request(store, encode(create)))
            finally:
                sdk.dc_close(store)
                sdk.dc_identity_close(catalog)
            refused_action(base, root, workspace)
        finally:
            server.shutdown()
            thread.join(timeout=3)


if __name__ == "__main__":
    cases = dict(permission_options=permission_options, standalone=standalone, limits=limits,
                 selected_path=selected_path, actions=actions, offline=offline, sessions=sessions,
                 settings=settings, chat_settings=chat_settings, ipc=ipc, owner=owner, roundtrip=roundtrip)
    for case in sys.argv[3:] or cases:
        with tempfile.TemporaryDirectory(prefix="dunlin-cli-controls-") as temporary:
            cases[case](Path(temporary))
