"""Anthropic output-token continuation through the desktop HTTP and tool loop."""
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
    ("dc_read_view", [S, S], P), ("dc_read_trajectory", [S, S], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = arguments, result

PROMPT = "Read the fixture and give a complete report."
READ_MARKER = "DIRECT_READ_EVIDENCE"
FIRST = "已核对工作区。报告的第一部分。"
LAST = "报告的最后一部分。"
CALL_ID = "toolu_read_fixture"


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


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == "/v1/messages", self.path
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            index = len(self.server.requests)
            self.server.requests.append(request)
            assert request["stream"] is self.server.stream, request
            assert request["max_tokens"] == 128, request
            blocks, stop, output_tokens = self.server.replies[index]
            response = anthropic_reply(index, blocks, stop, output_tokens, self.server.stream)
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
                               model="fixture", protocol="anthropic", max_tokens=128,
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
    assert any(tool["name"] == "read_file" for tool in requests[0]["tools"]), requests[0]
    assert not requests[2].get("tools"), requests[2]
    for request in requests[1:]:
        blocks = [block for message in request["messages"] if isinstance(message["content"], list)
                  for block in message["content"]]
        receipt, = [block for block in blocks if block["type"] == "tool_result"]
        assert receipt["tool_use_id"] == CALL_ID and READ_MARKER in receipt["content"], receipt
    assert FIRST in wire(requests[2]).decode(), requests[2]
    assert sum(message["role"] == "user" and message["content"] == PROMPT for message in messages) == 1, messages
    assert messages[-1]["role"] == "assistant" and messages[-1]["content"] == answer, messages
    assert not outcomes, outcomes
    assert sum(event["kind"] == "tool.result" for event in events) == 1, events
    assert segment["status"] == "completed" and segment["usage"]["outputTokens"] == 144, segment
    print(f"PASS Anthropic stream={stream}: synthesized answer, tool receipt once, 144 output tokens and durable history")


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
        print(f"PASS Anthropic stream={stream}: repeated draft, bounded continuation and unwanted tools settle without replay")

    result, requests, messages, _, _, events = fixture(
        root / "missing-terminal", True, [([text_block(FIRST)], "missing_message_stop", 128)], tools=False)
    assert result["status"] == "failed" and "message_stop" in result["text"], result
    assert len(requests) == len(messages) == 1 and messages[0]["role"] == "user", messages
    assert not any(event["kind"] == "tool.result" for event in events), events
    print("PASS an interrupted SSE response never starts continuation")
