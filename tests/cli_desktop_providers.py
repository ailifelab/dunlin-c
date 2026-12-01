"""Shared SDK reads while both identity and configuration writer leases remain held."""
import ctypes as C
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from desktop_fixture_sqlite import isolated_sqlite as sqlite3


cli, sdk = [str(Path(argument).resolve()) for argument in sys.argv[1:]]
library = C.CDLL(sdk)
Pointer, String = C.c_void_p, C.c_char_p
for name, arguments, result in [
    ("dc_identity_open", [String], Pointer), ("dc_identity_close", [Pointer], None),
    ("dc_identity_request", [Pointer, String], Pointer), ("dc_open", [String], Pointer),
    ("dc_close", [Pointer], None), ("dc_free", [Pointer], None),
    ("dc_workspace_request", [Pointer, String], Pointer),
    ("dc_add_chat", [Pointer, String, String, String], C.c_int),
    ("dc_run", [Pointer, String, String, String, Pointer], Pointer),
    ("dc_native_service_open_modes", [String, C.c_int, C.c_int], Pointer),
    ("dc_native_service_close", [Pointer], None),
    ("dc_native_service_catalog", [Pointer, String, C.c_int], C.c_int),
    ("dc_native_service_take", [Pointer], Pointer),
    ("dc_native_service_bind", [Pointer, String, String, String, String], C.c_int),
    ("dc_native_service_finish", [Pointer, String, String, String, C.c_size_t, C.c_int], C.c_int),
]:
    function = getattr(library, name)
    function.argtypes, function.restype = arguments, result


