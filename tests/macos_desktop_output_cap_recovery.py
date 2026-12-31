#!/usr/bin/env python3
"""MacOS Desktop C loopback checks for Anthropic output-cap recovery."""
import argparse
from contextlib import closing
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sqlite3
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from macos_desktop_auto_continue import Approve, Cancel, Event, Hooks, encode, load_sdk

CHAT = "owned-output-cap"
PROMPT = "Create both owned fixture files."
FIRST = dict(path="first.txt", text="first owned write\n", expected_sha256="new")
SECOND = dict(path="second.txt", text="second owned write\n", expected_sha256="new")
PADDING = (b": " + b"x" * 1000 + b"\n\n") * 537
ACCEPTED_THINKING = dict(type="thinking", thinking="owned accepted reasoning",
                         signature="owned-accepted-signature")
VISIBLE_PREFIX = "The first owned write is complete."


def stream(kind, seq):
    def block(event, **fields):
        return dict(type=event, **fields)

    yield block("message_start", message=dict(
        id=f"fixture-{seq}", type="message", role="assistant", content=[],
        stop_reason=None, usage=dict(input_tokens=20, output_tokens=1),
    ))
    index = 0
    if kind == "visible-cap":
        yield block("content_block_start", index=0, content_block=dict(type="text", text=""))
        yield block("content_block_delta", index=0, delta=dict(type="text_delta", text=VISIBLE_PREFIX))
        reason, tokens = "max_tokens", 4096
    elif kind == "cap":
        yield block("content_block_start", index=0, content_block=dict(type="thinking", thinking=""))
        yield block("content_block_delta", index=0, delta=dict(type="thinking_delta", thinking="fixture"))
        yield block("content_block_delta", index=0, delta=dict(type="signature_delta", signature="owned-signature"))
        reason, tokens = "max_tokens", 4096
    elif kind == "done":
        yield block("content_block_start", index=0, content_block=dict(type="text", text="Owned files written."))
        reason, tokens = "end_turn", 8
    else:
        if kind == "first":
            yield block("content_block_start", index=0, content_block=ACCEPTED_THINKING)
            yield block("content_block_stop", index=0)
            index = 1
        is_read = kind.startswith("read-")
        name = "read_file" if is_read else "write_file"
        call_id = kind if is_read else f"write-{kind}"
        args = dict(path=f"{kind}.txt") if is_read else FIRST if kind == "first" else SECOND
        yield block("content_block_start", index=index, content_block=dict(
            type="tool_use", id=call_id, name=name, input=args,
        ))
        reason, tokens = "tool_use", 20
    yield block("content_block_stop", index=index)
    yield block("message_delta", delta=dict(stop_reason=reason), usage=dict(output_tokens=tokens))
    yield block("message_stop")


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path != "/v1/messages":
            self.send_error(404)
            return
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        seq = len(self.server.requests)
        order = self.server.order
        kind = order[seq - 1] if seq <= len(order) else "done"
        if kind == "unavailable":
            self.send_response(503)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = b"".join(b"event: " + frame["type"].encode() + b"\ndata: " + encode(frame) + b"\n\n"
                        for frame in stream(kind, seq))
        if kind in ("cap", "visible-cap"):
            body = PADDING + body
            self.server.cap_bytes.append(len(body))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check(sdk, stage, cap_at, repeated=False, hard_cap=None, visible=False,
          transient_after_receipt=False):
    reads = [f"read-{n}" for n in range(1, cap_at - 1)]
    frontier = ["write-first", *reads]
    automatic = hard_cap is None and not visible
    succeeds = automatic and not repeated
    order = ["first", *reads, "visible-cap" if visible else "cap"]
    if visible:
        # Frozen Runtime attempts its normal text continuation. Give it no
        # usable suffix so this exercise reaches the Desktop admission check.
        order.append("cap")
    elif automatic:
        order += ["second", "done"] if succeeds else ["cap"]
    if transient_after_receipt:
        order.insert(-1, "unavailable")
    with TemporaryDirectory(prefix="e-output-cap-", dir=stage) as directory:
        root = Path(directory)
        state, project = root / "state", root / "project"
        state.mkdir(mode=0o700)
        project.mkdir(mode=0o700)
        for name in reads:
            (project / f"{name}.txt").write_text(f"Owned observation {name}.\n", encoding="utf-8")
        owner = worker = None

        def take(pointer):
            assert pointer
            try:
                return json.loads(C.string_at(pointer))
            finally:
                sdk.dc_free(pointer)

        def read_outcomes():
            return take(sdk.dc_read_view(bytes(state), encode(dict(op="chat.outcomes", chat=CHAT))))

        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
            server.order, server.requests = order, []
            server.cap_bytes = []
            peer = Thread(target=server.serve_forever, daemon=True)
            peer.start()
            approvals, events, during_resume = [], [], []

            @Approve
            def approve(_, name, arguments):
                approvals.append((name.decode(), json.loads(arguments)))
                permitted = [("write_file", FIRST), ("write_file", SECOND)]
                return int(approvals == permitted[:len(approvals)])

            @Event
            def event(_, name, detail):
                if name in (b"turn.auto_continue", b"tool.pre_execute",
                            b"model.request.end", b"model.retry.started", b"delta"):
                    events.append((name.decode(), detail.decode(), len(server.requests)))
                if name == b"turn.auto_continue":
                    during_resume.append(read_outcomes())

            try:
                owner = sdk.dc_open(bytes(state))
                assert owner
                created = take(sdk.dc_workspace_request(owner, encode(dict(
                    op="projects.create", id="owned", name="Owned", path=str(project),
                    instructions="", model="", policy="ask", context=[],
                ))))
                assert created["ok"], created
                assert sdk.dc_add_chat(owner, CHAT.encode(), b"Owned", bytes(project))
                permission = take(sdk.dc_workspace_request(owner, encode(
                    dict(op="permissions.set", chat=CHAT, mode="request"))))
                assert permission["ok"], permission
                worker = sdk.dc_open_chat_worker(owner, CHAT.encode())
                assert worker
                settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",
                                protocol="anthropic", model="fixture", stream=True, desktop_tools="ask",
                                max_tokens=4096, reasoning_effort="high", reasoning_capabilities=["high"],
                                task_timeout_ms=10000, tool_timeout_ms=1000, desktop_context=dict(
                                    modelLimit=131072, deploymentLimit=0, selectedLimit=65536,
                                    outputLimit=4096, requestedOutput=4096, reserve=256,
                                    strategy="recent", automatic=True, threshold=0.8,
                                    retainTurns=2, summaryOutput=1024,
                                ))
                if hard_cap is not None:
                    settings["max_rounds"] = hard_cap
                    settings["max_response_bytes"] = 1024 * 1024
                if transient_after_receipt:
                    settings["desktop_retry_policy"] = "normal"
                committed = C.c_int()
                result = take(sdk.dc_run_message_with_live_permissions(
                    worker, CHAT.encode(), encode(settings), PROMPT.encode(),
                    C.byref(Hooks(None, event, approve, Cancel(lambda _: 0))),
                    b"owned-loopback-token", None, C.byref(committed), None, None, None, None))
            finally:
                if worker:
                    sdk.dc_close(worker)
                if owner:
                    sdk.dc_close(owner)
                server.shutdown()
                peer.join()

        requests = server.requests
        starts = [count for name, _, count in events if name == "turn.auto_continue"]
        ends = [json.loads(detail) for name, detail, _ in events if name == "model.request.end"]
        assert committed.value == 1
        assert result["status"] == ("completed" if succeeds else "budget"), (result, len(requests), starts)
        assert len(requests) == len(order) and starts == ([cap_at] if automatic else []), (len(requests), starts)
        assert during_resume == ([dict(ok=True, data=[])] if automatic else []), during_resume
        # Frozen Runtime's silent text continuation can cap again without a Desktop auto_continue.
        assert sum(end.get("error") == "Messages response was truncated" for end in ends) == (2 if repeated or visible else 1)
        assert len(server.cap_bytes) == (2 if repeated or visible else 1)
        assert all(512 * 1024 < length < 1024 * 1024 for length in server.cap_bytes)
        text_at_cap = [detail for name, detail, count in events if name == "delta" and count == cap_at]
        assert "".join(text_at_cap) == (VISIBLE_PREFIX if visible else ""), text_at_cap
        for request in requests:
            assert request["max_tokens"] == 4096
            assert request["output_config"] == requests[0]["output_config"] == {"effort": "high"}
            assert request.get("thinking") == requests[0].get("thinking")
        def receipts(request):
            return [block["tool_use_id"] for row in request["messages"]
                    for block in row["content"] if block["type"] == "tool_result"]

        assert receipts(requests[cap_at - 1]) == frontier
        if automatic:
            assert requests[cap_at]["system"] != requests[cap_at - 1]["system"]
            assert receipts(requests[cap_at]) == frontier
            thinking = [block for row in requests[cap_at]["messages"]
                        for block in row["content"] if block["type"] == "thinking"]
            assert thinking == [ACCEPTED_THINKING], thinking
        expected_calls = frontier + (["write-second"] if succeeds else [])
        if transient_after_receipt:
            assert [count for name, _, count in events if name == "model.retry.started"] == [cap_at + 2]
            assert receipts(requests[-2]) == receipts(requests[-1]) == expected_calls
        assert [text for name, text, _ in events if name == "tool.pre_execute"] == expected_calls
        expected_approvals = [("write_file", FIRST), ("write_file", SECOND)] if succeeds else [("write_file", FIRST)]
        assert approvals == expected_approvals
        assert (project / FIRST["path"]).read_text() == FIRST["text"]
        if not succeeds:
            assert not (project / SECOND["path"]).exists()
        else:
            assert (project / SECOND["path"]).read_text() == SECOND["text"]
        with closing(sqlite3.connect((state / "conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
            [(run, status, snapshot)] = db.execute(
                "SELECT id,status,snapshot FROM run_records WHERE chat=?", (CHAT,)
            ).fetchall()
            (raw,) = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
            writes = db.execute("SELECT run,call_id,state FROM file_operations WHERE chat=? ORDER BY proposal",
                                (CHAT,)).fetchall()
        checkpoint = json.loads(raw)
        effective = json.loads(snapshot)
        assert effective["max_response_bytes"] == (1 if hard_cap else 2) * 1024 * 1024
        assert effective["max_context_bytes"] == 2 * 1024 * 1024
        assert effective["max_output_bytes"] == 128 * 1024
        assert checkpoint["_dunlin_run"] == run and status == result["status"]
        outcomes = [row for row in checkpoint.get("_dunlin_turn_outcomes", []) if row.get("run") == run]
        projected = read_outcomes()
        assert projected["ok"], projected
        if succeeds:
            assert not outcomes and not projected["data"], (outcomes, projected)
        else:
            assert len(outcomes) == 1 and outcomes[0]["status"] == 4, outcomes
            assert outcomes[0]["through"] == len(checkpoint["messages"]) - 1, outcomes
            assert "Messages response was truncated" in outcomes[0]["detail"], outcomes
            assert [row.get("budgetKind") for row in projected["data"]] == ["model_output"], projected
        assert [row["content"] for row in checkpoint["messages"] if row["role"] == "user"] == [PROMPT]
        assert [row["tool_call_id"] for row in checkpoint["messages"] if row["role"] == "tool"] == expected_calls
        assert writes == [(run, call, "applied") for call in expected_calls if call.startswith("write-")]
        print(f"PASS output-cap cap_at={cap_at} hard_cap={hard_cap} repeated={repeated} visible={visible} "
              f"transient_after_receipt={transient_after_receipt} "
              f"run={run} requests={len(requests)} continued={len(starts)} "
              f"wire_cap_responses={server.cap_bytes} effective_byte_cap={effective['max_response_bytes']}")


TEXT_SEGMENTS = ("Owned prefix one.\n", "Owned suffix two.\n", "Owned suffix three.\n")
TEXT_FINAL = "Owned final suffix."
UNFINISHED_SUFFIX_GUIDE = (
    "The preceding assistant message is an unfinished fragment cut by the output token limit. "
    "Your response will be appended verbatim, byte-for-byte, to that fragment. "
    "First finish its unfinished word, sentence, or line. Never jump to the next numbered item "
    "until you have finished the last unfinished line. Return only the missing suffix. "
    "Do not repeat any prefix, restart the answer, or call tools. "
    "Use any tool results already in the conversation."
)


class TextCapPeer(BaseHTTPRequestHandler):
    """Closed, tool-free wire envelopes; token usage is scripted, not model work."""

    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path != "/v1/messages":
            self.send_error(404)
            return
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        seq = len(self.server.requests)
        if self.server.case == "transport" and seq == 2:
            self.close_connection = True
            return
        negative = self.server.case in ("echo", "short-echo", "empty", "thinking", "proof")
        capped = negative or seq <= (3 if self.server.case == "exhausted" else 1)
        text = TEXT_SEGMENTS[min(seq - 1, 2)] if capped else TEXT_FINAL
        if self.server.case in ("echo", "short-echo") and seq > 1:
            text = TEXT_SEGMENTS[0] if self.server.case == "echo" else TEXT_SEGMENTS[0][:5]
        if self.server.case in ("empty", "thinking"):
            text = ""
        if self.server.case == "proof":
            text = "OwnedLongPrefix." * 20000
        frames = [
            dict(type="message_start", message=dict(
                id=f"owned-text-{seq}", type="message", role="assistant", content=[],
                stop_reason=None, usage=dict(input_tokens=20, output_tokens=1))),
            dict(type="content_block_start", index=0, content_block=dict(type="text", text="")),
            dict(type="content_block_delta", index=0, delta=dict(type="text_delta", text=text)),
            dict(type="content_block_stop", index=0),
            dict(type="message_delta", delta=dict(stop_reason="max_tokens" if capped else "end_turn"),
                 usage=dict(output_tokens=4096 if capped else 8)),
            dict(type="message_stop"),
        ]
        if self.server.case == "thinking":
            frames[1] = dict(type="content_block_start", index=0, content_block=ACCEPTED_THINKING)
            del frames[2]
        body = b"".join(b"event: " + f["type"].encode() + b"\ndata: " + encode(f) + b"\n\n" for f in frames)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check_text_cap(sdk, stage, case, *, admitted_empty_queue=False):
    """Exercise real Desktop/Runtime/HTTP/SQLite seams with scripted replies."""
    chat = "owned-zero-tool-text-cap"
    prompt = "Return the owned text segments in order. Do not use tools."
    with TemporaryDirectory(prefix=f"zero-tool-{case}-", dir=stage) as directory:
        root = Path(directory)
        state, project = root / "state", root / "project"
        state.mkdir(mode=0o700)
        project.mkdir(mode=0o700)

        def take(pointer):
            assert pointer
            try:
                return json.loads(C.string_at(pointer))
            finally:
                sdk.dc_free(pointer)

        with ThreadingHTTPServer(("127.0.0.1", 0), TextCapPeer) as server:
            server.case, server.requests = case, []
            peer = Thread(target=server.serve_forever, daemon=True)
            peer.start()
            approvals, events = [], []

            @Approve
            def approve(_, name, arguments):
                approvals.append((name.decode(), json.loads(arguments)))
                return 0

            @Event
            def event(_, name, detail):
                if name in (b"turn.auto_continue", b"model.request.end", b"delta", b"tool.pre_execute"):
                    events.append((name.decode(), detail.decode(), len(server.requests)))

            owner = worker = None
            try:
                owner = sdk.dc_open(bytes(state))
                assert owner
                created = take(sdk.dc_workspace_request(owner, encode(dict(
                    op="projects.create", id="owned", name="Owned", path=str(project),
                    instructions="", model="", policy="ask", context=[]))))
                assert created["ok"], created
                assert sdk.dc_add_chat(owner, chat.encode(), b"Owned text cap", bytes(project))
                permission = take(sdk.dc_workspace_request(owner, encode(
                    dict(op="permissions.set", chat=chat, mode="request"))))
                assert permission["ok"], permission
                worker = sdk.dc_open_chat_worker(owner, chat.encode())
                assert worker
                settings = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",
                                protocol="anthropic", model="fixture", stream=True, desktop_tools="ask",
                                max_tokens=4096, reasoning_effort="high", reasoning_capabilities=["high"],
                                task_timeout_ms=10000, desktop_context=dict(
                                    modelLimit=131072, deploymentLimit=0, selectedLimit=65536,
                                    outputLimit=4096, requestedOutput=4096, reserve=256,
                                    strategy="recent", automatic=True, threshold=0.8,
                                    retainTurns=2, summaryOutput=1024))
                if admitted_empty_queue:
                    queue = take(sdk.dc_read_view(bytes(state), encode(
                        dict(op="attachments.pendingList", chat=chat))))
                    assert queue["ok"] and queue["data"]["items"] == [], queue
                    settings["desktop_attachment_queue"] = queue["data"]["revision"]
                committed = C.c_int()
                hooks = Hooks(None, event, approve, Cancel(lambda _: 0))
                result = take(sdk.dc_run_message_with_live_permissions(
                    worker, chat.encode(), encode(settings), prompt.encode(), C.byref(hooks),
                    b"owned-loopback-token", None, C.byref(committed), None, None, None, None))
            finally:
                if worker:
                    sdk.dc_close(worker)
                if owner:
                    sdk.dc_close(owner)
                server.shutdown()
                peer.join()
        with closing(sqlite3.connect((state / "conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
            checkpoint = json.loads(db.execute("SELECT state FROM chats WHERE id=?", (chat,)).fetchone()[0])
            tool_count = db.execute("SELECT count(*) FROM tool_records WHERE chat=?", (chat,)).fetchone()[0]
            run_rows = db.execute("SELECT id,status FROM run_records WHERE chat=?", (chat,)).fetchall()
            interruptions = db.execute("SELECT run,body FROM conversation_events WHERE chat=? "
                                       "AND type='model.stream.interrupted'", (chat,)).fetchall()
        outcomes = take(sdk.dc_read_view(bytes(state), encode(dict(op="chat.outcomes", chat=chat))))
        requests = server.requests
        observed = dict(case=case, admitted_empty_queue=admitted_empty_queue,
                        result=result, committed=committed.value, requests=requests,
                        events=events, checkpoint=checkpoint, tool_records=tool_count,
                        approvals=approvals, project_files=[p.name for p in project.iterdir()],
                        run_rows=run_rows, interruptions=interruptions, outcomes=outcomes)
        print("TEXT_CAP_OBSERVATION " + json.dumps(observed, ensure_ascii=False), flush=True)
        assert committed.value == 1 and tool_count == 0 and approvals == [], observed
        assert not observed["project_files"], observed
        assert not [e for e in events if e[0] == "tool.pre_execute"], observed
        if case in ("echo", "short-echo", "empty", "thinking", "proof"):
            expected = 2 if case in ("echo", "short-echo") else 1
            assert len(requests) == expected, observed
            assert result["status"] == "budget" and result["text"] == "Messages response was truncated", observed
            assert checkpoint["detail"] == result["text"] and len(checkpoint["messages"]) == 1, observed
            assert len([e for e in events if e[0] == "turn.auto_continue"]) == expected - 1, observed
            print(f"PASS zero-tool text-cap {case}: no invented progress, original cap preserved")
            return
        expected_requests = 3 if case == "exhausted" else 2
        assert len(requests) == expected_requests, observed
        for index, request in enumerate(requests):
            assert request["max_tokens"] == 4096 and request["output_config"] == {"effort": "high"}, request
            blocks = [b for row in request["messages"] for b in row["content"]]
            assert not [b for b in blocks if b["type"] in ("tool_use", "tool_result", "thinking")], request
            if index:
                assert not request.get("tools"), request
                prefix = "".join(TEXT_SEGMENTS[:index])
                assistants = [row for row in request["messages"] if row["role"] == "assistant"]
                assert any("".join(b.get("text", "") for b in row["content"]) == prefix
                           for row in assistants), request
                guide = request["messages"][-1]
                assert guide["role"] == "user", request
                assert "".join(b.get("text", "") for b in guide["content"]) == UNFINISHED_SUFFIX_GUIDE, request
        if case == "single":
            assert result["status"] == "completed" and result["text"] == TEXT_SEGMENTS[0] + TEXT_FINAL, observed
            assert checkpoint["messages"][-1]["content"] == result["text"], observed
        elif case == "exhausted":
            assert result["status"] == "budget" and result["budgetKind"] == "model_output", observed
            assert result.get("retryRun") == checkpoint["_dunlin_run"], observed
            assert len(checkpoint["messages"]) == 1 and not checkpoint["active"], observed
        else:
            assert result["status"] == "failed", observed
            assert result["text"] == "model connection or TLS transfer failed", observed
            # Visible stream failure preserves an active checkpoint; its error
            # is durable in conversation_events and the matching outcome card.
            run = checkpoint["_dunlin_run"]
            assert checkpoint["active"] and run_rows == [(run, "failed")], observed
            assert len(interruptions) == 1 and interruptions[0][0] == run, observed
            assert json.loads(interruptions[0][1]) == dict(detail=result["text"], rounds=1), observed
            assert outcomes["ok"] and len(outcomes["data"]) == 1, observed
            card = outcomes["data"][0]
            assert card["id"].startswith(run + ":") and card["status"] == 1 and card["detail"] == result["text"], observed
            assert card["message"] == card["through"] == 0, observed
            assert card["resumeRun"] == run, observed
        starts = [e for e in events if e[0] == "turn.auto_continue"]
        assert len(starts) == expected_requests - 1, observed
        print(f"PASS zero-tool text-cap {case}: {len(requests)} requests, no effects, explicit progress")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("scratch", type=Path)
    parser.add_argument("--feedback-only", action="store_true")
    parser.add_argument("--text-cap-case", choices=("single", "exhausted", "transport", "empty-queue",
                                                   "empty", "thinking", "echo", "short-echo", "proof"))
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the fixture requires macOS")
    library, stage = (path.resolve(strict=True) for path in (args.library, args.scratch))
    sdk = load_sdk(library)
    if args.text_cap_case:
        check_text_cap(sdk, stage, "single" if args.text_cap_case == "empty-queue" else args.text_cap_case,
                       admitted_empty_queue=args.text_cap_case == "empty-queue")
        sys.exit(0)
    check(sdk, stage, cap_at=2)
    check(sdk, stage, cap_at=2, repeated=True)
    check(sdk, stage, cap_at=8)
    check(sdk, stage, cap_at=8, repeated=True)
    check(sdk, stage, cap_at=9, hard_cap=9)
    if not args.feedback_only:
        check(sdk, stage, cap_at=2, visible=True)
        check(sdk, stage, cap_at=2, transient_after_receipt=True)
    for text_cap_case in ("single", "exhausted", "transport"):
        check_text_cap(sdk, stage, text_cap_case)
    check_text_cap(sdk, stage, "single", admitted_empty_queue=True)
    for text_cap_case in ("empty", "thinking", "echo", "short-echo", "proof"):
        check_text_cap(sdk, stage, text_cap_case)
