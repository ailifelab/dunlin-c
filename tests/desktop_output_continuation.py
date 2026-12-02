"""Chat and Anthropic output-token continuation through the desktop HTTP tool loop."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading


lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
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
