"""用 Mac 聊天同一原生工作线程和拒绝回调验证跨回合、重开以及临时范围的审批次数。"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

assert sys.platform == "darwin" and len(sys.argv) == 2
lib = Path(sys.argv[1]).resolve(strict=True)
assert b"/tmp/.dunlin-workspaces-%ju" not in lib.read_bytes()
print(hashlib.sha256(lib.read_bytes()).hexdigest(), lib.name, flush=True)
native = C.CDLL(str(lib))
P, S = C.c_void_p, C.c_char_p
callback = C.CFUNCTYPE(C.c_int, P, S, S)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", P), ("approve", callback), ("cancelled", P)]


for name, params, result in (
    ("dc_open", [S], P), ("dc_open_agent_worker", [P], P), ("dc_close", [P], None),
    ("dc_free", [P], None), ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run_with_secret", [P, S, S, S, C.POINTER(Hooks), S], P),
    ("dc_workspace_request", [P, S], P), ("dc_current_approval_risk", [], S),
):
    fn = getattr(native, name)
    fn.argtypes, fn.restype = params, result


def encode(value):
    return json.dumps(value).encode()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        native.dc_free(raw)


class Fixture(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.headers.get("Authorization") is None
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert not body.get("stream")
        messages = body["messages"]
        index = max(i for i, row in enumerate(messages) if row["role"] == "user")
        label = messages[index]["content"]
        actions = self.server.cases[label]
        receipts = [row["content"] for row in messages[index:] if row["role"] == "tool"]
        self.server.results[label] = receipts
        if len(receipts) < len(actions):
            tool, arguments = actions[len(receipts)]
            call = dict(id=f"fixed-{label}-{len(receipts)}", type="function",
                        function=dict(name=tool, arguments=json.dumps(arguments)))
            reply = dict(role="assistant", content=None, tool_calls=[call])
        else:
            reply = dict(role="assistant", content="ok")
        data = encode(dict(choices=[dict(message=reply, finish_reason="tool_calls" if "tool_calls" in reply else "stop")]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(data)


prompts = []


@callback
def refuse(_, tool, raw):
    prompts.append((tool.decode(), native.dc_current_approval_risk()))
    return 0


def exercise(base, server):
    home, work, state, outside = (base / d for d in ("home", "work", "state", "outside"))
    for directory in (home, work, state, outside, work / ".git"):
        directory.mkdir(mode=0o700)
    os.environ.update(HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_DATA_HOME=str(home),
                      XDG_CONFIG_HOME=str(home), XDG_CACHE_HOME=str(home), no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    (work / "source.txt").write_text("start")
    (outside / "private").write_text("fixture-outside")
    (work / "link").symlink_to(outside / "private")
    cfg = encode(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture", protocol="chat",
                      stream=False, desktop_tools="ask", desktop_auth="none", max_rounds=10))
    hooks = Hooks(None, None, refuse, None)

    def run(chat, label, actions, expected=(), status="completed"):
        before = len(prompts)
        server.cases[label] = actions
        worker = native.dc_open_agent_worker(store)
        assert worker
        try:
            result = take(native.dc_run_with_secret(worker, chat.encode(), cfg, label.encode(), C.byref(hooks), b""))
        finally:
            native.dc_close(worker)
        reviews = prompts[before:]
        print(label, result["status"], "manual", reviews, "receipts", len(server.results.get(label, ())), flush=True)
        assert result["status"] == status and [item[0] for item in reviews] == list(expected)
        if status == "completed":
            assert result["text"] == "ok" and len(server.results[label]) == len(actions)
            return server.results[label]

    def request(**fields):
        result = take(native.dc_workspace_request(store, encode(fields)))
        assert result["ok"]
        return result.get("data")

    def read(path):
        return "read_file", dict(path=str(path))

    def create(path):
        return "write_file", dict(path=str(path), text="created", expected_sha256="new")

    for cold in (False, True):
        store = native.dc_open(os.fsencode(state))
        assert store
        try:
            for mode in ("agent", "full-access"):
                if not cold:
                    for chat, path in ((mode, os.fsencode(work)), ("temp-" + mode, b"")):
                        assert native.dc_add_chat(store, chat.encode(), b"fixture", path)
                        request(op="permissions.set", chat=chat, mode=mode)
                label = ("cold-" if cold else "warm-") + mode
                assert request(op="permissions.get", chat=mode)["mode"] == mode
                name = label + " 1.txt"
                patch = ("patch_file", dict(path=name, old_text="created", new_text="updated",
                                            expected_sha256=hashlib.sha256(b"created").hexdigest()))
                first = mode + "-source.txt" if cold else "source.txt"
                rows = run(mode, label, [read(first), create(work / name), read(name), patch, read(work / name)])
                assert "start" in rows[0] and "created" in rows[2] and "updated" in rows[-1]
                assert (work / name).read_text() == "updated"
                if not cold:
                    (work / (mode + "-source.txt")).write_text("start")
                else:
                    assert "updated" in run(mode, label + "-prior", [read("warm-" + mode + " 1.txt")])[0]
                temp = "temp-" + mode
                assert request(op="permissions.get", chat=temp)["mode"] == mode
                outputs = run(temp, "default-" + label, [create(name), read(name)])
                assert "created" in outputs[-1]
                outside_read = read(outside / "private")
                rows = run(temp, "external-" + label, [outside_read, outside_read], ["temporary_path_access"])
                assert "fixture-outside" not in str(rows)
                assert (outside / "private").read_text() == "fixture-outside"
            run("agent", "sensitive-" + str(cold), [create(".git/config")], ["write_file"], "denied")
            assert not (work / ".git/config").exists()
        finally:
            native.dc_close(store)
    print("PASS native workers, fresh and reopened modes, actual writes and receipts, one external review per task")


with tempfile.TemporaryDirectory(prefix="native-") as temp, http.server.HTTPServer(("127.0.0.1", 0), Fixture) as server:
    server.cases, server.results = {}, {}
    runner = threading.Thread(target=server.serve_forever, daemon=True)
    runner.start()
    try:
        exercise(Path(temp).resolve(), server)
    finally:
        server.shutdown()
        runner.join()
