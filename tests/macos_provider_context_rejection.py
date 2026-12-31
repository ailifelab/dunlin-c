"""Exercise native Desktop's actual curl path after one committed workspace read."""
import argparse
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import sqlite3
import threading


READ = "Owned context rejection fixture.\n"
PRIVATE = "REMOTE_BODY_UNSAFE_MARKER_DO_NOT_DISCLOSE"
CONTEXT_CODE = "context_length_exceeded"
FIXED_TEXT = "model context window exceeded"
GENERIC_TEXT = "model HTTP 400 (check endpoint, credentials and tool support)"
GENERIC_403 = "model HTTP 403 (check endpoint, credentials and tool support)"
CALL_ID = "only-workspace-read"


def wire(value):
    return json.dumps(value).encode()


def provider_error(code, message=PRIVATE):
    return wire({"error": {"message": message, "type": "invalid_request_error", "code": code}})


class Provider(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        label = next(row["content"] for row in request["messages"] if row["role"] == "user")
        last = request["messages"][-1]
        self.server.posts.append((label, last["role"]))
        assert self.path == "/v1/chat/completions" and request["stream"] is True
        assert not self.headers.get("Authorization")
        if last["role"] == "user":
            tools = {item["function"]["name"] for item in request["tools"]}
            assert "read_file" in tools and not tools.intersection({"shell", "exec", "write_file"})
            choice = {"index": 0, "delta": {"role": "assistant", "tool_calls": [{
                "index": 0, "id": CALL_ID, "type": "function",
                "function": {"name": "read_file", "arguments": '{"path":"note.txt"}'},
            }]}, "finish_reason": None}
            finish = {"index": 0, "delta": {}, "finish_reason": "tool_calls"}
            reply = b'data: ' + wire({"choices": [choice]}) + b'\n\ndata: '
            reply += wire({"choices": [finish]}) + b'\n\ndata: [DONE]\n\n'
            self.respond(200, "text/event-stream", reply, len(reply))
            return

        assert last["role"] == "tool" and last["tool_call_id"] == CALL_ID
        assert len([item for item in request["messages"] if item["role"] == "tool"]) == 1
        receipt = json.loads(last["content"])
        assert receipt["text"] == READ and receipt["path"] == "note.txt"
        assert receipt["sha256"] == hashlib.sha256(READ.encode()).hexdigest()
        http_status, body, complete = self.server.errors[label]
        self.respond(http_status, "application/json", body, len(body) + (0 if complete else 18))

    def respond(self, status, content_type, body, declared_size):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(declared_size))
        self.end_headers()
        try:
            middle = len(body) // 2
            self.wfile.write(body[:middle])
            self.wfile.flush()
            self.wfile.write(body[middle:])
        except (BrokenPipeError, ConnectionResetError):
            # Older transports can stop reading before the error response ends.
            pass


EVENT = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)
APPROVE = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_char_p, C.c_char_p)
CANCELLED = C.CFUNCTYPE(C.c_int, C.c_void_p)


class Hooks(C.Structure):
    _fields_ = [("user", C.c_void_p), ("event", EVENT), ("approve", APPROVE),
                ("cancelled", CANCELLED)]


def open_library(path):
    library = C.CDLL(str(path))
    p, s = C.c_void_p, C.c_char_p
    for name, args, result in (
        ("dc_open", [s], p), ("dc_close", [p], None), ("dc_free", [p], None),
        ("dc_add_chat", [p, s, s, s], C.c_int), ("dc_messages", [p, s], p),
        ("dc_run_message_with_knowledge",
         [p, s, s, s, C.POINTER(Hooks), s, s, C.POINTER(C.c_int), p, s], p),
    ):
        function = getattr(library, name)
        function.argtypes, function.restype = args, result
    return library


def decode(library, result):
    assert result
    try:
        return json.loads(C.string_at(result))
    finally:
        library.dc_free(result)


