"""隔离 GUI 偏好、真实 SDK、Command 和终端。参数为 CLI SDK，测试不会提交模型任务。"""
from contextlib import closing, contextmanager
import ctypes as C
import json
import os
from pathlib import Path
import pty
import re
import select
import stat
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_controls import I, P, S, cli, data, encode, invoke, prepare, sdk, take
from desktop_fixture_sqlite import isolated_sqlite

mac = sys.platform == "darwin"
filename = "settings.json" if mac else "linux-settings.ini"
modifier = "command-return" if mac else "control-return"
private = (b"PRIVATE_", b"private-", b"credentialID", b"credentialRevision", b"apiKey", b"systemPrompt",
           b"secret-reference", b"keyEnvironment", b"defaultPermissionMode", b"https://", b"http://",
           b"wss://", b"hostExec", b"127.0.0.1", b"authToken", b"sourceKey", b"compression-extension")
for name, args, result in (
        ("dc_bind_identity", [P, S], I), ("dc_add_chat_with_request_mode", [P, S, S, S], I),
        ("dc_extensions_call", [P, S, P], P)):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result
if not mac:
    sdk.dc_add_chat_with_local_default.argtypes = [P, S, S, S]
    sdk.dc_add_chat_with_local_default.restype = I
    sdk.dc_open_chat_worker.argtypes = [P, S]
    sdk.dc_open_chat_worker.restype = P

defaults = {
    "theme": "system", "text-size": "standard", "send-key": "return", "completion-notice": False,
    "show-reasoning": False, "suggest-skill-drafts": False, "project-ptc-only": False,
    "project-inbox-auto-turn": False, "memory": False, "rag": False, "automatic-compression": True,
    "compression": "semantic", "default-permission": "request"
}
if mac:
    defaults.update({"language": "system", "turn-timeout": 0, "threshold-percent": 80, "retain-turns": 2, "summary-output": 1024,
                     "shorten-tool-output": False, "omit-history-images": False})


def read(root, op, **fields):
    return data(sdk.dc_read_view(os.fsencode(root), encode(dict(op=op, **fields))))


def request(store, op, **fields):
    return data(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))


@contextmanager
def writer(root):
    cat = sdk.dc_identity_open(os.fsencode(root))
    assert cat
    store = sdk.dc_open(os.fsencode(root))
    try:
        assert store
        yield cat, store
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(cat)


def seed(base, owner=b"local"):
    root, cat, store, _, registry = prepare(base)
    try:
        assert sdk.dc_bind_identity(store, owner)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(cat)
    assert read(root, "config.list") == registry
    return root


def command(root, args, rev, identity):
    return ([cli, "--desktop-data", str(root), "--json"] + (["--identity", identity] if identity else []) +
            (["--revision", str(rev)] if rev is not None else []) + list(args))


def checked(label, actual, code, out, err=b""):
    assert not any(token in out + err for token in private), (label, "private data in CLI output")
    assert actual == code, (label, actual, code, out[:320], err[:128])
    assert out.count(b"\n") == 1 and out.endswith(b"\n"), (label, out[:100], err[:100])
    reply = json.loads(out)
    if code:
        assert reply["status"] == "error" and reply["text"], reply
    else:
        assert reply["identity"] == "local" and type(reply["revision"]) is int
        if "etag" in reply:
            assert re.fullmatch("[0-9a-f]{64}", reply["etag"])
    return reply


def call(root, *args, rev=None, identity="local", code=0, body=b""):
    p = subprocess.run(command(root, args, rev, identity), cwd=str(root.parent), stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=18, input=body)
    return checked(args[0], p.returncode, code, p.stdout, p.stderr)


