"""Chat and Anthropic output-token continuation through the desktop HTTP tool loop."""
import ctypes as C
import http.server
import json
import os
from contextlib import closing
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect


lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_open_chat_worker", [P, S], P),
    ("dc_run_message_with_live_permissions", [P, S, S, S, P, S, S, C.POINTER(C.c_int), P, S, P, P], P),
    ("dc_run_with_secret", [P, S, S, S, P, S], P),
    ("dc_retry_chat_turn", [P, S, S, S, P, S], P),
    ("dc_workspace_request", [P, S], P),
    ("dc_read_view", [S, S], P), ("dc_read_trajectory", [S, S], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = arguments, result

PROMPT = "Read the fixture and give a complete report."
READ_MARKER = "DIRECT_READ_EVIDENCE"
FIRST = "已核对工作区。报告的第一部分。"
LAST = "报告的最后一部分。"
CALL_ID = "toolu_read_fixture"
PROTOCOL = sys.argv[2] if len(sys.argv) > 2 else "anthropic"
assert PROTOCOL in ("anthropic", "chat")
UNCLOSED_PROPOSAL_MODES = ("unclosed-first-proposal", "unclosed-last-proposal")
COLD_MISMATCH_MODES = (*UNCLOSED_PROPOSAL_MODES, "proposal-arguments")
RECEIPT_MISMATCH_MODES = ("receipt-id", "receipt-body", "receipt-after-request",
                          "receipt-arguments-before-request", "receipt-arguments-after-request",
                          *COLD_MISMATCH_MODES)


def wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


def take(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


def text_block(text):
    return dict(type="text", text=text)


def anthropic_reply(index, blocks, stop, output_tokens, stream):
    interrupted = stop == "missing_message_stop"
    if interrupted:
        assert stream
        stop = "max_tokens"
    usage = dict(input_tokens=13, output_tokens=output_tokens)
    final = dict(id=f"msg_test_{index}", type="message", role="assistant", model="fixture",
                 content=blocks, stop_reason=stop, usage=usage)
    if not stream:
        return wire(final)
    initial = dict(final, content=[], stop_reason=None, usage=dict(usage, output_tokens=0))
    events = [dict(type="message_start", message=initial)]
    for i, block in enumerate(blocks):
        if block["type"] == "text":
            start = text_block("")
            deltas = [dict(type="text_delta", text=part)
                      for part in (block["text"][:3], block["text"][3:])]
        else:
            assert block["type"] == "tool_use", block
            start = dict(block, input={})
            deltas = [dict(type="input_json_delta", partial_json=wire(block["input"]).decode())]
        events.append(dict(type="content_block_start", index=i, content_block=start))
        events.extend(dict(type="content_block_delta", index=i, delta=delta) for delta in deltas)
        events.append(dict(type="content_block_stop", index=i))
    events.append(dict(type="message_delta", delta=dict(stop_reason=stop),
                       usage=dict(output_tokens=output_tokens)))
    if not interrupted:
        events.append(dict(type="message_stop"))
    return b"".join(b"event: " + event["type"].encode() + b"\ndata: " + wire(event) + b"\n\n"
                    for event in events)


def chat_reply(blocks, stop, output_tokens, stream):
    interrupted = stop == "missing_message_stop"
    reason = {"max_tokens": "length", "missing_message_stop": "length",
              "end_turn": "stop", "tool_use": "tool_calls"}[stop]
    message = {"role": "assistant", "content": "".join(b["text"] for b in blocks if b["type"] == "text")}
    calls = [dict(id=b["id"], type="function",
                  function=dict(name=b["name"], arguments=wire(b["input"]).decode()))
             for b in blocks if b["type"] == "tool_use"]
    if calls:
        message["tool_calls"] = calls
    usage = dict(prompt_tokens=13, completion_tokens=output_tokens)
    if not stream:
        return wire(dict(choices=[dict(index=0, message=message, finish_reason=reason)], usage=usage))
    for i, call in enumerate(calls):
        call["index"] = i
    frames = [dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
              dict(choices=[dict(index=0, delta={}, finish_reason=reason)]),
              dict(choices=[], usage=usage)]
    return b"".join(b"data: " + wire(frame) + b"\n\n" for frame in frames) + (
        b"" if interrupted else b"data: [DONE]\n\n")


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == ("/v1/messages" if PROTOCOL == "anthropic" else "/v1/chat/completions"), self.path
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            index = len(self.server.requests)
            self.server.requests.append(request)
            assert request["stream"] is self.server.stream, request
            assert request["max_tokens"] == 128, request
            blocks, stop, output_tokens = self.server.replies[index]
            if stop == "http_error":
                self.send_error(503)
                return
            if PROTOCOL == "anthropic":
                response = anthropic_reply(index, blocks, stop, output_tokens, self.server.stream)
            else:
                response = chat_reply(blocks, stop, output_tokens, self.server.stream)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if self.server.stream else "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)
        except (AssertionError, IndexError, KeyError) as error:
            self.server.errors.append(repr(error))
            self.send_error(400, "Unexpected request")


def fixture(root, stream, replies, tools):
    state, folder = root / "state", root / "workspace"
    for directory in (state, folder):
        directory.mkdir(parents=True, mode=0o700)
    (folder / "evidence.txt").write_text(READ_MARKER + "\n")
    directory = os.fsencode(state)

    def read(reader, op, **fields):
        record = take(reader(directory, wire(dict(op=op, chat="owned", **fields))))
        assert record["ok"], record
        return record["data"]

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.stream, peer.replies, peer.requests, peer.errors = stream, replies, [], []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        store = lib.dc_open(directory)
        assert store
        try:
            assert lib.dc_add_chat(store, b"owned", b"Output continuation", os.fsencode(folder))
            config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1",
                               model="fixture", protocol=PROTOCOL, max_tokens=128,
                               stream=stream, desktop_tools="ask" if tools else "noTools"))
            result = take(lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, b""))
        finally:
            lib.dc_close(store)
            peer.shutdown()
            thread.join(3)
        assert not peer.errors, peer.errors
        store = lib.dc_open(directory)
        assert store
        try:
            messages = read(lib.dc_read_view, "chat.messages")
            outcomes = read(lib.dc_read_view, "chat.outcomes")
            segment, = read(lib.dc_read_trajectory, "trace.segments")["items"]
            trace = read(lib.dc_read_trajectory, "trace.export", segment=segment["id"])
        finally:
            lib.dc_close(store)
        assert not trace["more"], trace["nextCursor"]
        assert sorted(item.name for item in folder.iterdir()) == ["evidence.txt"]
        assert (folder / "evidence.txt").read_text() == READ_MARKER + "\n"
        return result, peer.requests, messages, outcomes, segment, trace["items"]


