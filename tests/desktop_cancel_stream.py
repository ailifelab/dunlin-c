"""Stop an in-flight Chat stream after an already committed tool result."""

import ctypes as C
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_our_free_model import SDK, server, wire, wire_sdk


PARTIAL = "Discard this incomplete answer · 中文"
TOOL_VALUE = "owned-read-result"
CALL = dict(id="owned-read", index=0, type="function",
            function=dict(name="read_file", arguments='{"path":"owned.txt"}'))


def delta(content, finish=None):
    return b"data: " + wire(dict(choices=[dict(index=0, delta=content, finish_reason=finish)])) + b"\n\n"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.path == "/v1/chat/completions"
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert request["stream"] is True
        self.server.requests.append(request)
        step = len(self.server.requests)
        if step == 2:
            body = delta(dict(tool_calls=[CALL])) + delta({}, "tool_calls")
        else:
            text = {1: "Original completed answer", 3: PARTIAL, 4: "Fresh completed answer"}[step]
            body = delta(dict(content=text))
            if step != 3:
                body += delta({}, "stop")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        if step != 3:
            body += b"data: [DONE]\n\n"
            self.send_header("Content-Length", str(len(body)))
        elif self.server.disconnect:
            self.send_header("Content-Length", str(len(body) + 1024))
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()
        if step == 3 and not (self.server.disconnect or self.server.clean_eof):
            self.server.release.wait(12)


def main():
    sdk = SDK(sys.argv[1])
    wire_sdk(sdk)
    pointer, string = C.c_void_p, C.c_char_p
    sdk.lib.dc_read_view.argtypes = [string, string]
    sdk.lib.dc_read_view.restype = pointer
    sdk.lib.dc_workspace_request.argtypes = [pointer, string]
    sdk.lib.dc_workspace_request.restype = pointer
    event_type = C.CFUNCTYPE(None, pointer, string, string)
    approval_type = C.CFUNCTYPE(C.c_int, pointer, string, string)
    cancel_type = C.CFUNCTYPE(C.c_int, pointer)

    class Hooks(C.Structure):
        _fields_ = [("user", pointer), ("event", event_type), ("approve", approval_type),
                    ("cancelled", cancel_type)]

    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as temp, server(Peer) as peer:
        root = Path(temp)
        work = root / "work"
        work.mkdir()
        (work / "owned.txt").write_text(TOOL_VALUE, encoding="utf-8")
        peer.requests = []
        peer.disconnect = "--disconnect" in sys.argv[3:]
        peer.clean_eof = "--clean-eof" in sys.argv[3:]
        peer.release = threading.Event()
        model_timeout = "--model-timeout" in sys.argv[3:]
        task_timeout = "--task-timeout" in sys.argv[3:]
        approvals = []
        stop = False
        seen = ""
        armed = False

        @event_type
        def event(_, name, text):
            nonlocal stop, seen
            if armed and name == b"delta":
                seen += text.decode()
                stop = seen == PARTIAL and not (peer.disconnect or peer.clean_eof or model_timeout or task_timeout)

        @approval_type
        def approve(_, name, text):
            approvals.append((name, text))
            return 0

        @cancel_type
        def cancelled(_):
            return int(stop)

        hooks = Hooks(None, event, approve, cancelled)
        directory = os.fsencode(root)
        db = sdk.lib.dc_open(directory)
        assert db and sdk.lib.dc_add_chat(db, b"chat", b"Stop fixture", os.fsencode(work))
        config = wire(dict(base_url="http://127.0.0.1:{}/v1".format(peer.server_port),
                           model="fixture", protocol="chat", stream=True, desktop_tools="readOnly",
                           desktop_auth="none", timeout_ms=800 if model_timeout else 5000,
                           task_timeout_ms=1000 if task_timeout else 10000))

        def view(op):
            record = sdk.take(sdk.lib.dc_read_view(directory, wire(dict(op=op, chat="chat"))))
            assert record["ok"], record
            return record["data"]

        def run(prompt):
            return sdk.take(sdk.lib.dc_run_with_secret(db, b"chat", config, prompt,
                                                       C.byref(hooks), b""))

        try:
            assert sdk.take(sdk.lib.dc_workspace_request(
                db, wire(dict(op="trace.config", enabled=False))))["ok"]
            first = run(b"Establish completed history")
            assert first["status"] == "completed", first
            prior = view("chat.messages")
            armed = True
            try:
                result = run(b"Read the file before answering")
            finally:
                peer.release.set()
            if task_timeout:
                assert seen == PARTIAL and result["status"] == "timeout", (seen, result)
                assert run(None)["status"] == "timeout" and len(peer.requests) == 3
                print("PASS task timeout closes turn without replay")
                return
            if peer.disconnect or peer.clean_eof or model_timeout:
                expected = "timeout" if model_timeout else "failed"
                assert seen == PARTIAL and result["status"] == expected, (seen, result)
                messages = view("chat.messages")
                assert messages[:len(prior)] == prior
                assert messages[-1]["role"] == "tool" and TOOL_VALUE in messages[-1]["content"]
                assert PARTIAL not in json.dumps(messages, ensure_ascii=False)
                assert len(peer.requests) == 3 and not approvals
                sdk.lib.dc_close(db)
                db = sdk.lib.dc_open(directory)
                assert db and view("chat.messages") == messages
                assert run(None)["status"] == "completed"
                assert len(peer.requests) == 4 and not approvals
                history = peer.requests[-1]["messages"]
                assert history == peer.requests[-2]["messages"], history
                assert view("chat.messages")[-1]["content"] == "Fresh completed answer"
                print("PASS disconnected visible draft; explicit resume uses committed read without replay")
                return
            assert stop and seen == PARTIAL and result["status"] == "cancelled", (seen, result)
            messages = view("chat.messages")
            outcomes = view("chat.outcomes")
            assert messages[:len(prior)] == prior and len(peer.requests) == 3
            assert messages[-1]["role"] == "tool" and TOOL_VALUE in messages[-1]["content"], messages
            assert PARTIAL not in json.dumps(messages, ensure_ascii=False)
            assert outcomes[-1]["status"] == 2 and PARTIAL not in json.dumps(outcomes, ensure_ascii=False)
            assert not approvals

            sdk.lib.dc_close(db)
            db = sdk.lib.dc_open(directory)
            assert db and view("chat.messages") == messages and view("chat.outcomes") == outcomes
            assert len(peer.requests) == 3
            armed = stop = False
            assert run(b"Continue from saved history")["status"] == "completed"
            assert len(peer.requests) == 4
            next_input = json.dumps(peer.requests[-1], ensure_ascii=False)
            assert "Original completed answer" in next_input and TOOL_VALUE in next_input
            assert PARTIAL not in next_input
            assert view("chat.messages")[-1]["content"] == "Fresh completed answer"
            print("PASS stopped visible draft; committed read and reply survive reopen without replay")
        finally:
            if db:
                sdk.lib.dc_close(db)


if __name__ == "__main__":
    main()