def terminal(root, rev, *args, answer=b"yes\n", code=0, during=None):
    # 只在命令和提示均指向本测试新建身份的一批偏好时回应，不连接任务审批。
    assert args[0] in ("settings-set", "profile-default-clear", "permissions")
    master, slave = pty.openpty()
    p = subprocess.Popen(command(root, args, rev, "local"), cwd=str(root.parent), stdin=slave,
                         stderr=slave, stdout=subprocess.PIPE)
    os.close(slave)
    try:
        end = time.monotonic() + 15
        prompt = b""
        while b"[y/N]" not in prompt:
            assert time.monotonic() < end and p.poll() is None, (args[0], p.poll(), prompt[:120])
            if select.select([master], [], [], .25)[0]:
                prompt += os.read(master, 4096)
        if args[0] == "permissions":
            assert args[1] == "first" and args[2] in ("request", "agent", "full-access")
            assert b"Change saved permissions" in prompt and b"local" in prompt and b"first" in prompt
            assert b" to " + args[2].encode() + b"?" in prompt
        else:
            assert b"Identity local" in prompt and args[0].encode() in prompt
        assert not any(token in prompt for token in private)
        if args[0] == "settings-set":
            assert b"Save these preferences?" in prompt
            for key, value in zip(args[2::2], args[3::2]):
                assert key.encode() + b":" in prompt and b"-> " + value.encode() + b"." in prompt
            if "full-access" in args:
                assert b"skips ordinary approval" in prompt
            if "default-permission" in args:
                assert b"no pending action" in prompt.lower()
                if "agent" in args:
                    assert b"ordinary" in prompt and b"writes" in prompt
                    if mac:
                        assert b"remote commands" in prompt and b"new path grants" in prompt
            if "memory" in args:
                assert b"share information" in prompt
        if during:
            during()
        os.write(master, answer)
        out = p.communicate(timeout=18)[0]
        if args[0] == "permissions":
            assert p.returncode == code == 0 and out.count(b"\n") == 1
            assert json.loads(out) == dict(identity="local", chat=args[1], mode=args[2])
            return json.loads(out)
        return checked(args[0], p.returncode, code, out, prompt)
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
        p.stdout.close()
        os.close(master)


def show(root):
    return call(root, "settings-show")


def write(root, view, *pairs, **kwargs):
    return call(root, "settings-set", view["etag"], *pairs, rev=view["revision"], **kwargs)


def review(root, view, *pairs, **kwargs):
    return terminal(root, view["revision"], "settings-set", view["etag"], *pairs, **kwargs)


def first_use(base):
    root = base / "empty"
    root.mkdir(mode=0o700)
    with writer(root) as (_, store):
        assert sdk.dc_bind_identity(store, b"local")
        current = show(root)
        assert current["revision"] == 0 and current["settings"] == defaults
        assert not current["defaultModel"]["available"]
        assert call(root, "preferences-show") == current
        assert call(root, "settings-show", "web-search")["webSearch"] == dict(
            enabled=False, pendingCleanup=False, revision=0)
        assert call(root, "settings-themes")["themes"] == []
        explain = call(root, "preferences-explain")["options"]
        for key, value in defaults.items():
            assert explain[key]["default"] == value and explain[key]["values"] and explain[key]["effect"]
            assert type(explain[key]["terminal"]) is bool
        for key in ("default-model", "web-search", "network", "output", "usage"):
            assert explain[key]["effect"]
        modes = explain["default-permission"]["modes"]
        assert set(modes) == {"request", "agent", "full-access"}
        assert "writes" in modes["agent"] and "skips ordinary approval" in modes["full-access"]
        assert ("remote commands" if mac else "workspace") in modes["agent"]
        assert call(root, "settings-explain", "default-permission")["options"] == {
            "default-permission": explain["default-permission"]}
        write(root, current, "theme", "dark", code=69)
    file = root / filename
    assert not file.exists()
    edited = write(root, current, "theme", "light", "send-key", modifier, "text-size", "large")
    assert edited["settings"] == dict(defaults, theme="light", **{"send-key": modifier, "text-size": "large"})
    assert stat.S_IMODE(file.stat().st_mode) == 0o600 and edited["etag"] != current["etag"]
    info = file.stat()
    assert write(root, edited, "theme", "light") == edited
    assert file.stat().st_ino == info.st_ino and file.stat().st_mtime_ns == info.st_mtime_ns
    assert show(root) == edited
    assert call(root, "preferences-show", "theme") == dict(identity="local", revision=0, etag=edited["etag"],
                                                            settings=dict(theme="light"))
    raw = file.read_bytes()
    write(root, current, "text-size", "small", code=69)
    assert file.read_bytes() == raw
    if mac:
        assert json.loads(raw) == dict(theme="light", showReasoning=False, profileID="",
                                      general=dict(textSize="large", sendKey="commandReturn"))
        edited = review(root, edited, "summary-output", "1", "memory", "true")
        doc = json.loads(file.read_bytes())
        assert doc["context"] == dict(automatic=True, strategy="semantic", threshold=0.8, retainTurns=2,
                                      summaryOutput=1)
        assert doc["knowledge"] == dict(memory=True, rag=False)
        assert edited["settings"]["memory"] and edited["settings"]["summary-output"] == 1
    else:
        assert raw == b"[interface]\ntheme=light\ntext-size=large\nsend-key=control-return\n"
    print("PASS defaults, zero revision, public help, both leases, no write on read, create 0600, stale and idempotent edits")


