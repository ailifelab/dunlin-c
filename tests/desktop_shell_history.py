#!/usr/bin/env python3
"""Default converged shell writes declared with expected_sha256 create durable file history."""
import ctypes as C
import hashlib
import http.server
import json
import os
import pathlib
import sqlite3
import sys
import tempfile
import threading

lib = C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_run", [P, S, S, S, P], P),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
):
    f = getattr(lib, name)
    f.argtypes, f.restype = args, result
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancel)]


approvals = []


@Event
def event(*_):
    pass


@Approve
def approve(_, name, args):
    approvals.append((name.decode(), json.loads(args)))
    return 1


@Cancel
def cancel(_):
    return 0


hooks = Hooks(None, event, approve, cancel)


def value(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        last = body["messages"][-1]
        if last["role"] == "user" and isinstance(last.get("content"), str) and last["content"].startswith("FILE "):
            action = json.loads(last["content"][5:])
            msg = dict(role="assistant", content=None, tool_calls=[dict(
                id=action.pop("id"), type="function", function=dict(name=action.pop("tool"),
                                                                   arguments=json.dumps(action, ensure_ascii=False)))])
            finish = "tool_calls"
        else:
            msg = dict(role="assistant", content="SHELL_DONE")
            finish = "stop"
        raw = json.dumps(dict(choices=[dict(index=0, message=msg, finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
threading.Thread(target=server.serve_forever, daemon=True).start()

with tempfile.TemporaryDirectory(prefix="dunlin-shell-history-") as tmp:
    root = pathlib.Path(tmp)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    (work / "note.txt").write_text("v1 中文")
    db = lib.dc_open(os.fsencode(state))
    assert db
    assert lib.dc_add_chat(db, b"shell-chat", b"Shell history", os.fsencode(work))

    def req(op, **kw):
        r = value(lib.dc_workspace_request(db, json.dumps(dict(op=op, **kw)).encode()))
        return r

    def ok(op, **kw):
        r = req(op, **kw)
        assert r["ok"], r
        return r.get("data")

    def entries():
        return ok("receipts.list", chat="shell-chat")["items"]

    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", protocol="chat",
                  model="fixture", stream=False, desktop_tools="ask", desktop_auth="none")

    def run(call_id, tool, **args):
        prompt = "FILE " + json.dumps(dict(id=call_id, tool=tool, **args), ensure_ascii=False)
        return value(lib.dc_run(db, b"shell-chat", json.dumps(config).encode(), prompt.encode(), C.byref(hooks)))

    r = run("shell-call", "shell", command="printf 'v2 中文' > note.txt",
            expected_sha256={"note.txt": sha("v1 中文")})
    assert r["status"] == "completed", r
    assert (work / "note.txt").read_text() == "v2 中文"
    items = entries()
    assert len(items) == 1, items
    item = items[0]
    assert item["operation"] == "shell" and item["state"] == "applied" and item["call"] == "shell-call", item
    detail = ok("receipts.detail", chat="shell-chat", id=item["id"])
    assert detail["before"] == "v1 中文" and detail["after"] == "v2 中文" and detail["canRestore"], detail
    plan = ok("receipts.preview", chat="shell-chat", id=item["id"])["plan"]
    assert req("receipts.restore", chat="shell-chat", plan=plan, confirmed=True)["ok"]
    assert (work / "note.txt").read_text() == "v1 中文"
    assert entries()[0]["operation"] == "restore_file"

    r = run("shell-multi", "shell", command="printf A > a.txt; printf B > b.txt",
            expected_sha256={"a.txt": "new", "b.txt": "new"})
    assert r["status"] == "completed", r
    assert (work / "a.txt").read_text() == "A" and (work / "b.txt").read_text() == "B"
    multi = [row for row in entries() if row["call"].startswith("shell-multi")]
    assert len(multi) == 2 and {row["path"] for row in multi} == {"a.txt", "b.txt"}, multi
    assert all(row["operation"] == "shell" and row["state"] == "applied" for row in multi)
    assert len({row["call"] for row in multi}) == 2

    before = entries()
    r = run("shell-stale", "shell", command="printf BAD > note.txt",
            expected_sha256={"note.txt": sha("wrong")})
    assert r["status"] in ("completed", "failed"), r
    assert "file_version_conflict" in (r.get("text") or ""), r
    assert (work / "note.txt").read_text() == "v1 中文"
    assert len(entries()) == len(before)
    # Shell writes without declared expected targets remain executable but intentionally
    # do not invent per-file history.
    count = len(entries())
    r = run("shell-undeclared", "shell", command="printf 'plain' > plain.txt")
    assert r["status"] == "completed", r
    assert (work / "plain.txt").read_text() == "plain"
    assert len(entries()) == count

    lib.dc_close(db)
    print("PASS converged shell expected_sha256 writes create durable before/after, single/multi restore, stale no dispatch, undeclared no fake history")
server.shutdown()
server.server_close()
