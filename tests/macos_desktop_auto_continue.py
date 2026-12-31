#!/usr/bin/env python3
"""Auxiliary macOS Desktop C round slicing check using a loopback model."""

import argparse
from contextlib import closing
import ctypes as C
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
from threading import Event as CancelSignal, Thread
from time import monotonic, sleep


P, S, I = C.c_void_p, C.c_char_p, C.c_int
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(I, P, S, S)
Cancel = C.CFUNCTYPE(I, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancel)]


PROMPT = "Read the seven owned fixture inputs and create the owned result."
FINAL = "The owned project result is complete."
WRITE = {"path": "result.txt", "text": "owned write 中文\n", "expected_sha256": "new"}
CALLS = [(f"read-{n}", "read_file", {"path": f"source-{n}.txt"}) for n in range(1, 8)]
CALLS.append(("owned-write", "write_file", WRITE))
EXPLICIT_LIMITS = dict(task_timeout_ms=0, max_output_bytes=65536,
                       max_context_bytes=1572864, max_message_bytes=524288)
CASES = {
    "default": ("completed", 9, [8]),
    "explicit": ("completed", 9, [8]),
    "long": ("completed", 25, [8, 16, 24]),
    "hard-cap": ("budget", 8, []),
    # 2f25d1c reserves the effect window before asking for approval.
    "deadline": ("budget", 8, []),
    "deadline-read": ("timeout", 9, [8]),
    "deadline-write": ("timeout", 9, [8]),
    "cancel": ("cancelled", 8, [8]),
    "media-batch": ("completed", 9, [8]),
}


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests = self.server.requests
        requests.append(request)
        position = len(requests)
        if self.server.deadline and position in (8, 9):
            # Both requests fit individually. Their combined wait exceeds the
            # fixture's single four-second task deadline.
            sleep(2.5)
        if position <= len(self.server.calls):
            call_id, name, args = self.server.calls[position - 1]
            message = dict(role="assistant", content=None, tool_calls=[
                dict(id=call_id, type="function",
                     function=dict(name=name, arguments=encode(args).decode()))
            ])
            finish = "tool_calls"
        else:
            message, finish = dict(role="assistant", content=FINAL), "stop"
        body = encode(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


class AnthropicBatch(Model):
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        index = len(self.server.requests) - 1
        batch = self.server.batches[index] if index < len(self.server.batches) else []
        content = [dict(type="tool_use", id=call_id, name=name, input=args)
                   for call_id, name, args in batch]
        if not batch:
            content = [dict(type="text", text=FINAL)]
        body = encode(dict(id=f"fixture-{index}", type="message", role="assistant", model="fixture",
                           content=content, stop_reason="tool_use" if batch else "end_turn",
                           usage=dict(input_tokens=20, output_tokens=20)))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def load_sdk(path):
    sdk = C.CDLL(str(path))
    for name, args, result in (
        ("dc_open", [S], P),
        ("dc_open_chat_worker", [P, S], P),
        ("dc_close", [P], None),
        ("dc_free", [P], None),
        ("dc_add_chat", [P, S, S, S], I),
        ("dc_workspace_request", [P, S], P),
        ("dc_read_view", [S, S], P),
        ("dc_run_message_with_live_permissions",
         [P, S, S, S, C.POINTER(Hooks), S, S, C.POINTER(I), P, S, P, P], P),
    ):
        fn = getattr(sdk, name)
        fn.argtypes, fn.restype = args, result
    return sdk


def check(sdk, root, mode):
    state, project = root / "state", root / "project"
    state.mkdir(mode=0o700)
    project.mkdir()
    for n in range(1, 8):
        (project / f"source-{n}.txt").write_text(f"owned input {n}\n", encoding="utf-8")
    calls = CALLS.copy()
    deadline = mode in ("deadline", "deadline-read", "deadline-write")
    if mode == "deadline-read":
        (project / "source-8.txt").write_text("owned input 8\n", encoding="utf-8")
        calls[-1] = ("read-8", "read_file", {"path": "source-8.txt"})
    if mode == "long":
        for n in range(9, 25):
            filename = f"source-{n}.txt"
            (project / filename).write_text(f"owned input {n}\n", encoding="utf-8")
            calls.append((f"read-{n}", "read_file", {"path": filename}))
    batches = [[call] for call in calls]
    if mode == "media-batch":
        (project / "parallel-source.txt").write_text("owned parallel observation\n", encoding="utf-8")
        batch = [("parallel-read", "read_file", {"path": "parallel-source.txt"})]
        batches[0] += batch
        calls[1:1] = batch

    def take(pointer):
        assert pointer
        try:
            return json.loads(C.string_at(pointer))
        finally:
            sdk.dc_free(pointer)

    peer_model = AnthropicBatch if mode == "media-batch" else Model
    with ThreadingHTTPServer(("127.0.0.1", 0), peer_model) as server:
        server.requests, server.deadline, server.calls = [], deadline, calls
        server.batches = batches
        peer = Thread(target=server.serve_forever, daemon=True)
        peer.start()
        events, reviews = [], []
        stop = CancelSignal()

        @Event
        def observe(_, name, detail):
            if name in (b"turn.auto_continue", b"tool.pre_execute"):
                events.append((name.decode(), detail.decode(), len(server.requests)))
            if mode == "cancel" and name == b"turn.auto_continue":
                stop.set()

        @Approve
        def approve(_, name, arguments):
            proposed = name.decode(), json.loads(arguments)
            reviews.append(proposed)
            return int(reviews == [("write_file", WRITE)])

        hooks = Hooks(None, observe, approve, Cancel(lambda _: stop.is_set()))
        owner = worker = None
        try:
            owner = sdk.dc_open(bytes(state))
            assert owner
            created = take(sdk.dc_workspace_request(owner, encode(dict(
                op="projects.create", id="owned-project", name="Owned slicing project",
                path=str(project), instructions="", model="", policy="ask", context=[],
            ))))
            assert created["ok"], created
            assert sdk.dc_add_chat(owner, b"owned", b"Owned slicing chat", bytes(project))
            permission = take(sdk.dc_workspace_request(owner, encode(dict(
                op="permissions.set", chat="owned", mode="request",
            ))))
            assert permission["ok"], permission
            worker = sdk.dc_open_chat_worker(owner, b"owned")
            assert worker
            settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",
                            protocol="chat", model="fixture", stream=False, max_tokens=128,
                            desktop_tools="ask", timeout_ms=10000)
            if mode == "hard-cap":
                settings["max_rounds"] = 8
            if mode == "explicit":
                settings["task_timeout_ms"] = 1200000
            if deadline:
                settings["task_timeout_ms"] = 4000
            if mode == "deadline-write":
                # Explicit host reservation fits after the first delayed response.
                # Keep both delays and the original turn deadline unchanged.
                settings["tool_timeout_ms"] = 500
            if mode == "long":
                settings.update(EXPLICIT_LIMITS)
            if mode == "media-batch":
                queued = take(sdk.dc_workspace_request(owner, encode(dict(op="attachments.pendingList", chat="owned"))))
                assert queued["ok"], queued
                settings.update(protocol="anthropic", desktop_attachment_queue=queued["data"]["revision"])
            committed = I()
            started = monotonic()
            result = take(sdk.dc_run_message_with_live_permissions(
                worker, b"owned", encode(settings), PROMPT.encode(), C.byref(hooks),
                b"owned-loopback-token", None, C.byref(committed), None, None, None, None,
            ))
            elapsed = monotonic() - started
        finally:
            if worker:
                sdk.dc_close(worker)
            if owner:
                sdk.dc_close(owner)
            server.shutdown()
            peer.join()

    requests = server.requests
    continuations = [(detail, count) for name, detail, count in events if name == "turn.auto_continue"]
    print(json.dumps(dict(case=mode, status=result["status"], requests=len(requests),
                          continuations=continuations, elapsed_ms=round(elapsed * 1000))), flush=True)
    expected_status, request_count, boundaries = CASES[mode]
    assert committed.value == 1 and result["status"] == expected_status, result
    assert len(requests) == request_count
    assert [(json.loads(detail), count) for detail, count in continuations] == [
        (dict(segment=segment, reason="round_slice"), count)
        for segment, count in enumerate(boundaries, start=2)
    ], continuations
    if expected_status == "completed":
        assert result["text"] == FINAL, result
    executed = calls
    if mode in ("deadline", "deadline-read"):
        assert reviews == [] and not (project / WRITE["path"]).exists()
        if mode == "deadline":
            assert result["text"].startswith("turn_budget_reserved:"), result
            executed = calls[:-1]
        else:
            assert elapsed >= 4 and result["text"] == "timeout", result
    else:
        assert reviews == [("write_file", WRITE)], reviews
        assert (project / WRITE["path"]).read_bytes() == WRITE["text"].encode()
    assert [detail for event, detail, _ in events if event == "tool.pre_execute"] == [
        call_id for call_id, _, _ in executed
    ]

    for position, request in enumerate(requests):
        messages = request["messages"]
        if mode == "media-batch":
            blocks = [block for row in messages if row["role"] == "user" for block in row["content"]]
            assert [block["text"] for block in blocks if block["type"] == "text"] == [PROMPT], position
            assert [block["tool_use_id"] for block in blocks if block["type"] == "tool_result"] == [
                call_id for batch in batches[:position] for call_id, _, _ in batch
            ], position
        else:
            assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT], position
            assert [m["tool_call_id"] for m in messages if m["role"] == "tool"] == [
                call_id for call_id, _, _ in calls[:position]
            ], position

    with closing(sqlite3.connect(state / "conversations.sqlite")) as db:
        [(run, status, snapshot)] = db.execute(
            "SELECT id,status,snapshot FROM run_records WHERE chat='owned'"
        ).fetchall()
        [raw] = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        checkpoint = json.loads(raw)
        writes = db.execute("""SELECT run,call_id,project,path,state,after_hash FROM file_operations
                               WHERE chat='owned'""").fetchall()
    assert status == expected_status and checkpoint["_dunlin_run"] == run
    if mode == "cancel":
        assert checkpoint["active"] is False and checkpoint["status"] == 2, checkpoint
    effective = json.loads(snapshot)
    if mode == "media-batch":
        assert effective["_media_projection"]["version"] == 1
        parallel = [row["tool_call_id"] for row in checkpoint["messages"]
                    if "_dunlin_execution_attempt" in row]
        assert parallel == ["read-1", "parallel-read"], parallel
    # 2f25d1c removed the implicit 20-minute cap on new macOS tasks.
    limits = dict(task_timeout_ms=4000 if deadline else (1200000 if mode == "explicit" else 0),
                  max_output_bytes=128 * 1024, max_context_bytes=2 * 1024 * 1024,
                  max_message_bytes=1024 * 1024)
    if mode == "long":
        limits = EXPLICIT_LIMITS
    assert {key: effective.get(key) for key in limits} == limits, limits
    assert effective.get("max_rounds", 0) == (8 if mode == "hard-cap" else 0)
    assert [m["content"] for m in checkpoint["messages"] if m["role"] == "user"] == [PROMPT]
    assert [m["tool_call_id"] for m in checkpoint["messages"] if m["role"] == "tool"] == [
        call_id for call_id, _, _ in calls
    ]
    if mode == "deadline-write":
        assert effective["tool_timeout_ms"] == 500
        assert elapsed >= 4 and result["text"] == "timeout", result
        assert checkpoint["active"] is False and checkpoint["status"] == 7
    if mode in ("deadline", "deadline-read"):
        assert writes == [] and checkpoint["active"] is False
        assert checkpoint["status"] == (4 if mode == "deadline" else 7)
        print(f"PASS {mode}: {len(executed)} reads, no approvals or writes, {expected_status}")
        return
    assert writes == [(run, "owned-write", "owned-project", WRITE["path"], "applied",
                       sha256(WRITE["text"].encode()).hexdigest())], writes
    print(f"PASS {mode}: run {run}, effective limits {limits}, one original input, "
          "one applied write and no tool replay", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path, help="candidate macOS Desktop C dylib")
    parser.add_argument("--scratch", type=Path, required=True, help="existing task-owned staging directory")
    parser.add_argument("--case", choices=CASES)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the fixture requires macOS")
    sdk = load_sdk(args.library.resolve(strict=True))
    scratch = args.scratch.resolve(strict=True)
    for mode in (args.case,) if args.case else CASES:
        with tempfile.TemporaryDirectory(prefix=f"auto-continue-{mode}-", dir=scratch) as folder:
            check(sdk, Path(folder), mode)


if __name__ == "__main__":
    main()