def gui_bytes():
    if not mac:
        return (b"# PRIVATE_COMMENT\r\n[other]\r\ntheme=PRIVATE_OTHER\r\n[interface]\r\n"
                b"default-model=m0\r\n  theme = dark\r\nsend-key=control-return\r\ntext-size=small\r\n"
                b"show-reasoning=true\r\ncompletion-notice=true\r\ncompression=external\r\n"
                b"compression-extension={\"package\":\"PRIVATE_PKG\"}\r\n"
                b"credentialID=secret-reference\r\nsourceKey=PRIVATE_DATA\\sabc\\nx\r\n"
                b"[auth]\r\nauthToken=PRIVATE_AUTH\r\nendpoint=https://example.invalid")
    return encode(dict(
        theme="dark", profileID="m2", defaultProfileID="m0", showReasoning=True, settingsSection="记忆与知识库",
        general=dict(textSize="small", sendKey="commandReturn", turnTimeout=300, notifyOnCompletion=True,
                     defaultPermissionMode="request", futureFlag=["PRIVATE_FUTURE", 9007199254740993]),
        context=dict(strategy="external", automatic=True, threshold=.71, retainTurns=3, summaryOutput=900,
                     external=dict(package="PRIVATE_PKG", source="PRIVATE_SOURCE", version="1.0")),
        knowledge=dict(memory=False, rag=False), hostExecDockerHost="PRIVATE_HOST",
        media=dict(providerID="p", endpoint="wss://example.invalid/private-route", model="PRIVATE_MODEL",
                   voice="PRIVATE_VOICE", transcriptionModel="PRIVATE_TEXT", inputDevice="PRIVATE_DEVICE", saveText=True),
        authorization=dict(scope="PRIVATE_SCOPE", credentialID="secret-reference", credentialRevision=7,
                           authToken="PRIVATE_AUTH", protected=True, future=None)))


