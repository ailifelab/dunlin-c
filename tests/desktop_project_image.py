"""Read project PNGs through the C Agent and inspect the actual Chat request."""
import base64
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import socketserver
import struct
import sys
import tempfile
import threading
import zlib

from desktop_fixture_sqlite import connect as fixture_connection, isolated_sqlite as sqlite3


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(b"\0\x17\x2a\x63\xff")) + chunk(b"IEND", b""))
sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_run", [P, S, S, S, P], P),
    ("dc_delete_chat", [P, S], C.c_int),
    ("dc_messages", [P, S], P), ("dc_read_view", [S, S], P),
]:
    f = getattr(sdk, name)
    f.argtypes, f.restype = args, result
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancel)]


requests = []
reviews = []
errors = []
cancel_read = False
after_start = False


@Event
def event(_, name, _value):
    global after_start
    if name == b"tool.start":
        after_start = True


@Approve
def approve(_, name, _args):
    reviews.append(name)
    return 0


@Cancel
def cancelled(_):
    return int(cancel_read and after_start)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            q = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append(q)
            last = q["messages"][-1]
            prompt = last.get("content")
            calls = []
            if last["role"] == "user" and isinstance(prompt, str) and prompt.startswith(("IMAGE ", "MIXED ")):
                kind, path = prompt.split(" ", 1)
                planned = [("read_image", {"file_path": path}), ("read", {"file_path": "note.txt"})]
                if kind == "MIXED":
                    planned.reverse()
                for index, (name, args) in enumerate(planned):
                    calls.append(dict(type="function", id=f"probe-{index}",
                                      function=dict(name=name, arguments=json.dumps(args))))
            message = dict(role="assistant", content="Observed." if not calls else None)
            if calls:
                message["tool_calls"] = calls
            raw = json.dumps(dict(choices=[dict(index=0, message=message,
                                                finish_reason="tool_calls" if calls else "stop")])).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except Exception as error:
            errors.append(repr(error))
            self.send_error(500)

class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def pixels(request):
    return [base64.b64decode(part["image_url"]["url"].split(",", 1)[1])
            for m in request["messages"] if isinstance(m.get("content"), list)
            for part in m["content"] if part.get("type") == "image_url"]