def inspect_completion(root, stream):
    tool = dict(type="tool_use", id=CALL_ID, name="read_file", input=dict(path="evidence.txt"))
    replies = [([tool], "tool_use", 7), ([text_block(FIRST)], "max_tokens", 128),
               ([text_block(LAST)], "end_turn", 9)]
    result, requests, messages, outcomes, segment, events = fixture(root, stream, replies, tools=True)
    assert result["status"] == "completed", result
    answer = result["text"]
    assert answer.count(FIRST) == answer.count(LAST) == 1 and answer.index(FIRST) < answer.index(LAST), answer
    assert len(requests) == 3, requests
    assert any(tool.get("function", tool)["name"] == "read_file" for tool in requests[0]["tools"]), requests[0]
    assert not requests[2].get("tools"), requests[2]
    for request in requests[1:]:
        blocks = [block for message in request["messages"] if isinstance(message["content"], list)
                  for block in message["content"]]
        if PROTOCOL == "anthropic":
            receipt, = [block for block in blocks if block["type"] == "tool_result"]
            assert receipt["tool_use_id"] == CALL_ID and READ_MARKER in receipt["content"], receipt
        else:
            receipt, = [message for message in request["messages"] if message["role"] == "tool"]
            assert receipt["tool_call_id"] == CALL_ID and READ_MARKER in receipt["content"], receipt
    assert FIRST in wire(requests[2]).decode(), requests[2]
    assert sum(message["role"] == "user" and message["content"] == PROMPT for message in messages) == 1, messages
    assert messages[-1]["role"] == "assistant" and messages[-1]["content"] == answer, messages
    assert not outcomes, outcomes
    assert sum(event["kind"] == "tool.result" for event in events) == 1, events
    assert segment["status"] == "completed" and segment["usage"]["outputTokens"] == 144, segment
    print(f"PASS {PROTOCOL} stream={stream}: synthesized answer, tool receipt once, 144 output tokens and durable history")


def inspect_stop(root, stream, replies, tools):
    result, requests, messages, outcomes, segment, events = fixture(root, stream, replies, tools=tools)
    assert result["status"] == "budget" and result.get("budgetKind") == "model_output", result
    assert len(requests) == len(replies), requests
    assert messages == [message for message in messages if message["role"] == "user"], messages
    assert len(messages) == 1 and messages[0]["content"] == PROMPT, messages
    outcome, = outcomes
    assert outcome["budgetKind"] == "model_output" and outcome["canContinue"], outcome
    assert not any(event["kind"] == "tool.result" for event in events), events
    assert segment["status"] == "budget", segment


