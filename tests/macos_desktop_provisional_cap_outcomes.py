#!/usr/bin/env python3
"""Read live cap outcomes from a separate connection while same-run recovery is held."""
import argparse
from contextlib import closing
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sqlite3
import sys
from tempfile import TemporaryDirectory
from threading import Event as Signal, Thread

from macos_desktop_auto_continue import Approve, Cancel, Event, Hooks, encode, load_sdk

CHAT = "owned-cap-reader"
WRITE = dict(path="owned.txt", text="owned once\n", expected_sha256="new")


def frames(index, kind):
    def event(name, **fields):
        return dict(type=name, **fields)

    yield event("message_start", message=dict(id=f"owned-{index}", type="message",
                role="assistant", content=[], stop_reason=None,
                usage=dict(input_tokens=22, output_tokens=1)))
    if kind == "write":
        block = dict(type="tool_use", id="owned-write", name="write_file", input=WRITE)
        reason, tokens = "tool_use", 20
    elif kind == "cap":
        block = dict(type="thinking", thinking="")
        reason, tokens = "max_tokens", 4096
    else:
        block = dict(type="text", text="Owned task completed.")
        reason, tokens = "end_turn", 6
    yield event("content_block_start", index=0, content_block=block)
    if kind == "cap":
        yield event("content_block_delta", index=0, delta=dict(type="thinking_delta", thinking="owned"))
        yield event("content_block_delta", index=0, delta=dict(type="signature_delta", signature="discarded"))
    yield event("content_block_stop", index=0)
    yield event("message_delta", delta=dict(stop_reason=reason), usage=dict(output_tokens=tokens))
    yield event("message_stop")


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path != "/v1/messages":
            self.send_error(404)
            return
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        index = len(self.server.requests)
        if index == 1:
            body = encode(dict(type="error", error=dict(type="invalid_request_error", message="owned history")))
            status, mime = 400, "application/json"
        elif index <= 4:
            kind = ("write", "cap", "done")[index - 2]
            if kind == "done":
                self.server.recovery_request.set()
                if not self.server.release_response.wait(10):
                    self.send_error(500)
                    return
            body = b"".join(b"event: " + frame["type"].encode() + b"\ndata: " + encode(frame) + b"\n\n"
                            for frame in frames(index, kind))
            status, mime = 200, "text/event-stream"
        else:
            self.send_error(500)
            return
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check(sdk, root):
    state, project = root / "state", root / "project"
    state.mkdir(mode=0o700)
    project.mkdir()
    sqlite_path = state / "conversations.sqlite"
    owner = sdk.dc_open(bytes(state))
    assert owner
    reply = take(sdk, sdk.dc_workspace_request(owner, encode(dict(
        op="projects.create", id="owned", name="Owned", path=str(project),
        instructions="", model="", policy="ask", context=[],
    ))))
    assert reply["ok"], reply
    assert sdk.dc_add_chat(owner, CHAT.encode(), b"Owned cap reader", bytes(project))
    reply = take(sdk, sdk.dc_workspace_request(owner, encode(dict(op="permissions.set", chat=CHAT, mode="request"))))
    assert reply["ok"], reply

    def read():
        reply = take(sdk, sdk.dc_read_view(bytes(state), encode(dict(op="chat.outcomes", chat=CHAT))))
        assert reply["ok"], reply
        return reply["data"]

    segment_open, release_segment = Signal(), Signal()
    approvals, results, failures = [], [], []

    @Event
    def event(_, name, _detail):
        if name == b"turn.auto_continue":
            segment_open.set()
            release_segment.wait(10)

    @Approve
    def approve(_, name, arguments):
        approvals.append((name.decode(), json.loads(arguments)))
        return int(approvals == [("write_file", WRITE)])

    hooks = Hooks(None, event, approve, Cancel(lambda _: 0))

    def run(prompt, settings):
        worker = sdk.dc_open_chat_worker(owner, CHAT.encode())
        assert worker
        accepted = C.c_int()
        try:
            result = take(sdk, sdk.dc_run_message_with_live_permissions(
                worker, CHAT.encode(), encode(settings), prompt, C.byref(hooks),
                b"owned-loopback-token", None, C.byref(accepted), None, None, None, None))
            assert accepted.value == 1, result
            return result
        finally:
            sdk.dc_close(worker)

    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
        server.requests = []
        server.recovery_request, server.release_response = Signal(), Signal()
        settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", protocol="anthropic",
                        model="owned", stream=True, desktop_tools="ask", max_tokens=4096,
                        task_timeout_ms=30000, tool_timeout_ms=1000)
        peer = Thread(target=server.serve_forever, daemon=True)
        peer.start()
        turn = None
        try:
            failure = run(b"Owned historical failure.", settings)
            assert failure["status"] == "failed", failure
            [historical] = read()
            assert historical.get("budgetKind") != "model_output"

            def execute():
                try:
                    results.append(run(b"Write the owned file once.", settings))
                except BaseException as error:
                    failures.append(error)

            turn = Thread(target=execute)
            turn.start()
            assert segment_open.wait(10), (results, failures, len(server.requests))
            with closing(sqlite3.connect(sqlite_path)) as db:
                raw, = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
                marker = db.execute(
                    "SELECT chat,run,through,detail FROM desktop_provisional_output_caps WHERE chat=?", (CHAT,)
                ).fetchone()
                assert marker is not None
            checkpoint = json.loads(raw)
            assert marker[1:] == (checkpoint["_dunlin_run"], len(checkpoint["messages"]) - 1, checkpoint["detail"])
            assert checkpoint["status"] == 4 and checkpoint["active"] is False
            assert [row["id"] for row in read()] == [historical["id"]]
            assert len(server.requests) == 3
            release_segment.set()

            assert server.recovery_request.wait(10), (results, failures, len(server.requests))
            assert [row["id"] for row in read()] == [historical["id"]]
            assert len(server.requests) == 4 and approvals == [("write_file", WRITE)]
            server.release_response.set()
            turn.join(10)
            assert not turn.is_alive() and not failures, failures
            assert [result["status"] for result in results] == ["completed"], results
            assert [row["id"] for row in read()] == [historical["id"]]
            assert (project / WRITE["path"]).read_text() == WRITE["text"]
            with closing(sqlite3.connect(sqlite_path)) as db:
                assert not db.execute("SELECT 1 FROM desktop_provisional_output_caps").fetchall()
                assert db.execute("SELECT status FROM run_records WHERE id=?", (marker[1],)).fetchone() == ("completed",)
        finally:
            release_segment.set()
            server.release_response.set()
            if turn:
                turn.join(35)
            sdk.dc_close(owner)
            server.shutdown()
            peer.join()

    # Restore the observed between-segments checkpoint in this disposable
    # database to emulate a process that died before clearing its live marker.
    with closing(sqlite3.connect(sqlite_path)) as db:
        for function in ("dunlin_workspace_writer_v1", "dunlin_attachment_writer_v1", "dunlin_attachment_writer_v2"):
            db.create_function(function, 0, lambda: 1)
        db.execute("UPDATE chats SET state=? WHERE id=?", (raw, CHAT))
        db.execute("UPDATE run_records SET status='running',finished=NULL WHERE id=?", (marker[1],))
        db.execute("INSERT INTO desktop_provisional_output_caps VALUES(?,?,?,?)", marker)
        db.commit()
    owner = sdk.dc_open(bytes(state))
    assert owner
    try:
        history, final_cap = read()
        assert history["id"] == historical["id"]
        assert final_cap["budgetKind"] == "model_output" and final_cap["through"] == marker[2]
        with closing(sqlite3.connect(sqlite_path)) as db:
            assert not db.execute("SELECT 1 FROM desktop_provisional_output_caps").fetchall()
    finally:
        sdk.dc_close(owner)


def take(sdk, pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        sdk.dc_free(pointer)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("scratch", type=Path)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the fixture requires macOS")
    sdk = load_sdk(args.library.resolve(strict=True))
    with TemporaryDirectory(prefix="e-provisional-cap-", dir=args.scratch.resolve(strict=True)) as scratch:
        check(sdk, Path(scratch))
    print("PASS held provisional cap hidden before and after resume admission, historical failure retained, cold cap visible")