def roundtrip(base):
    root = seed(base)
    file = root / filename
    raw = gui_bytes()
    file.write_bytes(raw)
    before = [read(root, "config.list"), read(root, "projects.list"), read(root, "chats.metadata", id="first")]
    assert before[0]["providers"][0]["credentialID"] == "secret-reference"
    assert before[0]["models"][0]["credentialRevision"] == 7
    with writer(root):
        gui = show(root)
        model = call(root, "profile-default")
        assert gui["defaultModel"] == {k: model[k] for k in ("available", "defaultProfileID", "etag")}
        assert model["defaultProfileID"] == "m0" and model["available"]
        assert call(root, "settings-show", "default-model")["defaultModel"] == gui["defaultModel"]
        assert gui["settings"]["send-key"] == modifier and gui["settings"]["completion-notice"]
        assert gui["settings"]["theme"] == "dark" and gui["settings"]["compression"] == "external"
        assert gui["settings"]["show-reasoning"]
        assert not gui["settings"]["memory"] and not gui["settings"]["rag"]
        if mac:
            assert gui["settings"]["turn-timeout"] == 300 and gui["settings"]["threshold-percent"] == 71
        assert file.read_bytes() == raw
        write(root, gui, "theme", "light", code=69)
    changed = call(root, "preferences-set", gui["etag"], "theme", "light", "text-size", "large",
                   "send-key", "return", "completion-notice", "false", "show-reasoning", "false",
                   "suggest-skill-drafts", "true", rev=1)
    assert changed["settings"] == dict(gui["settings"], theme="light", **{
        "text-size": "large", "send-key": "return", "completion-notice": False,
        "show-reasoning": False, "suggest-skill-drafts": True})
    assert changed["defaultModel"] == gui["defaultModel"] and changed == show(root)
    assert stat.S_IMODE(file.stat().st_mode) == 0o600
    if mac:
        expected = json.loads(raw)
        expected.update(theme="light", showReasoning=False)
        expected["general"].update(textSize="large", sendKey="return", notifyOnCompletion=False,
                                   suggestSkillDrafts=True)
        assert json.loads(file.read_bytes()) == expected
    else:
        expected = raw.replace(b"theme = dark", b"theme = light").replace(b"control-return", b"return")
        expected = expected.replace(b"text-size=small", b"text-size=large").replace(b"=true\r\n", b"=false\r\n")
        expected = expected.replace(b"[auth]", b"suggest-skill-drafts=true\r\n[auth]")
        assert file.read_bytes() == expected
    pairs = ["memory", "true", "rag", "true", "compression", "recent", "automatic-compression", "false",
             "project-inbox-auto-turn", "true", "project-ptc-only", "true"]
    if mac:
        pairs += ["threshold-percent", "95", "summary-output", "8192", "retain-turns", "8",
                  "omit-history-images", "true", "shorten-tool-output", "true", "turn-timeout", "1200"]
    else:
        pairs += ["completion-notice", "true"]
    sensitive = review(root, changed, *pairs)
    assert sensitive == show(root) and sensitive["etag"] != changed["etag"]
    for k, v in zip(pairs[::2], pairs[1::2]):
        assert str(sensitive["settings"][k]).lower() == v
    if mac:
        expected["general"].update(projectInboxAutoTurn=True, projectPTCOnly=True, turnTimeout=1200)
        expected["knowledge"].update(memory=True, rag=True)
        expected["context"].update(strategy="recent", automatic=False, threshold=.95, retainTurns=8,
                                   retainCompleteTurns=True,
                                   summaryOutput=8192, omitHistoryImages=True, shortenToolOutput=True)
        assert json.loads(file.read_bytes()) == expected
        sensitive = review(root, sensitive, "turn-timeout", "0", "threshold-percent", "25",
                           "summary-output", "1", "retain-turns", "1")
        expected["general"]["turnTimeout"] = 120
        expected["context"].update(threshold=.25, summaryOutput=1, retainTurns=1)
        assert json.loads(file.read_bytes()) == expected and sensitive["settings"]["turn-timeout"] == 0
    else:
        assert b"compression-extension=" in file.read_bytes()
        assert b"sourceKey=PRIVATE_DATA\\sabc\\nx\r\n" in file.read_bytes()
    assert call(root, "profile-default") == model
    terminal(root, 1, "profile-default-clear", model["etag"])
    cleared = show(root)
    assert cleared["defaultModel"]["defaultProfileID"] == "" and not cleared["defaultModel"]["available"]
    assert cleared["settings"] == sensitive["settings"] and cleared["etag"] != sensitive["etag"]
    write(root, sensitive, "theme", "dark", code=69)
    if mac:
        expected["defaultProfileID"] = ""
        assert json.loads(file.read_bytes()) == expected
    assert [read(root, "config.list"), read(root, "projects.list"), read(root, "chats.metadata", id="first")] == before
    assert read(root, "permissions.get", chat="first")["mode"] == "agent"
    file.write_bytes(raw.replace(b"m0", b"PRIVATE_ORPHAN"))
    orphan = show(root)
    assert not orphan["defaultModel"]["available"] and set(orphan["defaultModel"]) == {"available", "etag"}
    assert write(root, orphan, "theme", "light")["defaultModel"] == orphan["defaultModel"]
    assert b"PRIVATE_ORPHAN" in file.read_bytes()
    print("PASS GUI file -> CLI -> native file, all UI and context options, independent profile CAS, original registry, credential references, authorizations, project and draft")