def inspect_retry(root, output=True):
    state, folder = root / "state", root / "workspace"
    state.mkdir(parents=True, mode=0o700)
    folder.mkdir()
    source = folder / "evidence.txt"
    source.write_text(READ_MARKER)
    read = dict(type="tool_use", id=CALL_ID, name="read_file", input={"path": source.name})
    unexecuted = dict(type="tool_use", id="truncated", name="write_file",
                      input={"path": "never.txt", "text": "never", "expected_sha256": "new"})
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.stream, peer.requests, peer.errors = True, [], []
        fault = ([unexecuted], "max_tokens", 128) if output else ([], "http_error", 0)
        peer.replies = [([read], "tool_use", 8), fault,
                        ([text_block(LAST)], "end_turn", 7)]
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                           protocol=PROTOCOL, max_tokens=128, stream=True, desktop_tools="ask"))
        directory = os.fsencode(state)
        try:
            store = lib.dc_open(directory)
            assert store
            try:
                assert lib.dc_add_chat(store, b"owned", b"Retry output", os.fsencode(folder))
                stopped = take(lib.dc_run_with_secret(store, b"owned", config, PROMPT.encode(), None, b""))
                if output:
                    assert stopped["status"] == "budget" and stopped["budgetKind"] == "model_output", stopped
                else:
                    assert stopped["status"] == "failed" and "503" in stopped["text"], stopped
            finally:
                lib.dc_close(store)
            outcomes = take(lib.dc_read_view(directory, wire(dict(op="chat.outcomes", chat="owned"))))
            [outcome] = outcomes["data"]
            assert stopped["retryRun"] == outcome["retryRun"], (stopped, outcome)
            store = lib.dc_open(directory)
            assert store
            try:
                previous = stopped["retryRun"].encode()
                continued = take(lib.dc_retry_chat_turn(store, b"owned", config, previous, None, b""))
                assert continued == {"status": "completed", "text": LAST}, continued
                stale = take(lib.dc_retry_chat_turn(store, b"owned", config, previous, None, b""))
                assert stale["status"] == "busy", stale
                messages = take(lib.dc_read_view(directory, wire(dict(op="chat.messages", chat="owned"))))["data"]
                [user] = [m for m in messages if m["role"] == "user"]
                assert user["content"] == PROMPT
                edit = dict(op="chat.editLatest", chat="owned", child="edited",
                            sequence=user["sequence"], sourceHash=user["sourceHash"])
                rejected = take(lib.dc_workspace_request(store, wire(dict(edit, sourceHash="0" * 64))))
                assert not rejected["ok"], rejected
                branch = take(lib.dc_workspace_request(store, wire(edit)))
                assert branch["ok"] and branch["data"]["through"] == -1, branch
                original = take(lib.dc_read_view(directory, wire(dict(op="chat.messages", chat="owned"))))["data"]
                assert original == messages
                child = take(lib.dc_read_view(directory, wire(dict(op="chat.messages", chat="edited"))))["data"]
                assert child == [], child
                draft = take(lib.dc_workspace_request(store, wire(dict(op="chats.metadata", id="edited"))))["data"]
                assert draft["draft"] == PROMPT, draft
            finally:
                lib.dc_close(store)
        finally:
            peer.shutdown()
            thread.join()
    assert not peer.errors and len(peer.requests) == 3, peer.errors
    assert peer.requests[-1].get("tools")
    history = wire(peer.requests[-1]["messages"]).decode()
    assert READ_MARKER in history and "never.txt" not in history
    assert not (folder / "never.txt").exists() and source.read_text() == READ_MARKER
    print(f"PASS {PROTOCOL}: cold retry ({'output cap' if output else 'HTTP 503'}) reuses input and "
          "paired read; edit draft forks with unchanged parent")


Event = C.CFUNCTYPE(None, P, S, S)
Approval = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approval), ("cancel", Cancel)]


