"""通过真实聊天工作线程验证跨运行续写和回执边界。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from contextlib import closing, contextmanager

from desktop_context_recent_turns import CHAT, Desktop, Peer, checkpoint, connect, encoded


class CapPeer(Peer):
    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(req)
        kind = self.server.plan.pop(0) if self.server.plan else "unexpected"
        reply = dict(role="assistant", content=kind)
        reason = "stop"
        if kind.startswith("read"):
            reply.update(content=None, tool_calls=[dict(id=kind, type="function",
                function=dict(name="read_file", arguments=json.dumps(dict(path=kind))))])
            reason = "tool_calls"
        elif kind == "pause":
            self.server.paused.set()
            self.server.release.wait(15)
            return
        elif kind == "error":
            self.send_error(503)
            return
        elif kind == "damaged":
            with closing(connect(self.server.db)) as db, db:
                assert db.execute("UPDATE tool_records SET result='changed' WHERE call_id='read0'").rowcount == 1
            kind = "cap"
        if kind in ("cap", "prefix"):
            reason = "length"
            if kind == "cap":
                reply.update(content=None, reasoning_content="PRIVATE_REASONING")
        body = encoded(dict(choices=[dict(message=reply, finish_reason=reason)]))
        if req.get("stream"):
            for index, call in enumerate(reply.get("tool_calls", [])):
                call["index"] = index
            frames = [dict(choices=[dict(index=0, delta=reply, finish_reason=None)]),
                      dict(choices=[dict(index=0, delta={}, finish_reason=reason)])]
            if reason == "length":
                frames.append(dict(choices=[], usage=dict(prompt_tokens=115709, completion_tokens=32000,
                              completion_tokens_details=dict(reasoning_tokens=31997))))
            body = b"".join(b"data: " + encoded(f) + b"\n\n" for f in frames) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if req.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


@contextmanager
def chat_worker(desktop):
    lib = desktop.lib
    lib.dc_open_chat_worker.argtypes = [C.c_void_p, C.c_char_p]
    lib.dc_open_chat_worker.restype = C.c_void_p
    worker = lib.dc_open_chat_worker(desktop.store, CHAT)
    assert worker
    try:
        yield worker
    finally:
        lib.dc_close(worker)


def exercise(root, server, case):
    state = root / case
    state.mkdir(mode=0o700)
    work = root / (case + "-work")
    work.mkdir()
    for i in range(15):
        (work / f"read{i}").write_text(f"receipt-{i}")
    cfg = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
               protocol="chat", stream=False, desktop_tools="readOnly", max_tokens=0,
               tool_timeout_ms=1000)
    server.db = state / "conversations.sqlite"
    server.requests = []
    server.plan = ["read0", "error", "read1", "cap", "read2", "done"]
    if case == "repeat":
        server.plan[-2:] = ["cap"]
    if case == "text":
        server.plan = ["error", "prefix", "done"]
    if case == "damaged":
        server.plan = ["read0", "error", "read1", "damaged"]
    if case == "measured":
        cfg["desktop_context"] = dict(modelLimit=131072, deploymentLimit=0, selectedLimit=65536,
            outputLimit=4096, requestedOutput=4096, reserve=256, strategy="recent",
            automatic=True, threshold=.8, retainTurns=2, summaryOutput=1024)
        cfg["max_tokens"] = 4096
    if case in ("after-read", "measured"):
        server.plan = ["read0", "error", "prefix", "done"]
    if case in ("large", "stream"):
        cfg["stream"] = case == "stream"
        server.plan = [f"read{i}" for i in range(12)] + ["error", "read12", "read13", "cap", "done"]
    with Desktop(sys.argv[1], state) as d:
        lib = d.lib
        p, s = C.c_void_p, C.c_char_p
        lib.dc_retry_chat_turn.argtypes = [p, s, s, s, p, s]
        lib.dc_retry_chat_turn.restype = p
        if case != "folder":
            d.request("projects.create", id="owned", name="Owned", path=str(work),
                      instructions="", model="", policy="ask", context=[])
        assert lib.dc_add_chat(d.store, CHAT, CHAT, bytes(work))
        with chat_worker(d) as worker:
            committed = C.c_int()
            first = d.value(lib.dc_run_message_with_secret(worker, CHAT, encoded(cfg), b"Read once",
                            None, b"", None, C.byref(committed)))
            assert first["status"] == "failed" and "503" in first["text"] and committed.value, first
            prior = first["retryRun"].encode()
            result = d.value(lib.dc_retry_chat_turn(worker, CHAT, encoded(cfg), prior, None, b""))
            print(case, result, "requests", len(server.requests), "remaining", server.plan, flush=True)
            assert not server.plan and "unexpected" not in result["text"]
            if case in ("repeat", "damaged"):
                assert result["status"] == "budget" and result["budgetKind"] == "model_output"
            else:
                suffix = case in ("text", "after-read", "measured")
                assert result == dict(status="completed", text="prefixdone" if suffix else "done")
                if suffix:
                    assert not server.requests[-1].get("tools")
            assert d.value(lib.dc_retry_chat_turn(worker, CHAT, encoded(cfg), prior, None, b""))["status"] == "busy"
    with closing(connect(state / "conversations.sqlite")) as db:
        history = checkpoint(db)["messages"]
        assert [m["content"] for m in history if m["role"] == "user"] == ["Read once"]
        count = {"large": 14, "stream": 14, "repeat": 2, "text": 0, "after-read": 1, "measured": 1, "damaged": 2}.get(case, 3)
        ids = [f"read{i}" for i in range(count)]
        assert [m["tool_call_id"] for m in history if m["role"] == "tool"] == ids
        assert db.execute("SELECT call_id FROM tool_records ORDER BY id").fetchall() == [(i,) for i in ids]
        assert "PRIVATE_REASONING" not in json.dumps([history, server.requests])
        assert [m["tool_call_id"] for m in server.requests[-1]["messages"] if m["role"] == "tool"] == ids
    print("PASS", case)


def ordinary(root, server):
    state = root / "ordinary"
    state.mkdir(mode=0o700)
    config = encoded(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                          protocol="chat", stream=True, desktop_tools="noTools", max_tokens=0))
    server.requests, server.plan = [], ["prefix", "done"]
    with Desktop(sys.argv[1], state) as desktop:
        lib = desktop.lib
        assert lib.dc_add_chat(desktop.store, CHAT, CHAT, b"")
        with chat_worker(desktop) as worker:
            committed = C.c_int()
            result = desktop.value(lib.dc_run_message_with_secret(worker, CHAT, config,
                    b"Respond once", None, b"", None, C.byref(committed)))
            assert committed.value and result == dict(status="completed", text="prefixdone"), result
            assert len(server.requests) == 2 and not server.requests[-1].get("tools")
    print("PASS ordinary unbound text")


def resume_worker(state, config, start):
    with Desktop(sys.argv[1], state) as desktop:
        lib = desktop.lib
        with chat_worker(desktop) as worker:
            committed = C.c_int()
            result = desktop.value(lib.dc_run_message_with_secret(worker, CHAT, config,
                    b"Read once" if start else None, None, b"", None, C.byref(committed)))
            assert not start and not committed.value, result
            assert result == dict(status="completed", text="done"), result


def cold_resume(root, server):
    state, work = root / "cold", root / "cold-work"
    state.mkdir(mode=0o700)
    work.mkdir()
    (work / "read0").write_text("original")
    with Desktop(sys.argv[1], state) as desktop:
        desktop.request("projects.create", id="owned", name="Owned", path=str(work),
                        instructions="", model="", policy="ask", context=[])
        assert desktop.lib.dc_add_chat(desktop.store, CHAT, CHAT, bytes(work))
    config = encoded(dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                          protocol="chat", stream=False, desktop_tools="readOnly", tool_timeout_ms=1000))
    server.requests, server.plan = [], ["read0", "pause", "cap", "done"]
    server.paused, server.release = threading.Event(), threading.Event()
    with subprocess.Popen([sys.executable, "-B", __file__, sys.argv[1], "--child", state, config]) as child:
        try:
            assert server.paused.wait(12)
        finally:
            child.kill()
            child.wait()
            server.release.set()
    (work / "read0").write_text("changed")
    resume_worker(state, config, False)
    assert not server.plan and len(server.requests) == 4
    with closing(connect(state / "conversations.sqlite")) as db:
        assert db.execute("SELECT call_id FROM tool_records").fetchall() == [("read0",)]
        assert len(checkpoint(db)["messages"]) == 4
    for request in server.requests[1:]:
        receipt, = [m for m in request["messages"] if m["role"] == "tool"]
        assert "original" in receipt["content"]
    print("PASS cold resume with original receipt")


if sys.argv[2:3] == ["--child"]:
    resume_worker(Path(sys.argv[3]), sys.argv[4].encode(), True)
    raise SystemExit(1)


with tempfile.TemporaryDirectory() as tmp, http.server.ThreadingHTTPServer(("127.0.0.1", 0), CapPeer) as server:
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        if not sys.argv[2:] or "ordinary" in sys.argv[2:]:
            ordinary(Path(tmp), server)
        if not sys.argv[2:] or "cold" in sys.argv[2:]:
            cold_resume(Path(tmp), server)
        for case in sys.argv[2:] or ("large", "stream", "project", "folder", "repeat", "text", "after-read", "damaged", "measured"):
            if case not in ("cold", "ordinary"):
                exercise(Path(tmp), server, case)
    finally:
        server.shutdown()
        thread.join()