def check_case(library, root, peer, label, expected_status, expected_text):
    data, workspace = root / f"{label}-data", root / f"{label}-workspace"
    data.mkdir(mode=0o700)
    workspace.mkdir(mode=0o700)
    note = workspace / "note.txt"
    note.write_bytes(READ.encode())
    previous = note.stat()
    chat = label.encode()
    settings = {"base_url": f"http://127.0.0.1:{peer.server_port}/v1",
                "model": "context-rejection-fixture", "stream": True,
                "protocol": "chat", "desktop_tools": "readOnly", "desktop_auth": "none"}
    if label == "typed-context-retry-always":
        settings["task_timeout_ms"] = 1600
        settings["desktop_retry_policy"] = {"mode": "always", "backoff": {
            "initialDelayMs": 100, "maxDelayMs": 100, "jitterRatio": 0,
        }}
    config = wire(settings)
    effects = []
    events = []

    @EVENT
    def observe(_, name, value):
        events.append((name or b"", value or b""))

    @APPROVE
    def decline(_, name, arguments):
        effects.append((name, arguments))
        return 0

    hooks = Hooks(None, observe, decline, CANCELLED())
    database = library.dc_open(bytes(data))
    assert database
    try:
        assert library.dc_add_chat(database, chat, chat, bytes(workspace))
        committed = C.c_int()
        result = decode(library, library.dc_run_message_with_knowledge(
            database, chat, config, chat, C.byref(hooks), b"", None, C.byref(committed), None, None))
        assert committed.value and not effects, result
        if expected_status == "failed":
            assert result.get("retryRun") and result.get("followupTerminal") == "settled", result
        else:
            assert not result.get("retryRun"), result
        messages = decode(library, library.dc_messages(database, chat))
        assert messages[-1]["role"] == "tool"
    finally:
        library.dc_close(database)

    posts = list(peer.posts)
    database = library.dc_open(bytes(data))
    assert database
    try:
        assert decode(library, library.dc_messages(database, chat)) == messages
        reopened = decode(library, library.dc_run_message_with_knowledge(
            database, chat, config, None, C.byref(hooks), b"", None, None, None, None))
        assert reopened["status"] == result["status"] and not reopened.get("retryRun"), reopened
        assert decode(library, library.dc_messages(database, chat)) == messages
        assert peer.posts == posts
    finally:
        library.dc_close(database)

    with closing(sqlite3.connect(f"{data.as_uri()}/conversations.sqlite?mode=ro", uri=True)) as db:
        receipt, = db.execute("SELECT name,stage,outcome,grant_id,result FROM tool_records").fetchall()
        assert receipt[:4] == ("read_file", "committed", "completed", None)
        stored_text = json.loads(receipt[4])
        assert stored_text["text"] == READ and stored_text["offset"] == 0 and not stored_text["truncated"]
        (status,), = db.execute("SELECT status FROM run_records").fetchall()
        assert status == result["status"], (status, result)

    current = note.stat()
    assert (current.st_ino, current.st_mtime_ns, note.read_bytes()) == (
        previous.st_ino, previous.st_mtime_ns, READ.encode())
    assert list(workspace.iterdir()) == [note]
    assert all(PRIVATE.encode() not in fragment for event in events for fragment in event)
    assert not any(name == b"delta" or name.endswith(b".delta") for name, _ in events)
    read_metrics, error_metrics = [json.loads(value) for name, value in events if name == b"model.metrics"]
    assert read_metrics["response_bytes_known"] and read_metrics["response_bytes"] > 0
    assert not error_metrics["response_bytes_known"] and error_metrics["response_bytes"] == 0
    assert PRIVATE not in json.dumps([result, reopened, messages]), result
    assert [role for case, role in posts if case == label] == ["user", "tool"], posts
    matched = (result["status"], result["text"]) == (expected_status, expected_text)
    print(f"{label}: status={result['status']}, text={result['text']!r}; "
          f"cold receipt/no replay passed, error metrics unknown; "
          f"classification {'PASS' if matched else 'FAIL'}", flush=True)
    return matched


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("--retry-always", action="store_true",
                        help="also verify a recognized error stops an always-retry route")
    args = parser.parse_args()
    assert args.stage.is_dir() and not list(args.stage.iterdir())
    library = open_library(args.library.resolve(strict=True))
    typed = provider_error(CONTEXT_CODE)
    message_only = wire({"error": {"type": "invalid_request_error",
                                   "message": "Your request exceeded model token limit: 262144 (requested: 266225)"}})
    exceeds_only = wire({"error": {"type": "invalid_request_error",
                                   "message": "Input length exceeds the context length"}})
    string_error = wire({"error": "context-window-overflowed"})
    cases = [
        ("typed-context", 400, typed, True, "budget", FIXED_TEXT),
        ("typed-context-403", 403, typed, True, "budget", FIXED_TEXT),
        ("message-context-403", 403, message_only, True, "budget", FIXED_TEXT),
        ("exceeds-context-413", 413, exceeds_only, True, "budget", FIXED_TEXT),
        ("string-context-403", 403, string_error, True, "budget", FIXED_TEXT),
        ("unknown-code", 400, provider_error("invalid_model", f"{PRIVATE} {CONTEXT_CODE}"), True, "failed", GENERIC_TEXT),
        ("unknown-403", 403, provider_error("invalid_model", f"{PRIVATE} {CONTEXT_CODE}"), True, "failed", GENERIC_403),
        ("malformed-json", 400, typed[:-3], True, "failed", GENERIC_TEXT),
        ("oversized-json", 400, provider_error(CONTEXT_CODE, PRIVATE * 8192), True, "failed", GENERIC_TEXT),
        ("partial-transfer", 400, typed, False, "failed", GENERIC_TEXT),
        ("partial-transfer-403", 403, typed, False, "failed", "model connection or TLS transfer failed"),
    ]
    if args.retry_always:
        cases.append(("typed-context-retry-always", 400, typed, True, "budget", FIXED_TEXT))
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Provider) as peer:
        peer.posts = []
        peer.errors = {name: (http_status, body, complete) for name, http_status, body, complete, _, _ in cases}
        worker = threading.Thread(target=peer.serve_forever)
        worker.start()
        try:
            results = [check_case(library, args.stage, peer, name, status, text)
                       for name, _, _, _, status, text in cases]
            print(f"{sum(results)}/{len(cases)} classifications matched, {len(peer.posts)} total loopback POSTs")
            return 0 if all(results) else 1
        finally:
            peer.shutdown()
            worker.join()


if __name__ == "__main__":
    raise SystemExit(main())