def inspect_settled_recovery(root, mode, stream=True):
    """Use separate foreground worker and owner handles, as macOS does."""
    state, folder = root / "state", root / "workspace"
    state.mkdir(parents=True, mode=0o700)
    folder.mkdir()
    (folder / "evidence.txt").write_text(READ_MARKER)
    effect = folder / "effect.txt"
    marker = "The preceding model response reached its output limit."
    original_system = "Owned original system instruction."
    tool_ids = [f"settled_{i:02}" for i in range(18)]
    approvals = []
    dispatch_events = []
    visible_deltas = []
    cancelled = threading.Event()
    evidence = {}
    terminal_events = []
    calls = [dict(type="tool_use", id=cid, name="read_file", input=dict(path="evidence.txt"))
             for cid in tool_ids[:17]]
    calls.append(dict(type="tool_use", id=tool_ids[-1], name="write_file",
                      input=dict(path=effect.name, text=READ_MARKER, expected_sha256="new")))
    refused = dict(type="tool_use", id="unsolicited", name="write_file",
                   input=dict(path="never.txt", text="never", expected_sha256="new"))
    manual_modes = {"synthesis-cap", "synthesis-tool", "synthesis-http", "unfinished",
                    "malformed-status", "missing-status", "empty-answer"}
    complete = "DUNLIN_OUTPUT_STATUS: COMPLETE"

    @Approval
    def approve(_, name, arguments):
        approvals.append((name, json.loads(arguments)))
        return int(name == b"write_file" and approvals[-1][1]["path"] == effect.name)

    def change_checkpoint():
        with closing(connect(state / "conversations.sqlite")) as db, db:
            db.execute("UPDATE chats SET state=json_set(state,'$._dunlin_run',?) WHERE id='owned'", ("a"*64,))

    def change_receipt():
        with closing(connect(state / "conversations.sqlite")) as db, db:
            receipts = db.execute("SELECT count(*) FROM tool_records WHERE chat='owned' AND stage='committed'").fetchone()
            assert receipts == (18,), receipts
            if mode == "receipt-id":
                changed = db.execute("UPDATE tool_records SET call_id='unpaired' WHERE chat='owned' AND call_id='settled_00'")
            elif mode.startswith("receipt-arguments"):
                changed = db.execute("UPDATE tool_records SET arguments=json_set(arguments,'$.path','unpaired.txt') "
                                     "WHERE chat='owned' AND call_id='settled_17'")
            else:
                changed = db.execute("UPDATE tool_records SET result='unpaired body' WHERE chat='owned' AND call_id='settled_00'")
            assert changed.rowcount == 1
            evidence["receipt_changed"] = True

    @Event
    def event(_, kind, body):
        if kind == b"tool.pre_execute":
            dispatch_events.append(kind)
        if kind == b"delta":
            visible_deltas.append(body)
        if kind == b"turn.end":
            terminal_events.append(body)
            if mode == "cancel-before-synthesis" and body == b"budget":
                cancelled.set()
            if mode in ("receipt-id", "receipt-body", "receipt-arguments-before-request") and body == b"budget":
                try:
                    change_receipt()
                except Exception as error:
                    evidence["receipt_fault"] = repr(error)
        if mode == "stale-checkpoint" and kind == b"turn.start" and terminal_events == [b"budget"]:
            try:
                change_checkpoint()
            except Exception as error:
                evidence["checkpoint_fault"] = repr(error)

    @Cancel
    def cancel(_):
        return int(cancelled.is_set())

    hooks = Hooks(None, event, approve, cancel)

    def capped():
        message = {"role": "assistant"}
        if mode == "empty":
            message["content"] = " \t"
        elif mode == "partial":
            message.update(content="提案未完成。",
                           tool_calls=[dict(id="fragment", type="function",
                                           function=dict(name="write_file", arguments='{"path":'))])
        else:
            message["reasoning_content"] = "PRIVATE_REASONING_SENTINEL"
            if not stream:
                message["content"] = None
        usage = dict(prompt_tokens=70, completion_tokens=128,
                     completion_tokens_details=dict(reasoning_tokens=125))
        if not stream:
            return wire(dict(choices=[dict(index=0, message=message, finish_reason="length")], usage=usage))
        for call in message.get("tool_calls", []):
            call["index"] = 0
        frames = [dict(choices=[dict(index=0, delta=message, finish_reason=None)]),
                  dict(choices=[dict(index=0, delta={}, finish_reason="length")]),
                  dict(choices=[], usage=usage)]
        body = b"".join(b"data: " + wire(frame) + b"\n\n" for frame in frames)
        return body if mode == "interrupted" else body + b"data: [DONE]\n\n"

    class SettledPeer(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            try:
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                assert self.path == "/v1/chat/completions"
                assert request["model"] == "fixture" and request["max_tokens"] == 128
                index = len(self.server.requests)
                self.server.requests.append(request)
                if index < 2:
                    assert request["tools"]
                    batch = calls[:9] if index == 0 else calls[9:]
                    response = chat_reply(batch, "tool_use", 9, stream)
                elif index == 2:
                    evidence["mtime"] = effect.stat().st_mtime_ns
                    if mode == "input":
                        body = wire(dict(error=dict(code="context_length_exceeded")))
                        self.send_response(400)
                        self.send_header("Content-Type", "application/json")
                        self.send_header("Content-Length", str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                        return
                    if mode == "http":
                        self.send_error(503)
                        return
                    if mode == "transport":
                        self.close_connection = True
                        return
                    response = b" " * 8192 if mode == "bytes" else capped()
                elif index == 3:
                    assert not request.get("tools") and "tool_choice" not in request, request
                    messages = request["messages"]
                    [system] = [m["content"] for m in messages if m["role"] == "system"]
                    assert original_system in system and marker in system, system
                    assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT]
                    assert [m["tool_call_id"] for m in messages if m["role"] == "tool"] == tool_ids
                    assert "PRIVATE_REASONING_SENTINEL" not in wire(messages).decode()
                    assert "fragment" not in wire(messages).decode()
                    if mode == "cancel":
                        cancelled.set()
                    if mode == "stale-commit":
                        change_checkpoint()
                    if mode in ("receipt-after-request", "receipt-arguments-after-request"):
                        change_receipt()
                    if mode == "synthesis-http":
                        self.send_error(503)
                        return
                    if mode == "synthesis-cap":
                        response = chat_reply([text_block(FIRST)], "max_tokens", 128, stream)
                    elif mode == "synthesis-tool":
                        response = chat_reply([refused], "tool_use", 10, stream)
                    else:
                        answer = {
                            "unfinished": "DUNLIN_OUTPUT_STATUS: INCOMPLETE\n" + LAST,
                            "malformed-status": complete + " (probably)\n" + LAST,
                            "missing-status": LAST,
                            "empty-answer": complete + "\n \t",
                            **dict.fromkeys(COLD_MISMATCH_MODES, "DUNLIN_OUTPUT_STATUS: INCOMPLETE\n" + LAST),
                        }.get(mode, complete + "\n" + LAST)
                        response = chat_reply([text_block(answer)], "end_turn", 9, stream)
                elif index == 4 and (mode in manual_modes or mode in COLD_MISMATCH_MODES):
                    assert request["tools"]
                    assert not any(marker in (m.get("content") or "") for m in request["messages"] if m["role"] == "system")
                    assert [m["tool_call_id"] for m in request["messages"] if m["role"] == "tool"] == tool_ids
                    response = chat_reply([text_block(LAST)], "end_turn", 9, stream)
                else:
                    raise AssertionError(f"Unexpected request {index}")
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream" if stream else "application/json")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
            except (BrokenPipeError, ConnectionResetError):
                if mode not in ("cancel", "bytes"):
                    self.server.errors.append("Unexpected disconnect")
            except Exception as error:
                self.server.errors.append(repr(error))
                self.send_error(500)

    directory = os.fsencode(state)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), SettledPeer) as peer:
        peer.requests, peer.errors = [], []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        owner = worker = None
        try:
            config = wire(dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1", model="fixture",
                               protocol="chat", stream=stream, desktop_tools="ask", max_tokens=128,
                               desktop_context_recovery=False, desktop_topic_title=True,
                               system_prompt=original_system, max_response_bytes=4096 if mode == "bytes" else 1048576))
            owner = lib.dc_open(directory)
            assert owner and lib.dc_add_chat(owner, b"owned", b"Settled cap", os.fsencode(folder))
            if mode == "unknown":
                # The last tool really writes, then its receipt transaction fails.
                with closing(connect(state / "conversations.sqlite")) as db, db:
                    db.execute("""CREATE TRIGGER fail_owned_receipt BEFORE UPDATE OF state ON chats
                        WHEN json_extract(NEW.state,'$.messages[#-1].tool_call_id')='settled_17'
                        BEGIN SELECT RAISE(ABORT,'owned result commit fault'); END""")
            worker = lib.dc_open_chat_worker(owner, b"owned")
            assert worker
            committed = C.c_int()
            result = take(lib.dc_run_message_with_live_permissions(
                worker, b"owned", config, PROMPT.encode(), C.byref(hooks), b"", None, C.byref(committed),
                None, None, None, None))
            assert committed.value and "checkpoint_fault" not in evidence and "receipt_fault" not in evidence, evidence
            lib.dc_close(worker)
            worker = None
            lib.dc_close(owner)
            owner = lib.dc_open(directory)
            assert owner
            def outcome_view():
                return take(lib.dc_read_view(directory, wire(dict(op="chat.outcomes", chat="owned"))))["data"]

            if mode in COLD_MISMATCH_MODES:
                [original_outcome] = outcome_view()
                assert original_outcome["canContinue"] and original_outcome["retryRun"] == result["retryRun"]
                with closing(connect(state / "conversations.sqlite")) as db, db:
                    original_checkpoint, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
                    saved = json.loads(original_checkpoint)
                    batches = [message["tool_calls"] for message in saved["messages"]
                               if message.get("role") == "assistant" and message.get("tool_calls")]
                    assert [len(batch) for batch in batches] == [9, 9]
                    if mode == "proposal-arguments":
                        function = batches[-1][-1]["function"]
                        args = json.loads(function["arguments"])
                        function["arguments"] = wire(dict(args, path="unpaired.txt")).decode()
                    else:
                        slot = 0 if mode == "unclosed-first-proposal" else -1
                        batches[slot].append(dict(id="missing", type="function",
                                                  function=dict(name="read_file", arguments='{"path":"evidence.txt"}')))
                    db.execute("UPDATE chats SET state=? WHERE id='owned'", (wire(saved).decode(),))
                evidence["receipt_changed"] = True

            outcomes = outcome_view()
            expected = {"input": ("budget", "model context window exceeded"),
                        "bytes": ("budget", "model response exceeds byte limit"),
                        "interrupted": ("failed", "incomplete SSE stream"),
                        "http": ("failed", "model HTTP 503"),
                        "transport": ("failed", "model connection or TLS transfer failed")}
            if mode in RECEIPT_MISMATCH_MODES:
                expected_requests = 4 if mode.endswith("after-request") or mode in COLD_MISMATCH_MODES else 3
                assert evidence.get("receipt_changed") and not peer.errors, (evidence, peer.errors)
                assert result["status"] == "budget" and len(peer.requests) == expected_requests, (mode, result, len(peer.requests))
                [outcome] = outcomes
                with closing(connect(state / "conversations.sqlite")) as db:
                    run, status = db.execute("SELECT json_extract(state,'$._dunlin_run'),"
                                             "json_extract(state,'$.messages[#-1].role') FROM chats WHERE id='owned'").fetchone()
                    assert status == "tool"
                    assert db.execute("SELECT count(*) FROM tool_records WHERE chat='owned' AND stage='committed'").fetchone() == (18,)
                refused_retry = take(lib.dc_retry_chat_turn(owner, b"owned", config, run.encode(), C.byref(hooks), b""))
                assert refused_retry["status"] == "busy" and len(peer.requests) == expected_requests, (
                    refused_retry, len(peer.requests), len(dispatch_events))
                assert outcome["budgetKind"] == "model_output" and outcome["retryBlocked"] == "tool_receipts", outcome
                assert not outcome["canContinue"] and not outcome.get("retryRun"), outcome
                if mode in COLD_MISMATCH_MODES:
                    with closing(connect(state / "conversations.sqlite")) as db, db:
                        db.execute("UPDATE chats SET state=? WHERE id='owned'", (original_checkpoint,))
                    continued = take(lib.dc_retry_chat_turn(owner, b"owned", config, run.encode(), C.byref(hooks), b""))
                    assert continued == dict(status="completed", text=LAST) and len(peer.requests) == 5, (continued, peer.errors)
                else:
                    assert not result.get("retryRun"), result
                assert len(approvals) == 1 and len(dispatch_events) == 18
                assert effect.read_text() == READ_MARKER and effect.stat().st_mtime_ns == evidence["mtime"]
                assert not (folder / "unpaired.txt").exists()
                print(f"PASS native owner: {mode} blocked stale receipt continuation, preserved 18 records and one write")
                return
            if mode == "unknown":
                assert result["status"] == "unknown" and "retryRun" not in result, result
                assert len(peer.requests) == 2 and effect.read_text() == READ_MARKER
                [outcome] = outcomes
                assert not outcome["canContinue"] and not outcome.get("retryRun"), outcome
                refused_retry = take(lib.dc_retry_chat_turn(
                    owner, b"owned", config, b"f"*64, C.byref(hooks), b""))
                assert refused_retry["status"] == "busy" and len(peer.requests) == 2
                assert len(approvals) == 1 and len(dispatch_events) == 18 and not peer.errors
                print("PASS native owner: dispatched write with unknown result stays in recovery")
                return
            if mode in ("stale-checkpoint", "stale-commit", "cancel-before-synthesis"):
                assert result["status"] == "budget" and len(peer.requests) == (4 if mode == "stale-commit" else 3), (mode, result)
                [outcome] = outcomes
                assert outcome["budgetKind"] == "model_output", outcome
                if mode.startswith("stale-"):
                    assert not outcome.get("retryRun") and not result.get("retryRun"), (outcome, result)
                    with closing(connect(state / "conversations.sqlite")) as db, db:
                        run = db.execute("SELECT json_extract(state,'$._dunlin_run') FROM chats").fetchone()
                    assert run == ("a"*64,), run
            elif mode in expected:
                status, detail = expected[mode]
                assert result["status"] == status and detail in result["text"], (mode, result)
                assert not result.get("budgetKind") and len(peer.requests) == 3, (mode, result)
            elif mode in manual_modes or mode == "cancel":
                assert len(peer.requests) == 4, (mode, result, peer.errors)
                [outcome] = outcomes
                assert outcome["budgetKind"] == "model_output" and outcome["canContinue"], outcome
                assert "18 次工具结果" in outcome["text"] and "0 次结果待核对" in outcome["text"], outcome
                assert result["status"] == ("cancelled" if mode == "cancel" else "budget"), result
                if mode != "cancel":
                    token = outcome["retryRun"].encode()
                    assert result["retryRun"] == outcome["retryRun"], result
                    history = take(lib.dc_read_view(directory, wire(dict(op="chat.messages", chat="owned"))))["data"]
                    assert not any(m.get("content") == LAST for m in history), history
                    refused_retry = take(lib.dc_retry_chat_turn(owner, b"owned", config, b"f"*64, C.byref(hooks), b""))
                    assert refused_retry["status"] == "busy" and len(peer.requests) == 4
                    continued = take(lib.dc_retry_chat_turn(owner, b"owned", config, token, C.byref(hooks), b""))
                    assert continued == dict(status="completed", text=LAST), continued
                    stale = take(lib.dc_retry_chat_turn(owner, b"owned", config, token, C.byref(hooks), b""))
                    assert stale["status"] == "busy" and len(peer.requests) == 5
            else:
                assert result == dict(status="completed", text=LAST), (mode, result, peer.errors)
                assert len(peer.requests) == 4 and not outcomes, (mode, outcomes)
                resumed = take(lib.dc_run_with_secret(owner, b"owned", config, None, C.byref(hooks), b""))
                assert resumed == result and len(peer.requests) == 4, resumed
            messages = take(lib.dc_read_view(directory, wire(dict(op="chat.messages", chat="owned"))))["data"]
            assert [m["content"] for m in messages if m["role"] == "user"] == [PROMPT]
            if mode in manual_modes or mode in ("reasoning", "partial", "empty"):
                assert messages[-1]["role"] == "assistant" and messages[-1]["content"] == LAST
            assert not any(marker in (m.get("content") or "") for m in messages)
            assert b"DUNLIN_OUTPUT_STATUS:" not in b"".join(visible_deltas)
            assert not any("DUNLIN_OUTPUT_STATUS:" in (m.get("content") or "") for m in messages)
            with closing(connect(state / "conversations.sqlite")) as db, db:
                rows = db.execute("SELECT call_id,stage FROM tool_records WHERE chat='owned' ORDER BY id").fetchall()
            assert rows == [(cid, "committed") for cid in tool_ids], rows
            assert len(approvals) == 1 and len(dispatch_events) == 18, (approvals, dispatch_events)
            assert effect.read_text() == READ_MARKER and effect.stat().st_mtime_ns == evidence["mtime"]
            assert not (folder / "never.txt").exists()
            assert not peer.errors, peer.errors
            print(f"PASS native owner: {mode} stream={stream}, 18 receipts and one original write")
        finally:
            if worker:
                lib.dc_close(worker)
            if owner:
                lib.dc_close(owner)
            peer.shutdown()
            thread.join(3)