def guards(base):
    root = seed(base)
    view = show(root)
    etag = view["etag"]
    registry = read(root, "config.list")
    call(root, "settings-show", identity=None, code=64)
    call(root, "settings-show", identity="other", code=69)
    call(root, "settings-set", etag, "theme", "light", identity="other", rev=1, code=69)
    call(root, "settings-show", rev=1, code=64)
    call(root, "settings-show", "theme", "other", code=64)
    call(root, "settings-show", "PRIVATE_BAD", code=64)
    call(root, "settings-explain", "PRIVATE_BAD", code=64)
    call(root, "settings-themes", "extra", code=64)
    call(root, "preferences-save", code=64)
    call(root, "settings-set", etag, "theme", "light", code=64)
    call(root, "settings-set", etag, "theme", "light", rev=0, code=69)
    call(root, "--stdin", "settings-show", code=64, body=b"PRIVATE_BODY")
    call(root, "--stdin", "settings-set", etag, "theme", "dark", rev=1, code=64, body=b"PRIVATE_BODY")
    for opt in ("--approval-default", "--permissions", "--config"):
        value = {"--approval-default": "yes", "--permissions": "agent", "--config": "PRIVATE_BAD"}[opt]
        call(root, opt, value, "settings-show", code=64)
    for opt in ("--terminal-approval", "--chat-permissions", "--events", "--ptc-only"):
        p = subprocess.run(command(root, (opt, "settings-show"), None, "local"), input=b"", cwd=str(base),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=18)
        assert p.returncode == 64 and b"PRIVATE_" not in p.stdout + p.stderr
    for bad in ("", "0" * 63, "0" * 65, "g" * 64, "1\n" + "0"*62):
        call(root, "settings-set", bad, "theme", "dark", rev=1, code=64)
    for pairs in ((), ("theme",), ("theme", "dark", "theme", "light"), ("theme", "dark", "text-size"),
                  ("default-permission", "agent", "theme", "light"), ("theme", "dark", "default-permission", "agent"),
                  ("op", "config.save"), ("sql", "PRIVATE_BAD"), ("apiKey", "PRIVATE_BAD"),
                  ("model", "m1"), ("default-model", "m1"), ("profileID", "m2"),
                  ("credentialID", "secret-reference"), ("authToken", "PRIVATE_BAD"),
                  ("general.defaultPermissionMode", "full-access"), ("default-permission", "allow"),
                  ("theme", "https://example.invalid"), ("theme", "plugin:PRIVATE_BAD"), ("theme", "THEME_ID"),
                  ("theme", "dark\n"), ("text-size", "14"), ("memory", "on"), ("send-key", "commandReturn"),
                  ("show-reasoning", "1"), ("compression", "external"), ("rag", "x"),
                  ("automatic-compression", "yes"), ("web-search", "true"), ("default-permission", "strict")):
        write(root, view, *pairs, code=64)
    if mac:
        invalid = (("completion-notice", "true"), ("turn-timeout", "120"), ("turn-timeout", "1800"),
                   ("threshold-percent", "24"), ("threshold-percent", "96"), ("threshold-percent", "70.5"),
                   ("summary-output", "8193"), ("summary-output", "0"), ("summary-output", "+1"),
                   ("summary-output", "18446744073709551616"), ("retain-turns", "-1"), ("retain-turns", "9"),
                   ("send-key", "control-return"))
    else:
        invalid = (("turn-timeout", "0"), ("omit-history-images", "true"), ("threshold-percent", "50"),
                   ("summary-output", "50"), ("retain-turns", "3"), ("send-key", "command-return"))
    for key, value in invalid:
        write(root, view, key, value, code=64)
    for name in ("default-permission", "memory", "rag", "project-inbox-auto-turn", "project-ptc-only",
                 "automatic-compression", "compression") + (("omit-history-images", "turn-timeout") if mac else ()):
        value = {"default-permission": "full-access", "compression": "recent", "turn-timeout": "600"}.get(name, "true")
        write(root, view, name, value, code=64, body=b"yes\n")
    review(root, view, "default-permission", "full-access", answer=b"\n", code=1)
    review(root, view, "memory", "true", "theme", "dark", answer=b"no\n", code=1)
    review(root, view, "project-inbox-auto-turn", "true", answer=b"yes please\n", code=1)
    assert view == show(root) and not (root / filename).exists()
    assert read(root, "config.list") == registry
    print("PASS exact syntax, aliases, identity mandatory, deny mixed flags, raw fields, URLs, secrets, unsupported values, piped and declined confirmation")


def permissions(base):
    root = seed(base)
    work = os.fsencode(base / "owned-work")
    file = root / filename
    raw = gui_bytes()
    file.write_bytes(raw)
    with writer(root) as (_, store):
        assert sdk.dc_add_chat_with_request_mode(store, b"external", b"external", work)
        if not mac:
            assert request(store, "permissions.select", chat="first", mode="agent") == dict(mode="agent")
    view = show(root)
    assert view["settings"]["default-permission"] == ("request" if mac else "agent")
    for mode in ("request", "full-access", "agent"):
        terminal(root, None, "permissions", "first", mode)
        assert show(root) == view and file.read_bytes() == raw
        assert read(root, "permissions.get", chat="first") == dict(mode=mode)
        assert read(root, "permissions.get", chat="second") == dict(mode="request")
        assert read(root, "permissions.get", chat="external") == dict(mode="request")
    print("PASS Command permissions CHAT MODE changes one chat only, no default, etag or other chat changed")
    for index, mode in enumerate(("full-access", "agent", "request")):
        previous = view
        view = review(root, view, "default-permission", mode)
        assert view == show(root)
        assert view["settings"] == dict(previous["settings"], **{"default-permission": mode})
        assert view["etag"] != previous["etag"]
        if mac:
            expected = json.loads(raw)
            expected["general"]["defaultPermissionMode"] = mode
            assert json.loads(file.read_bytes()) == expected
        else:
            assert file.read_bytes() == raw
        with writer(root) as (_, store):
            assert request(store, "permissions.get", chat="first") == dict(mode="agent")
            assert request(store, "permissions.get", chat="external") == dict(mode="request")
            assert request(store, "permissions.get", chat="second") == dict(mode=mode if mac else "request")
            chat = "new%d" % index
            create = sdk.dc_add_chat if mac else sdk.dc_add_chat_with_local_default
            assert create(store, chat.encode(), b"new", work)
            assert request(store, "permissions.get", chat=chat) == dict(mode=mode)
            assert request(store, "permissions.get", chat="new0") == dict(mode=mode if mac else "full-access")
            if not mac:
                assert request(store, "permissions.default.get") == dict(mode=mode)
                assert read(root, "permissions.default.get") == dict(mode=mode)
        # 旧的单聊天读取返回身份、聊天和权限，不携带模型配置版本。
        for name, expected_mode in ((chat, mode), ("external", "request")):
            assert invoke(root, "--json", "--identity", "local", "permissions", name) == dict(
                identity="local", chat=name, mode=expected_mode)
    if mac:
        expected["general"]["defaultPermissionMode"] = "full-access"
        file.write_bytes(encode(expected))
    else:
        with writer(root) as (_, store):
            request(store, "permissions.select", chat="first", mode="full-access")
    assert show(root)["settings"]["default-permission"] == "full-access"
    write(root, view, "theme", "dark", code=69)
    print("PASS SDK permission resolution, three defaults, per-chat overrides and forced external request, GUI change invalidates prior etag")


