"""Exercise actual C admission, rotation, retry and cold recovery against a local HTTP peer."""
from contextlib import closing
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread

from desktop_skill_draft_management import SDK, wire


old_value = b"owned-fixture-old-bearer"
new_value = b"owned-fixture-new-bearer"
pointer, string = C.c_void_p, C.c_char_p


def interface(sdk):
    for name, args, result in [
        ("dc_bind_identity", [pointer, string], C.c_int),
        ("dc_open_agent_worker", [pointer], pointer),
        ("dc_run_with_secret", [pointer, string, string, string, pointer, string], pointer),
        ("dc_retry_chat_turn", [pointer, string, string, string, pointer, string], pointer),
        ("dc_identity_credential_check", [string, string], pointer),
        ("dc_agent_mail_request", [pointer, string], pointer),
        ("dc_run_message_with_inbox_knowledge",
         [pointer, string, string, string, pointer, string, string, pointer, pointer, string, pointer], pointer),
    ]:
        function = getattr(sdk.lib, name)
        function.argtypes, function.restype = args, result


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.server.observed.append((
            self.path, self.headers.get("Authorization", ""),
        ))
        behavior = self.server.behavior
        self.server.entered.set()
        if behavior == "hold":
            assert self.server.release.wait(12)
        if behavior == "fail":
            self.send_error(401)
            return
        body = wire(dict(choices=[dict(index=0, message=dict(role="assistant", content="Owned credential fixture"),
                                       finish_reason="stop")]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except BrokenPipeError:
            pass


def run(sdk, store, configuration, secret, text=None, retry=None):
    raw = wire(configuration)
    if retry:
        return sdk.take(sdk.lib.dc_retry_chat_turn(store, b"chat", raw, retry.encode(), None, secret))
    return sdk.take(sdk.lib.dc_run_with_secret(store, b"chat", raw, text, None, secret))


def scenario(sdk, root, server, kind, linked):
    connection = "provider" if linked else "standalone"
    state = root / (kind + "-" + connection)
    state.mkdir(mode=0o700)
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store and sdk.lib.dc_bind_identity(store, b"local")
    endpoint = f"http://127.0.0.1:{server.server_port}"
    profile = dict(id="model", name="Fixture", model="fixture", endpoint=endpoint + "/original",
                   protocolName="chat", maxOutput=512, authentication="bearer",
                   credentialID="old-reference", credentialRevision=1)
    providers = []
    if linked:
        profile["providerID"] = "provider"
        providers.append(dict(id="provider", name="Fixture provider", endpoint=profile["endpoint"],
                              protocolName="chat", authentication="bearer",
                              credentialID=profile["credentialID"], credentialRevision=1))

    def request(op, **fields):
        return sdk.request(store, op, **fields)

    def registry():
        return sdk.get(store, "config.list")

    def selected():
        return dict(sdk.get(store, "config.model", id="model", revision=registry()["revision"]), stream=False)

    # 两个产品的维护请求必须绑定当前宿主、确切路由与版本，不能被普通查询当成授权。
    def maintenance(**changes):
        fields = dict(principal="local", section="providers" if linked else "models",
                      id="provider" if linked else "model", reference="old-reference", revision=1)
        return request("config.credentialMaintenance", **dict(fields, **changes))

    def rotate(endpoint_suffix="/original"):
        url = endpoint + endpoint_suffix
        new = dict(credentialID="new-reference", credentialRevision=2, endpoint=url)
        data = request("config.save", revision=1, models=[dict(profile, **new)],
                       providers=[dict(p, **new) for p in providers])
        assert data["ok"], data.get("error")
        assert selected()["desktop_credential_id"] == "new-reference"

    def pin(retry=None):
        fields = dict(chat="chat", profile="model", principal="local")
        if retry:
            fields["retry"] = retry
            assert not request("config.turnCredential", **dict(fields, retry="stale"))["ok"]
        assert not request("config.turnCredential", **dict(fields, principal="other"))["ok"]
        assert not request("config.turnCredential", **dict(fields, chat="unrelated"))["ok"]
        pinned = sdk.get(store, "config.turnCredential", **fields)
        assert pinned["desktop_credential_id"] == "old-reference"
        assert pinned["desktop_credential_revision"] == 1
        assert pinned["base_url"] == endpoint + "/original"
        assert pinned["desktop_auth"] == "bearer"
        assert sdk.get(store, "config.credentialRetained", principal="local", reference="old-reference")
        credential = sdk.take(sdk.lib.dc_identity_credential_check(os.fsencode(state), b"old-reference"))
        assert not credential["ok"]
        return dict(selected(), **pinned)

    def no_deletion():
        denied = request("config.save", revision=registry()["revision"], models=[], providers=[])
        assert denied.get("error") == "configuration_active_route", denied.get("error")

    sdk.get(store, "config.save", revision=0, models=[profile], providers=providers)
    assert maintenance()["ok"]
    for changes in [dict(principal="other"), dict(section="unrelated"), dict(id="wrong"),
                    dict(reference="wrong"), dict(revision=0), dict(revision="1")]:
        assert not maintenance(**changes)["ok"]
    if linked:
        assert not maintenance(section="models", id="model")["ok"]
    assert sdk.lib.dc_add_chat(store, b"chat", b"Owned fixture", b"")
    sdk.get(store, "chats.update", id="chat", field="model", value="model")
    server.observed.clear()
    server.entered.clear()
    server.release.clear()
    original = selected()
    if kind == "live":
        server.behavior = "hold"
        worker = sdk.lib.dc_open_agent_worker(store)
        assert worker
        result = []
        thread = Thread(target=lambda: result.append(run(sdk, worker, original, old_value, b"Hold this turn")))
        thread.start()
        try:
            assert server.entered.wait(6)
            assert maintenance().get("error") == "credential_retained_or_unavailable"
            rotate("/updated")
            assert not maintenance()["ok"]
            pin()
            no_deletion()
        finally:
            server.release.set()
            thread.join(12)
            assert not thread.is_alive()
            sdk.lib.dc_close(worker)
        assert result[0]["status"] == "completed", result[0].get("text")
    elif kind == "reopen":
        server.behavior = "hold"
        sdk.lib.dc_close(store)
        child = subprocess.Popen([sys.executable, "-B", __file__, str(sdk.path), "--child", str(state), wire(original)])
        try:
            assert server.entered.wait(6)
        finally:
            child.kill()
            child.wait(timeout=5)
            server.release.set()
        store = sdk.lib.dc_open(os.fsencode(state))
        assert store
        assert maintenance().get("error") == "credential_retained_or_unavailable"
        rotate()
        prior = pin()
        no_deletion()
        assert run(sdk, store, selected(), new_value)["status"] == "busy"
        assert len(server.observed) == 1
        server.behavior = "answer"
        assert run(sdk, store, prior, old_value)["status"] == "completed"
    else:
        server.behavior = "fail"
        assert run(sdk, store, original, old_value, b"Retry this turn")["status"] == "failed"
        with closing(sqlite3.connect(state / "conversations.sqlite")) as db:
            retry, = db.execute("SELECT id FROM run_records WHERE chat='chat'").fetchone()
        rotate("/updated")
        prior = pin(retry)
        assert run(sdk, store, selected(), new_value, retry=retry)["status"] == "busy"
        assert len(server.observed) == 1
        server.behavior = "answer"
        assert run(sdk, store, prior, old_value, retry=retry)["status"] == "completed"

    server.behavior = "answer"
    assert run(sdk, store, selected(), new_value, b"New turn")["status"] == "completed"
    expected = [("/original/chat/completions", "Bearer " + old_value.decode())]
    if kind != "live":
        expected += expected[:]
    next_route = "/original" if kind == "reopen" else "/updated"
    expected.append((next_route + "/chat/completions", "Bearer " + new_value.decode()))
    assert server.observed == expected, "the peer received a credential on the wrong request"
    with closing(sqlite3.connect(state / "conversations.sqlite")) as db:
        snapshots = db.execute("SELECT snapshot FROM run_records").fetchall()
    assert all(old_value.decode() not in raw and new_value.decode() not in raw for raw, in snapshots)
    assert not sdk.get(store, "config.credentialRetained", principal="local", reference="old-reference")
    sdk.lib.dc_close(store)
    print(f"PASS {kind} ({connection}): original bearer for previous turn, replacement bearer for fresh turn", flush=True)


def inbox(sdk, root, server, available):
    state = root / ("inbox" if available else "inbox-missing")
    state.mkdir(mode=0o700)
    workspace = state / "workspace"
    workspace.mkdir()
    directory = state / "state"
    directory.mkdir(mode=0o700)
    store = sdk.lib.dc_open(os.fsencode(directory))
    assert store
    endpoint = f"http://127.0.0.1:{server.server_port}/inbox"
    model = dict(id="model", name="Inbox fixture", model="fixture", endpoint=endpoint, maxOutput=512,
                 protocolName="chat", authentication="bearer", credentialID="old-reference", credentialRevision=1)
    sdk.get(store, "config.save", revision=0, models=[model], providers=[])
    sdk.get(store, "projects.create", id="project", name="Owned project", path=str(workspace),
            instructions="", model="model", policy="ask", context=[])
    for name in ("sender", "receiver"):
        sdk.get(store, "agents.create", id=name, project="project", model="model", task="Fixture",
                revision=1, chat="", parent="")
    settings = dict(sdk.get(store, "config.model", id="model", revision=1), stream=False,
                    desktop_inbox_profile="dsh-rc3")
    worker = sdk.lib.dc_open_agent_worker(store)
    assert worker

    strdup = C.CDLL(None).strdup
    strdup.argtypes, strdup.restype = [string], pointer
    lookup = C.CFUNCTYPE(C.c_int, pointer, string, C.POINTER(pointer))
    lookups = []

    @lookup
    def load(_, reference, destination):
        lookups.append(reference)
        if reference == b"new-reference" and available:
            destination[0] = strdup(new_value)
            return bool(destination[0])
        return 0

    class Vault(C.Structure):
        _fields_ = [("user", pointer), ("load", lookup), ("save", pointer)]

    vault = Vault(None, load, None)
    server.entered.clear()
    server.release.clear()
    server.observed.clear()
    server.behavior = "hold"
    result = []

    def execute():
        result.append(sdk.take(sdk.lib.dc_run_message_with_inbox_knowledge(
            worker, b"agent-receiver", wire(settings), b"Owned initial chat", None, old_value,
            None, None, C.byref(vault), None, None)))

    thread = Thread(target=execute)
    thread.start()
    try:
        assert server.entered.wait(6)
        sdk.get(store, "config.save", revision=1, providers=[],
                models=[dict(model, credentialID="new-reference", credentialRevision=2)])
        mail = dict(op="agents.send", project="project", id="owned-mail", sender="agent-sender",
                    receiver="agent-receiver", target="next-turn", text="Owned queued question")
        assert sdk.take(sdk.lib.dc_agent_mail_request(store, wire(mail)))["ok"]
    finally:
        server.behavior = "answer"
        server.release.set()
        thread.join(12)
        assert not thread.is_alive()
        sdk.lib.dc_close(worker)

    assert result[0]["status"] == "completed"
    assert lookups == [b"new-reference"]
    destination = "/inbox/chat/completions"
    expected = [(destination, "Bearer " + old_value.decode())]
    if available:
        expected.append((destination, "Bearer " + new_value.decode()))
    assert server.observed == expected, "an inbox turn used the wrong credential"
    mail, = sdk.get(store, "agents.messages", project="project")
    assert mail["state"] == ("consumed" if available else "pending")
    sdk.lib.dc_close(store)
    print("PASS next inbox turn uses the committed credential" if available else
          "PASS unavailable rotated inbox credential leaves the input pending", flush=True)


def rotation_receipts(sdk, tmp):
    # 只向隔离 C 存储提交合成引用，不打开任何平台密钥库。
    for label in ("model", "linked", "prior-alias", "current-alias", "legacy", "unmarked", "wrong-route", "other-key"):
        state = tmp / ("rotation-" + label)
        state.mkdir(mode=0o700)
        store = sdk.lib.dc_open(os.fsencode(state))
        assert store and sdk.lib.dc_bind_identity(store, b"local")
        try:
            old = "ck" + "1" * 32 if label != "legacy" else "older-reference"
            new = "ck" + "2" * 32
            current = dict(endpoint="https://example.invalid/v1", protocolName="chat", authentication="bearer",
                           credentialID=old, credentialRevision=1)
            provider = dict(current, id="p", name="provider")
            model = dict(current, id="m", name="first", model="wire", maxOutput=256)
            extra = dict(model, id="x", name="other", model="other")
            linked = label == "linked"
            if linked:
                model["providerID"] = "p"
            sdk.get(store, "config.save", revision=0, models=[model, extra] if label == "prior-alias" else [model],
                    providers=[provider] if linked else [])
            rotation = dict(id="p" if linked else "m", section="providers" if linked else "models", replacement=new)
            if label == "wrong-route":
                rotation["id"] = "x"
            if label == "other-key":
                rotation["replacement"] = "unrelated"
            for row in (provider, model):
                row.update(credentialID=new, credentialRevision=2)
            fields = dict(providers=[provider] if linked else [],
                          models=[model, extra] if label == "current-alias" else [model])
            if label != "unmarked":
                fields["credentialRotation"] = rotation
            failed = sdk.request(store, "config.save", revision=0, **fields)
            assert not failed["ok"] and "retiredCredential" not in str(failed)
            saved = sdk.get(store, "config.save", revision=1, **fields)
            assert saved.get("retiredCredential") == (old if label in ("model", "linked") else None), label
            assert "retiredCredential" not in sdk.get(store, "config.list")
        finally:
            sdk.lib.dc_close(store)
    print("PASS 一次性轮换回执，独立与关联连接、失败提交、新旧别名、隐式授权和错误绑定保护", flush=True)


def main():
    sdk_path = Path(sys.argv[1]).resolve()
    sdk = SDK(sdk_path)
    sdk.path = sdk_path
    interface(sdk)
    if len(sys.argv) > 2:
        assert sys.argv[2] == "--child"
        store = sdk.lib.dc_open(os.fsencode(sys.argv[3]))
        assert store
        run(sdk, store, json.loads(sys.argv[4]), old_value, b"Interrupted turn")
        raise AssertionError("the child returned before it was stopped")
    with TemporaryDirectory(prefix="dunlin-credential-turn-") as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
        server.entered, server.release, server.observed = Event(), Event(), []
        server_thread = Thread(target=server.serve_forever, daemon=True)
        server_thread.start()
        try:
            rotation_receipts(sdk, Path(tmp))
            for kind, linked in [("live", True), ("live", False), ("reopen", False), ("retry", True)]:
                scenario(sdk, Path(tmp), server, kind, linked)
            print("PASS 维护操作核对归属、版本、主从连接、运行中的回合和冷恢复", flush=True)
            for available in (True, False):
                inbox(sdk, Path(tmp), server, available)
        finally:
            server.shutdown()
            server_thread.join()


if __name__ == "__main__":
    main()