if "--settled-receipt-mismatch" in sys.argv[3:]:
    assert PROTOCOL == "chat" and sys.platform == "darwin"
    selected = tuple(mode for mode in RECEIPT_MISMATCH_MODES if mode in sys.argv[3:]) or RECEIPT_MISMATCH_MODES
    with tempfile.TemporaryDirectory(prefix="dunlin-output-receipt-mismatch-") as directory:
        for mode in selected:
            inspect_settled_recovery(Path(directory) / mode, mode)
    raise SystemExit(0)


if "--compare-output-cap" in sys.argv[3:]:
    assert PROTOCOL == "chat" and sys.platform == "darwin"
    read = dict(type="tool_use", id=CALL_ID, name="read_file", input=dict(path="evidence.txt"))
    write = dict(type="tool_use", id="capped-write", name="write_file",
                 input=dict(path="must-not-exist.txt", text="owned fixture", expected_sha256="new"))
    partial = "Fixture report draft."
    with tempfile.TemporaryDirectory(prefix="dunlin-dsh-output-cap-") as directory:
        root = Path(directory)
        result, requests, messages, outcomes, segment, events = fixture(
            root, True, [([read], "tool_use", 5), ([text_block(partial), write], "max_tokens", 128)], tools=True)
        assert result["status"] == "budget" and result.get("budgetKind") == "model_output", result
        assert len(requests) == 2 and segment["status"] == "budget", (requests, segment)
        assert sum(event["kind"] == "tool.result" for event in events) == 1, events
        assert [row["tool_call_id"] for row in requests[1]["messages"] if row["role"] == "tool"] == [CALL_ID]
        assert len(outcomes) == 1 and outcomes[0]["budgetKind"] == "model_output", outcomes
        with closing(connect(root / "state/conversations.sqlite")) as db:
            records = db.execute("SELECT call_id,name,stage FROM tool_records WHERE chat='owned' ORDER BY id").fetchall()
            assert records == [(CALL_ID, "read_file", "committed")], records
            assert db.execute("SELECT count(*) FROM grant_records WHERE chat='owned'").fetchone() == (0,)
            checkpoint, = db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
        assert "capped-write" not in checkpoint and partial not in checkpoint, checkpoint
        assert [row["content"] for row in messages if row["role"] == "user"] == [PROMPT]
        print(json.dumps(dict(id="settled-read-output-limit", finish=result["budgetKind"],
                              requests=len(requests), settled=[row[0] for row in records],
                              dispatched=[row[1] for row in records],
                              cappedToolCommitted=False, partialTextCommitted=False)))
    raise SystemExit(0)