with tempfile.TemporaryDirectory(prefix="dunlin-project-image-") as temp, \
        ThreadedHTTPServer(("127.0.0.1", 0), Model) as model:
    thread = threading.Thread(target=model.serve_forever, daemon=True)
    thread.start()
    root = Path(temp)
    state, workspace = root / "state", root / "project"
    state.mkdir(mode=0o700)
    workspace.mkdir()
    (workspace / "photo").write_bytes(png)
    (workspace / "note.txt").write_text("paired result")
    (workspace / "bad.png").write_bytes(png[:-2])
    (workspace / "alias.png").symlink_to(workspace / "photo")
    os.link(workspace / "photo", workspace / "hard.png")
    db = sdk.dc_open(os.fsencode(state))
    assert db
    hooks = Hooks(None, event, approve, cancelled)
    config = dict(base_url=f"http://127.0.0.1:{model.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="readOnly",
                  desktop_input_modalities=["text", "image"])

    def chat(name):
        assert sdk.dc_add_chat(db, name, name, os.fsencode(workspace))

    def value(pointer):
        assert pointer
        try:
            return json.loads(C.string_at(pointer))
        finally:
            sdk.dc_free(pointer)

    def run(name, prompt, **settings):
        return value(sdk.dc_run(db, name, json.dumps(dict(config, **settings)).encode(),
                                prompt.encode(), C.byref(hooks)))

    def read_view(**request):
        return value(sdk.dc_read_view(os.fsencode(state), json.dumps(request).encode()))

    try:
        chat(b"unsafe")
        result = run(b"unsafe", "IMAGE hard.png")
        assert result["status"] == "completed" and not pixels(requests[-1]), result
        (workspace / "hard.png").unlink()
        for path in ("alias.png", "bad.png"):
            result = run(b"unsafe", f"IMAGE {path}")
            assert result["status"] == "completed" and not pixels(requests[-1]), result
        chat(b"vision")
        result = run(b"vision", "MIXED photo")
        assert result["status"] == "completed" and not errors, (result, errors)
        assert pixels(requests[-1]) == [png]
        messages = requests[-1]["messages"]
        first, second, carrier = messages[-3:]
        assert [m["role"] for m in (first, second, carrier)] == ["tool", "tool", "user"], messages
        assert first["tool_call_id"] == "probe-0" and second["tool_call_id"] == "probe-1"
        image = json.loads(second["content"])["image"]
        assert (image["width"], image["height"], image["sha256"]) == (1, 1, hashlib.sha256(png).hexdigest())
        metadata = next(m["attachment"] for m in value(sdk.dc_messages(db, b"vision")) if m.get("attachment"))
        read = dict(op="attachments.read", sequence=metadata["sequence"], canonicalHash=metadata["canonicalHash"])
        stored = read_view(chat="vision", **read)
        assert stored["ok"] and base64.b64decode(stored["data"]["dataURL"].split(",")[1]) == png
        assert not read_view(chat="unsafe", **read)["ok"]
        with sqlite3.connect(state / "conversations.sqlite") as sql:
            canonical = sql.execute("SELECT state FROM chats WHERE id='vision'").fetchone()[0]
            assert "data:image" not in canonical and "_dunlin_source_seq" not in canonical
            assert sql.execute("SELECT owner,id FROM attachment_messages").fetchall() == [("vision", image["id"])]
        # Restore separate post contexts using the same durable tool field
        # that the real Compact post callback writes in agent_contracts.
        fragments = [dict(type="text", text="text from first call"), dict(type="text", text="下一段")]
        sql = fixture_connection(state / "conversations.sqlite")
        try:
            sql.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
            checkpoint = json.loads(sql.execute("SELECT state FROM chats WHERE id='vision'").fetchone()[0])
            pairs = {row.get("tool_call_id"): row for row in checkpoint["messages"] if row["role"] == "tool"}
            pairs["probe-0"]["_dunlin_tool_contexts"] = [fragments]
            sql.execute("UPDATE chats SET state=? WHERE id='vision'", (json.dumps(checkpoint),))
            sql.commit()
        finally:
            sql.close()
        (workspace / "photo").unlink()
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(state))
        assert db
        assert run(b"vision", "Refer to the previous output")["status"] == "completed"
        assert pixels(requests[-1]) == [png]
        replay = requests[-1]["messages"]
        pair_start = next(i for i, m in enumerate(replay) if m.get("tool_call_id") == "probe-0")
        assert replay[pair_start:pair_start + 2] == [first, second]
        post_text, post_image = replay[pair_start + 2:pair_start + 4]
        assert post_text["content"][1:] == fragments
        assert json.loads(post_text["content"][0]["text"])["toolCall"] == "probe-0"
        assert post_image["role"] == "user" and pixels({"messages": [post_image]}) == [png]
        assert not any("_dunlin_tool_context" in m for m in replay)
        if "--trace" in sys.argv[2:]:
            print(json.dumps({"id": "ordered-text-and-image", "accepted": True, "request": [
                *(f"tool:{m['tool_call_id']}" for m in replay[pair_start:pair_start + 2]),
                "|".join(part["type"] for part in post_text["content"][1:]),
                next("image" for part in post_image["content"] if part["type"] == "image_url"),
            ]}, separators=(",", ":")))
        assert run(b"vision", "Text route", desktop_input_modalities=["text"])["status"] == "completed"
        assert not pixels(requests[-1])
        assert "original pixels are omitted" in json.dumps(requests[-1])
        assert any(isinstance(m.get("content"), list) and m["content"][1:] == fragments
                   for m in requests[-1]["messages"])
        assert "read_image" not in [t["function"]["name"] for t in requests[-1].get("tools", [])]
        assert run(b"vision", "Tools disabled", desktop_tools="noTools")["status"] == "completed"
        assert "read_image" not in [t["function"]["name"] for t in requests[-1].get("tools", [])]
        (workspace / "photo").write_bytes(png)
        chat(b"cancel")
        cancel_read, after_start = True, False
        assert run(b"cancel", "IMAGE photo")["status"] == "cancelled"
        cancel_read = False
        chat(b"rollback")
        with sqlite3.connect(state / "conversations.sqlite") as sql:
            sql.execute("CREATE TRIGGER owned_fail_png BEFORE INSERT ON attachment_messages "
                        "WHEN NEW.owner='rollback' BEGIN SELECT RAISE(ABORT,'fixture'); END")
        before = len(requests)
        assert run(b"rollback", "IMAGE photo")["status"] == "failed"
        assert len(requests) == before + 1
        with sqlite3.connect(state / "conversations.sqlite") as sql:
            assert sql.execute("SELECT owner FROM attachment_messages").fetchall() == [("vision",)]
            sql.execute("UPDATE attachment_resources SET data=? WHERE sha=?", (png[:-1] + b"x", image["sha256"]))
        assert not read_view(chat="vision", **read)["ok"]
        before = len(requests)
        assert run(b"vision", "Corrupt image must not be sent")["status"] != "completed"
        assert len(requests) == before
        assert sdk.dc_delete_chat(db, b"vision")
        with sqlite3.connect(state / "conversations.sqlite") as sql:
            assert sql.execute("SELECT count(*) FROM attachment_resources").fetchone() == (0,)
        assert not reviews and not errors, (reviews, errors)
    finally:
        sdk.dc_close(db)
        model.shutdown()
        thread.join()
print("PASS read_image: scoped PNG, contiguous tool batching, Chat pixel projection, restart, text fallback, cancellation, atomic failure and cleanup")
