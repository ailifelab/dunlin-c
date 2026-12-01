"""Observe effect disclosure through the actual private Command endpoint."""
import ctypes as C
from contextlib import contextmanager
import json
import os
from pathlib import Path
import socket
import sys
import tempfile


lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
ptr, text = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ("open_modes", [text, C.c_int, C.c_int], ptr),
    ("close", [ptr], None),
    ("catalog", [ptr, text, C.c_int], C.c_int),
    ("take", [ptr], ptr),
    ("bind", [ptr, text, text, text, text], C.c_int),
    ("progress", [ptr, text, text], C.c_int),
    ("finish", [ptr, text, text, text, C.c_size_t, C.c_int], C.c_int),
):
    method = getattr(lib, "dc_native_service_" + name)
    method.argtypes, method.restype = arguments, result
lib.dc_free.argtypes = [ptr]
lib.dc_free.restype = None


@contextmanager
def owner(root):
    host = lib.dc_native_service_open_modes(os.fsencode(root), 0, 1)
    assert host
    try:
        catalog = {
            "providers": [{"id": "provider", "routeID": "owned", "name": "Owned provider"}],
            "models": [{"id": "profile", "providerID": "provider", "model": "owned-model",
                        "name": "Owned model"}],
            "projects": [],
        }
        assert lib.dc_native_service_catalog(host, json.dumps(catalog).encode(), 1)
        descriptor = json.loads((root / "command-server.json").read_text())
        with socket.socket(socket.AF_UNIX) as peer:
            peer.settimeout(3)
            peer.connect(descriptor["socket"])
            with peer.makefile("rwb") as stream:
                sequence = 0

                def rpc(method, **settings):
                    nonlocal sequence
                    sequence += 1
                    request = dict(jsonrpc="2.0", id=sequence, method="dunlin/command/" + method,
                                   params=settings)
                    stream.write(json.dumps(request).encode() + b"\n")
                    stream.flush()
                    response = json.loads(stream.readline())
                    assert response["id"] == sequence and response.get("result", {}).get("ok"), response
                    return response["result"]["data"]

                yield host, rpc
    finally:
        lib.dc_native_service_close(host)


def take(host, task):
    raw = lib.dc_native_service_take(host)
    assert raw
    try:
        assert json.loads(C.string_at(raw))["id"] == task
    finally:
        lib.dc_free(raw)


def submit(rpc, request):
    return rpc("start", request_id=request, provider="owned", model="owned-model",
               prompt="Owned input")["id"]


def start(host, rpc, request):
    task = submit(rpc, request)
    take(host, task)
    return task


def phase(host, task, value):
    assert lib.dc_native_service_progress(host, task.encode(), value.encode())


def finish(host, task, state):
    assert lib.dc_native_service_finish(host, task.encode(), state.encode(), b"fixture", 7, 0)


def status(rpc, task, state, effects):
    result = rpc("status", task_id=task)
    assert result["state"] == state and result["effects_may_have_occurred"] is effects, result
    return result


with tempfile.TemporaryDirectory(prefix="dunlin-effect-checkpoint-") as directory:
    root = Path(directory)
    with owner(root) as (host, rpc):
        refused = start(host, rpc, "refused")
        phase(host, refused, "waiting_credential")
        status(rpc, refused, "waiting_credential", False)
        finish(host, refused, "failed")
        status(rpc, refused, "failed", False)

        legacy = start(host, rpc, "legacy")
        finish(host, legacy, "failed")
        status(rpc, legacy, "failed", True)

        active = start(host, rpc, "active")
        assert lib.dc_native_service_bind(host, active.encode(), b"owned-chat", b"profile", b"")
        phase(host, active, "waiting_credential")
        phase(host, active, "running")
        status(rpc, active, "running", True)
        phase(host, active, "waiting_approval")
        status(rpc, active, "waiting_approval", True)
        finish(host, active, "waiting_budget")
        assert rpc("continue", task_id=active, request_id="resume")["id"] == active
        take(host, active)
        phase(host, active, "waiting_credential")
        status(rpc, active, "waiting_credential", True)
        finish(host, active, "failed")
        status(rpc, active, "failed", True)

        interrupted = start(host, rpc, "interrupted")
        phase(host, interrupted, "waiting_credential")
    with owner(root) as (host, rpc):
        assert not lib.dc_native_service_take(host)
        assert status(rpc, interrupted, "interrupted", False)["native_recovery_required"]
        status(rpc, refused, "failed", False)
        status(rpc, active, "failed", True)
        status(rpc, legacy, "failed", True)
        assert submit(rpc, "interrupted") == interrupted
        assert not lib.dc_native_service_take(host)

print("PASS credential preflight has no model/tool effects, executed and legacy tasks remain conservative, no replay after owner reopen")