with tempfile.TemporaryDirectory(prefix="dunlin-output-continuation-") as temporary:
    root = Path(temporary)
    for stream in (False, True):
        inspect_completion(root / f"complete-{stream}", stream)
        tool = dict(type="tool_use", id=CALL_ID, name="read_file", input=dict(path="evidence.txt"))
        inspect_stop(root / f"unfinished-tool-{stream}", stream,
                     [([text_block(FIRST), tool], "max_tokens", 128)], tools=True)
        inspect_stop(root / f"repeated-{stream}", stream,
                     [([text_block(FIRST)], "max_tokens", 128)] * 2, tools=False)
        inspect_stop(root / f"exhausted-{stream}", stream,
                     [([text_block(part)], "max_tokens", 128) for part in (FIRST, LAST, "仍未结束。")],
                     tools=False)
        inspect_stop(root / f"unexpected-tool-{stream}", stream,
                     [([text_block(FIRST)], "max_tokens", 128), ([tool], "tool_use", 4)], tools=True)
        middle = "报告的第二部分。"
        replies = [([text_block(part)], stop, tokens) for part, stop, tokens in
                   ((FIRST, "max_tokens", 128), (middle, "max_tokens", 128),
                    (FIRST + middle + LAST, "end_turn", 20))]
        result, requests, messages, outcomes, segment, _ = fixture(
            root / f"two-continuations-{stream}", stream, replies, tools=False)
        assert result == {"status": "completed", "text": FIRST + middle + LAST}, result
        assert len(requests) == 3 and len(messages) == 2 and not outcomes, (requests, messages, outcomes)
        assert segment["usage"]["outputTokens"] == 276, segment
        print(f"PASS {PROTOCOL} stream={stream}: repeated draft, bounded continuation and unwanted tools settle without replay")

    result, requests, messages, _, _, events = fixture(
        root / "missing-terminal", True, [([text_block(FIRST)], "missing_message_stop", 128)], tools=False)
    assert result["status"] == "failed" and (
        "message_stop" if PROTOCOL == "anthropic" else "[DONE]") in result["text"], result
    assert len(requests) == len(messages) == 1 and messages[0]["role"] == "user", messages
    assert not any(event["kind"] == "tool.result" for event in events), events
    print("PASS an interrupted SSE response never starts continuation")
    inspect_retry(root / "manual-retry")
    inspect_retry(root / "manual-retry-503", output=False)


    if PROTOCOL == "chat" and sys.platform == "darwin":
        for mode in ("reasoning", "empty", "partial", "synthesis-cap", "synthesis-tool", "synthesis-http", "cancel",
                     "input", "bytes", "http", "transport", "interrupted", "cancel-before-synthesis",
                     "stale-checkpoint", "stale-commit", "unknown", "unfinished",
                     "malformed-status", "missing-status", "empty-answer", *RECEIPT_MISMATCH_MODES):
            inspect_settled_recovery(root / mode, mode)
        inspect_settled_recovery(root / "plain-reasoning", "reasoning", stream=False)