def gtk_default(base):
    root = seed(base)
    initial = show(root)
    assert initial["settings"]["default-permission"] == "request"
    # 只改 SQLite 默认值也必须使提示期间的旧版本失效，此时没有 INI 文件。
    def concurrent():
        with writer(root) as (_, db):
            assert request(db, "permissions.default.set", mode="agent") == dict(mode="agent")
    review(root, initial, "default-permission", "full-access", during=concurrent, code=69)
    assert show(root)["settings"]["default-permission"] == "agent" and not (root/filename).exists()
    with writer(root) as (_, db):
        for mode in ("agent", "full-access", "request"):
            assert request(db, "permissions.default.set", mode=mode) == dict(mode=mode)
            assert request(db, "permissions.default.get") == read(root, "permissions.default.get") == dict(mode=mode)
            assert show(root)["settings"]["default-permission"] == mode
            assert request(db, "permissions.get", chat="first")["mode"] == "agent"
            assert request(db, "permissions.get", chat="second")["mode"] == "request"
        for value in (None, 0, True, "full-access\0", "strict", "read-only", "allow", {}, []):
            q = encode(dict(op="permissions.default.set", mode=value))
            assert take(sdk.dc_workspace_request(db, q))["ok"] is False
        for q in [dict(op="permissions.default.set"), dict(op="permissions.default.set", mode="agent", chat="first"),
                  dict(op="permissions.default.get", chat="first")]:
            assert take(sdk.dc_workspace_request(db, encode(q)))["ok"] is False
        q = encode(dict(op="permissions.default.set", mode="full-access"))
        assert take(sdk.dc_read_view(os.fsencode(root), q))["ok"] is False
        worker = sdk.dc_open_chat_worker(db, b"first")
        assert worker
        try:
            assert take(sdk.dc_workspace_request(worker, q))["ok"] is False
        finally:
            sdk.dc_close(worker)
        assert show(root) == initial
        # 只在全新测试库注入提交失败。原生写者保持打开，辅助进程不能成为最后一个 WAL 连接。
        with closing(isolated_sqlite.connect(root/"conversations.sqlite")) as fixture:
            fixture.execute("CREATE TRIGGER prefs_fail BEFORE INSERT ON local_chat_default "
                            "BEGIN SELECT RAISE(ABORT,'fixture'); END")
            fixture.commit()
        assert request(db, "permissions.default.get") == dict(mode="request")
    review(root, initial, "default-permission", "agent", code=1)
    assert show(root) == initial and not (root/filename).exists()
    assert read(root, "permissions.get", chat="first")["mode"] == "agent"
    print("PASS GTK defaults API exact modes, read-only and worker refusal, storage failure leaves all chats intact")