def response(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        library.dc_free(raw)

def value(raw):
    record = response(raw)
    assert record["ok"], record
    return record["data"]


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    catalog = library.dc_identity_open(str(root).encode())
    assert catalog

    def identity(operation, **fields):
        return value(library.dc_identity_request(catalog, json.dumps(dict(op=operation, **fields)).encode()))

    def invoke(*arguments, **options):
        result = subprocess.run([cli, *arguments], cwd=temporary, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                timeout=15)
        assert result.returncode == options.get("code", 0), result.stderr
        return result.stdout

    rows = identity("create", id="secondary", name="Fixture secondary", kind="person", members=[])
    stores = {}
    try:
        for row in rows:
            key = row["id"]
            store = library.dc_open(row["directory"].encode())
            assert store
            stores[key] = store
            endpoint = "http://127.0.0.1:9/private-" + key
            provider = dict(id=key, name="Provider " + key, endpoint=endpoint, protocolName="chat",
                            credentialID="opaque-" + key, credentialRevision=1)
            model = dict(id="model-" + key, model="fixture-" + key, name="Model " + key, providerID=key,
                         endpoint=endpoint, protocolName="chat", credentialID="opaque-" + key,
                         credentialRevision=1, maxOutput=512)
            value(library.dc_workspace_request(store, json.dumps(dict(op="config.save", revision=0,
                                                                          providers=[provider], models=[model])).encode()))
        invoke("providers", code=64)
        invoke("--desktop-data", ".", "providers", code=64)
        invoke("--desktop-data", str(root / "missing"), "providers", code=64)
        invoke("--desktop-data", str(root), "run", "no effect", code=64)
        for key in ("local", "secondary"):
            output = invoke("--desktop-data", str(root), "providers")
            result = json.loads(output)
            assert result["identity"] == key and result["revision"] == 1
            assert result["providers"] == [dict(id=key, name="Provider " + key, protocolName="chat")]
            assert result["models"] == [dict(id="model-" + key, model="fixture-" + key,
                                            name="Model " + key, providerID=key, protocolName="chat")]
            for pattern in (b"private-", b"opaque-", b"credential", b"127.0.0.1", b"connectionTests"):
                assert pattern not in output
            if key == "local":
                active = next(row for row in rows if row["selected"])
                identity("select", id="secondary", epoch=active["epoch"])
        for key, store in stores.items():
            assert value(library.dc_workspace_request(store, b'{"op":"config.list"}'))["revision"] == 1, key
        selected = next(row for row in identity("list") if row["selected"])
        selected_store = stores["secondary"]
        workdir = root / "owned-project"
        workdir.mkdir()
        assert library.dc_add_chat(selected_store, b"owned-chat", b"Fixture chat", str(workdir).encode())

        def host(operation, **fields):
            return response(library.dc_workspace_request(selected_store, json.dumps(dict(op=operation, **fields)).encode()))

        assert host("chats.update", id="owned-chat", field="model", value="model-secondary")["ok"]
        binding = host("native.followup.basis", chat="owned-chat")
        assert binding["ok"] and binding["data"]["model"] == "model-secondary"
        assert host("chats.update", id="owned-chat", field="archived", value=True)["ok"]
        assert not host("native.followup.basis", chat="owned-chat")["ok"]
        assert host("chats.update", id="owned-chat", field="archived", value=False)["ok"]
        assert host("chats.update", id="owned-chat", field="model", value="new-model")["ok"]
        stale = dict(desktop_profile_id="model-secondary", desktop_followup_basis=binding["data"]["basis"])
        guarded = response(library.dc_run(selected_store, b"owned-chat", json.dumps(stale).encode(), b"must not run", None))
        assert guarded["status"] == "busy", guarded
        with sqlite3.connect(Path(selected["directory"]) / "conversations.sqlite") as sql:
            sql.create_function("dunlin_workspace_writer_v1", 0, lambda: 1)
            for flags in (dict(active=True), dict(active=False, pending="pending-tool"), dict(active=False, status=5)):
                fixture = dict(version=2, messages=[], **flags)
                sql.execute("UPDATE chats SET state=? WHERE id='owned-chat'", (json.dumps(fixture),))
                sql.commit()
                denied = host("native.followup.basis", chat="owned-chat")
                assert denied.get("error") == "chat_not_ready_for_followup", (fixture, denied)
            sql.execute("UPDATE chats SET state=NULL WHERE id='owned-chat'")
        invoke("--desktop-data", str(root), "catalog", code=69)
        owner = library.dc_native_service_open_modes(selected["directory"].encode(), 0, 1)
        assert owner
        try:
            public = dict(providers=[dict(id="secondary", routeID="route", name="Provider")],
                          models=[dict(id="model-secondary", providerID="secondary",
                                       model="fixture-secondary", name="Model")], projects=[])
            assert library.dc_native_service_catalog(owner, json.dumps(public).encode(), 1)
            def command(*args, **options):
                return json.loads(invoke("--desktop-data", str(root), *args, **options))
            assert command("catalog")["ok"]
            submitted = command("start", "route", "fixture-secondary", "stable-request", "Owned task")
            task = submitted["data"]["id"]
            assert command("start", "route", "fixture-secondary", "stable-request", "Owned task")["data"]["id"] == task
            work = library.dc_native_service_take(owner)
            assert work
            try:
                admitted = json.loads(C.string_at(work))
                assert admitted["model_id"] == "model-secondary" and admitted["tools"] == "none"
                assert admitted["origin"] == "command" and admitted["prompt"] == "Owned task"
            finally:
                library.dc_free(work)
            assert not library.dc_native_service_take(owner)
            command("start", "route", "fixture-secondary", "stable-request", "Different task", code=1)
            assert "error" in command("start", "unknown", "fixture-secondary", "other", "Owned task", code=1)
            assert library.dc_native_service_bind(owner, task.encode(), b"owned-chat", b"model-secondary", b"")
            assert library.dc_native_service_finish(owner, task.encode(), b"waiting_budget", b"Paused", 6, 0)
            assert command("continue", task, "continue-owned")["ok"]
            assert command("continue", task, "continue-owned")["data"]["id"] == task
            continuation=library.dc_native_service_take(owner)
            assert continuation
            try:
                resumed=json.loads(C.string_at(continuation))
                assert resumed["operation"] == "continue" and resumed["chat_id"] == "owned-chat"
                assert resumed["bound_model_id"] == "model-secondary" and resumed["origin"] == "command"
            finally:
                library.dc_free(continuation)
            assert not library.dc_native_service_take(owner)
            assert library.dc_native_service_finish(owner, task.encode(), b"completed", b"Owned result", 12, 1)
            assert command("status", task)["data"]["text"] == "Owned result"
            part=command("status", task, "0", "5")["data"]
            assert part["text"] == "Owned" and part["next_offset"] == 5 and part["has_more"]
            assert command("status", task, "5", "20")["data"]["text"] == " result"
            invoke("--desktop-data", str(root), "status", task, "-1", code=64)
            command("continue", task, "after-complete", code=1)
            followup = command("followup", "owned-chat", "followup-owned", "Ask one more thing")["data"]["id"]
            assert command("followup", "owned-chat", "followup-owned", "Ask one more thing", "none")["data"]["id"] == followup
            assert not command("followup", "other-chat", "followup-owned", "Ask one more thing", code=1)["ok"]
            assert not command("followup", "owned-chat", "followup-owned", "Different input", code=1)["ok"]
            assert not command("followup", "owned-chat", "followup-owned", "Ask one more thing", "ask", code=1)["ok"]
            work = library.dc_native_service_take(owner)
            assert work
            try:
                admitted = json.loads(C.string_at(work))
                assert admitted["operation"] == "followup" and admitted["target_chat_id"] == "owned-chat"
                assert admitted["tools"] == "none" and admitted["prompt"] == "Ask one more thing"
            finally:
                library.dc_free(work)
            assert not library.dc_native_service_bind(owner, followup.encode(), b"other-chat", b"model-secondary", b"")
            assert library.dc_native_service_bind(owner, followup.encode(), b"owned-chat", b"model-secondary", b"")
            assert library.dc_native_service_finish(owner, followup.encode(), b"completed", b"Followup", 8, 0)
            assert command("status", followup)["data"]["chat_id"] == "owned-chat"
            pending = command("start", "route", "fixture-secondary", "cancel-request", "Cancel me")["data"]["id"]
            assert command("cancel", pending)["ok"]
            assert not library.dc_native_service_take(owner)
            assert not (Path(selected["directory"]) / "mcp-server.json").exists()
        finally:
            library.dc_native_service_close(owner)
    finally:
        for store in stores.values():
            library.dc_close(store)
        library.dc_identity_close(catalog)
print("PASS actual shared C registry, live writer leases, selected identity, redaction and command scope.")
