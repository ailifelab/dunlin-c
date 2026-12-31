"""共享任务服务的真实 Unix 连接、完整选型和分页边界，全部使用临时身份。"""
from contextlib import contextmanager
import ctypes as C
import json
import os
from pathlib import Path
import socket
import sys
import tempfile

FRAME = 1048576
PRIVATE = "PRIVATE_CONFIG_NEVER_EXPORT"
lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
libc = C.CDLL(None)
P, S, I = C.c_void_p, C.c_char_p, C.c_int
libc.free.argtypes = [P]
libc.strdup.argtypes, libc.strdup.restype = [S], P


class Options(C.Structure):
    _fields_ = [("journal", S), ("namespace", S), ("mcp", I), ("command", I)]


for name, args, result in (
    ("open_with_options", [S, C.POINTER(Options)], P),
    ("close", [P], None), ("catalog", [P, S, I], I), ("take", [P], P),
    ("cancelled", [P, S], I), ("bind", [P, S, S, S, S], I),
    ("finish", [P, S, S, S, C.c_size_t, I], I),
):
    method = getattr(lib, "dc_native_service_" + name)
    method.argtypes, method.restype = args, result


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def consume(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        libc.free(ptr)


def fixture(n=132, providers=1, projects=1, long=False):
    return dict(
        providers=[dict(id=f"p{i}", routeID=f"r{i}", name=f"服务 {i}", endpoint=PRIVATE)
                   for i in range(providers)],
        models=[dict(id=f"m{i}", providerID=f"p{providers-1}", name=f"模型 {i}",
                     model=str(i).zfill(512) if long else f"wire{i}", credentialID=PRIVATE)
                for i in range(n)],
        projects=[dict(id=f"j{i}", name="项"*80 if long else "测试", available=True, path=PRIVATE)
                  for i in range(projects)])


def legacy():
    # 用只有原来两个成员的宿主观察实际入参及调用顺序。
    callback = C.CFUNCTYPE(P, P, S, S)
    calls = []

    class Host(C.Structure):
        _fields_ = [("user", P), ("call", callback)]

    @callback
    def call(_, op, arguments):
        calls.append((op, json.loads(arguments)))
        data = fixture(1) if op == b"catalog" else {"id": "legacy"}
        return libc.strdup(encode(dict(ok=True, data=data)))

    host = Host(None, call)
    lib.dc_command_handle.argtypes = [C.POINTER(Host), S, C.c_size_t]
    lib.dc_command_handle.restype = P
    query = encode(dict(jsonrpc="2.0", id=1, method="dunlin/command/start",
                        params=dict(provider="r0", model="wire0", prompt="q", request_id="old")))
    result = consume(lib.dc_command_handle(C.byref(host), query, len(query)))
    assert result["result"]["data"]["id"] == "legacy"
    assert calls == [(b"catalog", {}), (b"start", dict(model_id="m0", prompt="q", request_id="old", tools="ask"))]
    print("PASS v1 host callback sequence and original model_id")


class Session:
    def __init__(self, service, channel):
        self.service = service
        self.channel = channel

    def rpc(self, method, params, ident=1):
        frame = encode(dict(jsonrpc="2.0", id=ident, method=method, params=params)) + b"\n"
        assert len(frame) <= FRAME
        self.channel.write(frame)
        self.channel.flush()
        line = self.channel.readline(FRAME + 1)
        assert len(line) <= FRAME and line.endswith(b"\n") and PRIVATE.encode() not in line
        value = json.loads(line)
        assert value["id"] == ident
        return value

    def cmd(self, method, **params):
        return self.rpc("dunlin/command/" + method, params)["result"]

    def page(self, section="models", offset=0, limit=100, **params):
        result = self.cmd("catalog", section=section, offset=offset, limit=limit, **params)
        assert result["ok"], result
        data = result["data"]
        assert set(data) == {section, "snapshot", "next_offset", "has_more"}
        assert isinstance(data["snapshot"], str) and data["snapshot"]
        assert data["next_offset"] == offset + len(data[section]) and len(data[section]) <= limit
        assert type(data["has_more"]) is bool and (not data["has_more"] or data["next_offset"] > offset)
        return data

    def mcp(self, error=None):
        result = self.rpc("tools/call", dict(name="dunlin_catalog", arguments={}))["result"]
        assert result["isError"] is bool(error)
        data = json.loads(result["content"][0]["text"])
        if error:
            assert data == {"error": error}, data
        return data

    def publish(self, data, ready=1):
        assert lib.dc_native_service_catalog(self.service, encode(data), ready)

    def start(self, request, model, provider="r0"):
        result = self.cmd("start", request_id=request, provider=provider, model=model, prompt="owned", tools="none")
        assert result["ok"], result
        return result["data"]["id"]

    def take(self, task, model):
        item = consume(lib.dc_native_service_take(self.service))
        assert item["id"] == task and item["model_id"] == model and item["tools"] == "none"
        assert not lib.dc_native_service_take(self.service)
        assert PRIVATE not in str(item) and not ({"provider", "model", "snapshot"} & item.keys())

    def finish(self, task, state=b"completed"):
        assert lib.dc_native_service_finish(self.service, task.encode(), state, b"result", 6, 0)
        assert self.cmd("status", task_id=task)["data"]["state"] == state.decode()


@contextmanager
def owner(root):
    opts = Options(b"CatalogJobs", b"qa20-cat-test", 1, 1)
    service = lib.dc_native_service_open_with_options(os.fsencode(root), C.byref(opts))
    assert service
    try:
        assert not lib.dc_native_service_open_with_options(os.fsencode(root), C.byref(opts))
        info = json.loads((root/"command-server.json").read_text())
        assert info["protocol"] == "dunlin.command.local.v1"
        with socket.socket(socket.AF_UNIX) as peer:
            peer.settimeout(10)
            peer.connect(info["socket"])
            with peer.makefile("rwb") as channel:
                session = Session(service, channel)
                session.rpc("initialize", dict(protocolVersion="2025-06-18", capabilities={},
                                               clientInfo=dict(name="owned", version="1")))
                channel.write(encode(dict(jsonrpc="2.0", method="notifications/initialized")) + b"\n")
                assert len(session.rpc("tools/list", {})["result"]["tools"]) == 6
                yield session
    finally:
        lib.dc_native_service_close(service)
    assert not (root/"command-server.json").exists() and not (root/"mcp-server.json").exists()


def large_catalog(c):
    for count in (128, 129, 132, 1000):
        c.publish(fixture(count))
        old = c.cmd("catalog")
        assert old["ok"] and set(old["data"]) == {"providers", "models", "projects"}
        assert len(old["data"]["models"]) == count
        projected = c.mcp()
        assert set(projected) == {"models", "projects"}
        assert set(projected["models"][-1]) == {"id", "name"}
        task = c.start(f"count-{count}", f"wire{count-1}")
        c.take(task, f"m{count-1}")
        assert lib.dc_native_service_bind(c.service, task.encode(), b"chat", f"m{count-1}".encode(), b"")
        c.finish(task)
    data = fixture(1000, providers=256, projects=2300, long=True)
    c.publish(data)
    assert c.cmd("catalog") == {"ok": False, "data": {"error": "catalog_requires_paging"}}
    tok = c.page(offset=999)["snapshot"]
    # 未公开的字段和 JSON 键顺序不能令同一目录每轮换代。
    data["models"][0]["credentialID"] = PRIVATE + "_2"
    c.publish(dict(reversed(list(data.items()))))
    for section, keys in (("providers", {"id", "name", "routeID"}), ("models", {"id", "name", "model", "providerID"}),
                          ("projects", {"id", "name", "available"})):
        offset = 0
        while True:
            page = c.page(section, offset, 100, snapshot=tok)
            assert page["snapshot"] == tok
            expected = [{k: row[k] for k in keys} for row in data[section][offset:offset+100]]
            assert page[section] == expected
            offset = page["next_offset"]
            if not page["has_more"]:
                assert offset == len(data[section])
                break
        end = c.page(section, offset, snapshot=tok)
        assert end[section] == [] and not end["has_more"]
    task = c.start("long", str(999).zfill(512), "r255")
    assert c.start("long", "m999", "p255") == task
    c.take(task, "m999")
    assert lib.dc_native_service_bind(c.service, task.encode(), b"chat", b"m999", b"")
    c.finish(task)
    # 无 MCP 分页，超帧返回短错误，原连接仍可继续使用。
    for project in data["projects"]:
        project["name"] = '"' * 180
    c.publish(data)
    c.mcp("catalog_too_large")
    assert c.page(offset=999)["models"][0]["id"] == "m999"
    assert c.cmd("catalog", section="models", offset=100, limit=25, snapshot=tok)["data"] == {"error":"catalog_changed"}
    print("PASS 128/129/132/1000, 256 providers, 2300 projects, 512-byte selectors, full iteration, MCP and Command overflow")


def limits(c):
    data = fixture(1)
    good = dict(section="models", offset=0, limit=1)
    c.publish(data)
    for patch in (dict(limit=True), dict(limit=0), dict(limit=101), dict(limit=2.0), dict(offset=-1),
                  dict(offset=False), dict(section="other"), dict(snapshot=None), dict(snapshot=""),
                  dict(snapshot=123), dict(credential=PRIVATE)):
        assert c.rpc("dunlin/command/catalog", dict(good, **patch))["error"]["code"] == -32602
    for key in good:
        assert c.rpc("dunlin/command/catalog", {k:v for k,v in good.items() if k != key})["error"]["code"] == -32602
    assert c.cmd("catalog", section="models", offset=2**62, limit=1)["data"]["error"] == "catalog_offset_out_of_range"
    for size in (131071, 131072, 131073, 4*FRAME):
        raw = encode(data)
        assert lib.dc_native_service_catalog(c.service, raw + b" "*(size-len(raw)), 1)
    # 恰好容纳换行及 RPC 外壳，增加一个转义后的 id 字节即不能按原样整表返回。
    c.publish(fixture(1000, long=True))
    reply = c.cmd("catalog")
    ident = "i" * (FRAME - 1 - len(encode(dict(jsonrpc="2.0", id="", result=reply))))
    assert c.rpc("dunlin/command/catalog", {}, ident)["result"] == reply
    assert c.rpc("dunlin/command/catalog", {}, ident + "i")["result"]["data"]["error"] == "catalog_requires_paging"
    assert c.page(limit=1)["models"][0]["id"] == "m0"
    c.publish(fixture(1, projects=4096))
    assert c.page("projects", 4095)["projects"][0]["id"] == "j4095"
    for raw in (None, b" "*(4*FRAME+1), b"{", b'{"models":[]}', encode(fixture(1001)),
                encode(fixture(1, providers=257)), encode(fixture(1, projects=4097)),
                encode(dict(data, models=[dict(id="invalid path", name="x")])),
                encode(dict(data, models=[dict(id="m", name="x", model="a"*513)]))):
        c.publish(data)
        token = c.page()["snapshot"]
        assert not lib.dc_native_service_catalog(c.service, raw, 1)
        assert c.cmd("catalog") == dict(ok=False, data=dict(error="native_owner_not_ready"))
        c.mcp("native_owner_not_ready")
        denied = c.rpc("dunlin/command/start", dict(provider="r0", model="m0", prompt="owned", request_id="bad"))
        assert denied["error"]["code"] == -32602 and not lib.dc_native_service_take(c.service)
        c.publish(data)
        assert c.cmd("catalog", snapshot=token, **good)["data"]["error"] == "catalog_changed"
    print("PASS strict page schema, envelope including id and newline, bounded input, failed publish, recovery")


def lifecycle(c):
    data = fixture()
    data["models"][0]["name"] = data["models"][-1]["name"]
    c.publish(data)
    args = dict(provider="p0", model="模型 131", request_id="ambiguous", prompt="owned")
    for bad in (args, dict(args, model="wire1", model_id="m1"), dict(args, model="wire1", snapshot=c.page()["snapshot"])):
        assert c.rpc("dunlin/command/start", bad)["error"]["code"] == -32602
    assert not lib.dc_native_service_take(c.service)
    queued = c.start("queued", "wire131")
    data["models"][-1]["model"] = "new-wire"
    c.publish(data)
    assert not lib.dc_native_service_take(c.service)
    status = c.cmd("status", task_id=queued)["data"]
    assert status["state"] == "failed" and not status["effects_may_have_occurred"]
    pending = c.start("pending", "new-wire")
    c.take(pending, "m131")
    assert not lib.dc_native_service_catalog(c.service, None, 1)
    c.publish(data)
    assert not lib.dc_native_service_bind(c.service, pending.encode(), b"pending", b"m131", b"")
    c.finish(pending, b"failed")
    active = c.start("active", "new-wire")
    assert not lib.dc_native_service_bind(c.service, active.encode(), b"chat", b"m131", b"")
    c.take(active, "m131")
    assert not lib.dc_native_service_bind(c.service, active.encode(), b"chat", b"m0", b"")
    assert not lib.dc_native_service_bind(c.service, active.encode(), b"chat", b"m131", b"j0")
    assert lib.dc_native_service_bind(c.service, active.encode(), b"chat", b"m131", b"")
    assert not lib.dc_native_service_catalog(c.service, b"{}", 1)
    assert c.cmd("cancel", task_id=active)["ok"]
    assert lib.dc_native_service_cancelled(c.service, active.encode())
    c.finish(active, b"cancelled")
    c.publish(data)
    token = c.page()["snapshot"]
    c.publish(data, ready=0)
    assert c.cmd("catalog")["ok"] is False
    assert c.rpc("dunlin/command/start", dict(args, model="m0"))["error"]["code"] == -32602
    c.publish(data)
    assert c.cmd("catalog", section="models", offset=1, limit=25, snapshot=token)["data"]["error"] == "catalog_changed"
    requested = c.cmd("start", provider="r0", model="m0", project_id="j0", request_id="project",
                      prompt="owned", tools="none")["data"]["id"]
    c.take(requested, "m0")
    assert not lib.dc_native_service_bind(c.service, requested.encode(), b"chat", b"m0", b"")
    assert lib.dc_native_service_bind(c.service, requested.encode(), b"chat", b"m0", b"j0")
    c.finish(requested)
    assert c.start("active", "new-wire") == active and not lib.dc_native_service_take(c.service)
    print("PASS cross-page ambiguity, stale queue and bind, active cancellation, finish, recovery, no replay")
    return c.page()["snapshot"], data, active


legacy()
with tempfile.TemporaryDirectory(prefix="native-command-catalog-") as tmp:
    with owner(Path(tmp)) as first:
        large_catalog(first)
        limits(first)
        previous, rows, completed = lifecycle(first)
    with owner(Path(tmp)) as reopened:
        reopened.publish(rows)
        stale = reopened.cmd("catalog", section="models", offset=100, limit=25, snapshot=previous)
        assert stale == dict(ok=False, data=dict(error="catalog_changed"))
        assert reopened.start("active", "new-wire") == completed
        assert not lib.dc_native_service_take(reopened.service)
        assert reopened.cmd("status", task_id=completed)["data"]["state"] == "cancelled"
        print("PASS service reopen invalidates page tokens and preserves request identity")