def races(base):
    root = seed(base)
    view = show(root)
    file = root / filename
    file.write_bytes(gui_bytes())
    write(root, view, "theme", "dark", code=69)
    view = show(root)
    concurrent = gui_bytes().replace(b"PRIVATE_AUTH", b"PRIVATE_CHANGED")
    review(root, view, "memory", "true", code=69, during=lambda: file.write_bytes(concurrent))
    latest = show(root)
    assert latest["settings"] == view["settings"] and latest["etag"] != view["etag"]
    assert file.read_bytes() == concurrent
    # 改动隐藏字段也应使先前确认无效。写前再次校验整个模型注册表。
    def change():
        with writer(root) as (_, store):
            cfg = request(store, "config.list")
            cfg["models"][0]["name"] = "另一个窗口"
            request(store, "config.save", revision=1, models=cfg["models"], providers=cfg["providers"])
    review(root, latest, "memory", "true", code=69, during=change)
    assert file.read_bytes() == concurrent
    latest = show(root)
    assert latest["revision"] == 2 and not latest["settings"]["memory"]
    with writer(root):
        review(root, latest, "default-permission", "agent", code=69)
    def switch():
        with writer(root) as (catalog, _):
            def identity(**args):
                return data(sdk.dc_identity_request(catalog, encode(args)))
            rows = identity(op="create", id="other", name="Other", kind="person", members=[])
            other = next(item for item in rows if item["id"] == "other")
            other_dir = Path(other["directory"])
            rows = identity(op="select", id="other", epoch=other["epoch"])
            call(root, "settings-show", code=69)
            local = next(item for item in rows if item["id"] == "local")
            identity(op="select", id="local", epoch=local["epoch"])
            assert not (other_dir / filename).exists()
    review(root, latest, "memory", "true", code=69, during=switch)
    assert file.read_bytes() == concurrent
    current = show(root)
    assert current["settings"] == latest["settings"] and current["etag"] != latest["etag"]
    contenders = []
    for name in ("system", "light"):
        args = command(root, ("settings-set", current["etag"], "theme", name), 2, "local")
        contenders.append(subprocess.Popen(args, cwd=str(base), stdin=subprocess.DEVNULL,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE))
    outcomes = [p.communicate(timeout=18) for p in contenders]
    assert sorted(p.returncode for p in contenders) == [0, 69]
    for p, (out, err) in zip(contenders, outcomes):
        result = checked("race", p.returncode, p.returncode, out, err)
        if not p.returncode:
            assert result == show(root)
    assert b"PRIVATE_CHANGED" in file.read_bytes() and not list(root.glob(".dunlin-settings-*.tmp"))
    print("PASS no locks during review, hidden-field, registry and identity ABA conflicts, two concurrent writers, one confirmed winner")


def paths(base):
    root = seed(base)
    view = show(root)
    file, other = root / filename, base / "private-file"
    other.write_bytes(gui_bytes())
    file.symlink_to(other)
    call(root, "settings-show", code=1)
    write(root, view, "theme", "dark", code=1)
    assert other.read_bytes() == gui_bytes() and file.is_symlink()
    file.unlink()
    os.link(other, file)
    call(root, "settings-show", code=1)
    file.unlink()
    os.mkfifo(file, mode=0o600)
    call(root, "settings-show", code=1)
    file.unlink()
    file.mkdir(mode=0o700)
    call(root, "settings-show", code=1)
    file.rmdir()
    bad = [b"", b"\xff", gui_bytes() + b"\x00", b"a" * 1048577]
    if mac:
        bad.extend([b"[1]", b"{}", b'{"profileID":"","theme":"system","theme":"dark","showReasoning":false}',
                    b'{"profileID":"","theme":"system","showReasoning":true,"general":false}',
                    b'{"profileID":"","theme":"system","showReasoning":true,"knowledge":{"rag":true}}',
                    b'{"profileID":"","theme":"system","showReasoning":true,"context":{"threshold":1}}',
                    b'{"profileID":"","theme":"system","showReasoning":true,"general":{"textSize":123}}'])
    else:
        bad.extend([b"theme=light\n", b"[interface]\ntheme=dark\n[interface]\n",
                    b"[interface]\n  theme=light\ntheme=dark\n", b"[interface]\nbad-line",
                    b"[interface]\nshow-reasoning=1", b"[[broken]]\nx=1", b"[interface]\nrag=TRUE\n"])
    for content in bad:
        file.write_bytes(content)
        call(root, "settings-show", code=1)
        write(root, view, "theme", "dark", code=1)
        assert file.read_bytes() == content
    if mac:
        doc = dict(theme="dark", profileID="", showReasoning=False,
                   general=dict(defaultPermissionMode="agent"), padding="")
        wire = json.dumps(doc, separators=(",", ":")).encode()
        raw = wire.replace(b'"padding":""', b'"padding":"' + b"x" * (65536-len(wire)) + b'"')
        assert len(raw) == 65536
        file.write_bytes(raw)
        shown = show(root)
        assert shown["settings"]["default-permission"] == "agent"
        assert read(root, "permissions.get", chat="second")["mode"] == "agent"
        write(root, shown, "theme", "system", code=1)
        assert file.read_bytes() == raw
        file.write_bytes(raw+b" ")
        assert read(root, "permissions.get", chat="second")["mode"] == "request"
        call(root, "settings-show", code=1)
        write(root, shown, "theme", "dark", code=1)
        assert file.read_bytes() == raw+b" "
        (root / "guest.locked").write_bytes(b"locked")
        call(root, "settings-show", code=69)
    else:
        raw = b"[other]\nname=PRIVATE_OLD"
        file.write_bytes(raw)
        changed = write(root, show(root), "theme", "light")
        assert changed["settings"]["theme"] == "light"
        assert file.read_bytes() == raw + b"\n[interface]\ntheme=light\n"
        file.write_bytes(b"#"+b"x"*1048575)
        write(root, show(root), "theme", "dark", code=1)
        assert file.stat().st_size == 1048576
    assert other.read_bytes() == gui_bytes()
    print("PASS no links, FIFO, directories, invalid encoding, malformed and duplicate input, byte limits including permission fallback")


