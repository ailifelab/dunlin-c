"""Exercise binary attachments through the real Desktop agent and a loopback model."""
import base64
import ctypes as C
import http.server
import json
from pathlib import Path
import tempfile
import threading
import sys

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_workspace_request", [P, S], P),
    ("dc_attachment_stage", [P, S, S, S, S, C.c_int, P, C.c_size_t], P),
    ("dc_run_message_with_secret", [P, S, S, S, P, S, S, C.POINTER(C.c_int)], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

TOOL = "read_chat_attachment"
RAW = bytes(range(251)) * 80 + b"\0\xff"
requests = []
proposed = None


def owned(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        sdk.dc_free(pointer)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(body)
        last = body["messages"][-1]
        answer = dict(role="assistant", content="fixture completion")
        finish = "stop"
        if last["role"] == "user" and last["content"] == "Request an attachment page":
            answer = dict(role="assistant", content=None, tool_calls=[
                dict(id="attachment-page", type="function",
                     function=dict(name=TOOL, arguments=json.dumps(proposed)))])
            finish = "tool_calls"
        data = json.dumps(dict(choices=[dict(index=0, message=answer, finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with tempfile.TemporaryDirectory(prefix="dunlin-attachment-handle-") as temp, \
        http.server.HTTPServer(("127.0.0.1", 0), Model) as server:
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    root = Path(temp)
    private = root / "state"
    work = root / "work"
    private.mkdir(mode=0o700)
    work.mkdir()
    db = sdk.dc_open(str(private).encode())
    assert db
    config = dict(base_url="http://127.0.0.1:{}/v1".format(server.server_port), model="fixture",
                  protocol="chat", stream=False, desktop_tools="readOnly")

    def stage(chat, raw, format):
        draft = owned(sdk.dc_attachment_stage(db, chat, None, b"source.bin", b"file",
                                             format, raw, len(raw)))
        assert draft["ok"], draft
        return draft["data"]["id"]

    def run(chat, prompt, ident=None, **overrides):
        committed = C.c_int()
        return owned(sdk.dc_run_message_with_secret(
            db, chat, json.dumps(dict(config, **overrides)).encode(), prompt.encode(), None,
            b"", ident.encode() if ident else None, C.byref(committed)))

    def page(ident, offset, length, chat=b"owner", **overrides):
        global proposed
        proposed = dict(handle=ident, offset=offset, max_bytes=length)
        before = len(requests)
        result = run(chat, "Request an attachment page", **overrides)
        responses = requests[before:]
        rows = [m["content"] for request in responses[1:] for m in request["messages"][-1:]
                if m.get("tool_call_id") == "attachment-page"]
        return result, rows

    try:
        for name in (b"owner", b"other", b"blocked", b"queue"):
            assert sdk.dc_add_chat(db, name, name, str(work).encode())
        ident = stage(b"owner", RAW, 3)
        assert run(b"owner", "Keep this local", ident)["status"] == "completed"
        first = requests[-1]
        assert TOOL in [tool["function"]["name"] for tool in first.get("tools", [])], "native schema omitted the file read tool"
        assert '"handle":' in first["messages"][-1]["content"]
        assert base64.b64encode(RAW).decode() not in json.dumps(first)
        foreign = stage(b"other", b"\0other\xff", 3)
        assert run(b"other", "Other chat only", foreign)["status"] == "completed"
        text = stage(b"owner", b"ordinary text", 2)
        assert run(b"owner", "Additional text", text)["status"] == "completed"
        sdk.dc_close(db)
        db = sdk.dc_open(str(private).encode())
        assert db
        got = bytearray()
        cursor = 0
        while cursor < len(RAW):
            result, rows = page(ident, cursor, len(RAW))
            assert result["status"] == "completed" and len(rows) == 1, (result, rows)
            payload = json.loads(rows[0])
            data = base64.b64decode(payload["base64"], validate=True)
            assert payload["offset"] == cursor and payload["nextOffset"] == cursor + len(data)
            assert data and payload["eof"] == (payload["nextOffset"] == len(RAW))
            got.extend(data)
            cursor = payload["nextOffset"]
        assert bytes(got) == RAW
        _, rows = page(ident, len(RAW), 8)
        assert json.loads(rows[0]) == dict(offset=len(RAW), nextOffset=len(RAW),
            size=len(RAW), eof=True, base64="")
        for invalid, offset, diagnostic in (
            (foreign, 0, "unavailable in this chat"), (text, 0, "unavailable in this chat"),
            (ident, len(RAW) + 1, "beyond end of file"), ("../file", 0, "bounded byte range"),
        ):
            result, rows = page(invalid, offset, 8)
            assert rows and diagnostic in rows[-1] and '"base64"' not in rows[-1], (result, rows)
        dont_read = stage(b"blocked", RAW, 3)
        assert run(b"blocked", "Tools disabled", dont_read, desktop_tools="noTools")["status"] == "completed"
        last = requests[-1]
        assert TOOL not in [tool["function"]["name"] for tool in last.get("tools", [])]
        assert '"handle":' not in last["messages"][-1]["content"]
        result, rows = page(dont_read, 0, 8, b"blocked", desktop_tools="noTools")
        assert all('"base64"' not in row for row in rows), (result, rows)
        local = work / "queued.bin"
        local.write_bytes(b"\0queued\xff")

        def workspace(op, **arguments):
            return owned(sdk.dc_workspace_request(db, json.dumps(dict(op=op, chat="queue", **arguments)).encode()))

        queued = workspace("attachments.queueFile", path=str(local), format="file")
        assert queued["ok"], queued
        pending = workspace("attachments.pendingList")
        assert pending["ok"], pending
        assert run(b"queue", "Queued file", desktop_attachment_queue=pending["data"]["revision"])["status"] == "completed"
        local.unlink()
        assert TOOL in [tool["function"]["name"] for tool in requests[-1]["tools"]]
        _, rows = page(queued["data"]["id"], 0, 10, b"queue")
        assert base64.b64decode(json.loads(rows[0])["base64"], validate=True) == b"\0queued\xff"
        print("PASS attachment read-only schema, exact bounded byte pages after reopen, cross-chat and nonbinary rejection, and noTools denial")
    finally:
        if db:
            sdk.dc_close(db)
        server.shutdown()
        worker.join()