def themes(base):
    root = seed(base)
    path = base / "theme"
    path.mkdir(mode=0o700)
    manifest = dict(protocol="dunlin.extension", major=1, packageId="pref-theme", version="1.0.0", kind="theme",
                    displayName="PRIVATE_LABEL", engines=dict(dunlin="desktop@1", host="native-theme"),
                    platforms=["macos", "linux"], architectures=["arm64", "x86_64"], capabilities=[],
                    requires=[], dependencies=[], theme=dict(scheme="dark", tokens=dict(accent="#7755ff")))
    (path/"dunlin.json").write_bytes(encode(manifest))
    with writer(root) as (_, db):
        imported = data(sdk.dc_extensions_call(db, encode(dict(op="extensions.import", path=str(path))), None))
        assert len(imported) == 1 and imported[0]["package"] == "pref-theme"
        rows = data(sdk.dc_extensions_call(db, encode(dict(op="extensions.themes")), None))
        theme, = rows
        items = call(root, "settings-themes")["themes"]
        assert items == [dict(id=theme["id"], scheme="dark")]
    view = show(root)
    bad = "extension:" + "0"*64 + ":" + "1"*64
    review(root, view, "theme", bad, code=1)
    assert show(root) == view and not (root / filename).exists()
    # 陈旧的本地主题记录不能仅凭同值重提交被认作可用。
    file = root / filename
    file.write_bytes(gui_bytes().replace(b"dark", bad.encode()))
    stale = show(root)
    review(root, stale, "theme", bad, code=1)
    assert show(root) == stale
    file.unlink()
    result = review(root, view, "theme", theme["id"])
    assert result["settings"]["theme"] == theme["id"] and result == show(root)
    file.write_bytes(gui_bytes().replace(b"dark", b"plugin:PRIVATE_FUTURE"))
    assert show(root)["settings"]["theme"] == "custom"
    write(root, show(root), "text-size", "standard")
    assert b"plugin:PRIVATE_FUTURE" in file.read_bytes()
    print("PASS installed native theme list matches SDK, selected theme rechecked, runtime-only plugin values kept private")


def mismatch(base):
    root = seed(base, b"other")
    call(root, "settings-show", code=69)
    call(root, "settings-explain", code=69)
    call(root, "settings-set", "0"*64, "theme", "dark", rev=1, code=69)
    assert not (root / filename).exists()
    print("PASS mismatched bound storage owner denied before preference read or write")


def run(*cases):
    with tempfile.TemporaryDirectory(prefix="prefs-") as tmp:
        base = Path(tmp).resolve()
        for name in ("home", "config", "data", "tmp", "cache", "state"):
            (base / name).mkdir(mode=0o700)
        for key in tuple(os.environ):
            if key.startswith(("DUNLIN_", "DBUS_", "OPENAI_", "ANTHROPIC_")) or key in ("DISPLAY", "WAYLAND_DISPLAY"):
                os.environ.pop(key)
        os.environ.update(HOME=str(base/"home"), CFFIXED_USER_HOME=str(base/"home"), TMPDIR=str(base/"tmp"),
                          XDG_CONFIG_HOME=str(base/"config"), XDG_DATA_HOME=str(base/"data"),
                          XDG_CACHE_HOME=str(base/"cache"), XDG_STATE_HOME=str(base/"state"))
        # 英文审批断言不跟随测试机的界面语言。跨端语言变更另用真实设置窗口验证。
        if mac:
            os.environ["DUNLIN_LANGUAGE"] = "en-US"
        for case in cases:
            folder = base / case.__name__
            folder.mkdir(mode=0o700)
            case(folder)


if __name__ == "__main__":
    run(first_use, roundtrip, guards, permissions, races, paths, themes, mismatch, *([] if mac else [gtk_default]))
