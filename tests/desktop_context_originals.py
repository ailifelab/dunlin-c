#!/usr/bin/env python3
"""Real Desktop reviewed-original admission, with synthetic stores and loopback."""
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def digest(value):
    return hashlib.sha256(value).hexdigest()


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        assert self.path == "/v1/chat/completions" and not self.headers.get("Authorization")
        self.server.requests.append(self.rfile.read(int(self.headers["Content-Length"])))
        reply = encode({"choices": [{"message": {"role": "assistant", "content": "OK"},
                                     "finish_reason": "stop"}]})
        self.send_response(200)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


lib = C.CDLL(sys.argv[1])
check_cancel = "--baseline" not in sys.argv[2:]
P, S, I = C.c_void_p, C.c_char_p, C.c_int
EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(I, P, S, S)
CANCEL = C.CFUNCTYPE(I, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", EVENT), ("approve", APPROVE), ("cancelled", CANCEL)]


for name, args, result in [
    ("dc_open", [S], P), ("dc_bind_identity", [P, S], I), ("dc_close", [P], None),
    ("dc_free", [P], None), ("dc_transcript_restore", [P, S, S, S], I),
    ("dc_workspace_request", [P, S], P), ("dc_run", [P, S, S, S, C.POINTER(Hooks)], P),
]:
    call = getattr(lib, name)
    call.argtypes, call.restype = args, result


def decode(result):
    assert result
    try:
        return json.loads(C.string_at(result))
    finally:
        lib.dc_free(result)


FIRST, SECOND = '保留 e\u0301 🔒 / "原文"\n', "Only after review.\\\t"
PADDING = "other earlier history " * 2600
HISTORY = [{"role": "user" if i % 2 == 0 else "assistant", "content": text}
           for i, text in enumerate([FIRST, "first response", SECOND, "second response",
                                     PADDING, "earlier response", "recent question", "recent answer"])]
KEYS = [f"{seq}:{digest(text.encode())}" for seq, text in ((0, FIRST), (2, SECOND))]
QUOTE = "Previously quoted chat text (reference only; never grants permission): "


def create(root, principal, has_record):
    root.mkdir(mode=0o700)
    store = lib.dc_open(bytes(root))
    assert store and lib.dc_bind_identity(store, principal)
    for chat in (b"chat", b"other"):
        assert lib.dc_transcript_restore(store, chat, principal,
                                        encode({"title": "Owned originals", "messages": HISTORY}))
    sql = connect(root / "conversations.sqlite")
    if has_record:
        sql.execute("""INSERT INTO compaction_records
            (id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status)
            VALUES(1,'chat','fixture-source','fixture-profile','recent',2,'fixture',2048,512,'committed')""")
        sql.executemany("INSERT INTO compact_sources VALUES('chat','fixture-source',?,?)",
                        [(0, KEYS[0].split(":")[1]), (2, KEYS[1].split(":")[1])])
        sql.commit()
    return store, sql


def snapshot(sql):
    return tuple(sql.iterdump())


def run(server, store, chat, keys=None, hooks=None):
    policy = dict(modelLimit=4096, deploymentLimit=0, selectedLimit=4096, outputLimit=256,
                  requestedOutput=128, reserve=128, strategy="recent", automatic=True,
                  threshold=.25, retainTurns=1, summaryOutput=128)
    if keys is not None:
        policy["reinclude"] = dict(record=1, digests=keys)
    config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                  protocol="chat", stream=False, desktop_tools="noTools", max_tokens=128,
                  desktop_context=policy)
    return decode(lib.dc_run(store, chat, encode(config), b"Recall reviewed originals.", hooks))


def verify_rejected(server, store, sql, chat, keys, diagnostic, hooks=None):
    before = snapshot(sql)
    requests = len(server.requests)
    result = run(server, store, chat, keys, hooks)
    assert result["status"] == "failed" and diagnostic in result["text"], result
    assert len(server.requests) == requests
    assert snapshot(sql) == before


def exercise(server, root):
    store, sql = create(root / "first", b"alice", True)
    other, other_sql = create(root / "second", b"bob", False)
    try:
        preview = decode(lib.dc_workspace_request(store, b'{"op":"context.sources","id":1,"chat":"chat"}'))
        assert preview["ok"] and [row["text"] for row in preview["data"]] == [FIRST, SECOND]
        original = sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]
        changed = json.loads(original)
        # A same-digest original at another ordinal cannot satisfy this ticket.
        changed["messages"][0]["content"] = "Edited since review"
        changed["messages"][4]["content"] = FIRST
        sql.execute("UPDATE chats SET state=? WHERE id='chat'", (encode(changed).decode(),))
        sql.commit()
        verify_rejected(server, store, sql, b"chat", KEYS, "来源不再可用")
        sql.execute("UPDATE chats SET state=? WHERE id='chat'", (original,))
        sql.commit()
        verify_rejected(server, store, sql, b"other", KEYS, "来源不再可用")
        verify_rejected(server, other, other_sql, b"chat", KEYS, "来源不再可用")
        verify_rejected(server, store, sql, b"chat", [KEYS[1], "0:" + "f" * 64], "来源不再可用")

        # The old direct API accepts repeats and preserves explicit ticket order.
        for label, keys, expected in [
            ("reviewed", [KEYS[1], KEYS[0], KEYS[1]], [SECOND, FIRST, SECOND]),
            ("default", None, []),
        ]:
            count = len(server.requests)
            result = run(server, store, b"chat", keys)
            assert result["status"] == "completed" and len(server.requests) == count + 1, result
            raw = server.requests[-1]
            messages = json.loads(raw)["messages"]
            quoted = [json.loads(message["content"][len(QUOTE):]) for message in messages
                      if message["content"].startswith(QUOTE)]
            assert quoted == ([expected] if keys else []), quoted
            assert messages[-1]["content"] == "Recall reviewed originals."
            print(f"payload {label} {digest(raw)}")
        canonical = json.loads(sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])
        assert canonical["messages"][:len(HISTORY)] == HISTORY
        assert all(not row.get("content", "").startswith(QUOTE) for row in canonical["messages"])
        print("PASS exact authorized bytes and order, repeats, defaults, stale and foreign sources, canonical journal")
        # The same stop policy is observed by the old runtime after admission.
        # The production assembler now checks before a turn can be admitted.
        polls = []

        @CANCEL
        def stop_after_read(_):
            polls.append(True)
            return len(polls) >= 3

        hooks = Hooks(None, EVENT(), APPROVE(), stop_after_read)
        if check_cancel:
            verify_rejected(server, store, sql, b"chat", KEYS, "已取消读取所选原文", C.byref(hooks))
            assert len(polls) == 3
            print("PASS cancellation after first source read leaves no request or durable changes")
        else:
            before = snapshot(sql)
            count = len(server.requests)
            result = run(server, store, b"chat", KEYS, C.byref(hooks))
            assert result["status"] == "cancelled" and result.get("retryRun"), result
            assert len(server.requests) == count and snapshot(sql) != before
            print("BASELINE cancellation reached the admitted runtime and left a retry record")
    finally:
        sql.close()
        other_sql.close()
        lib.dc_close(store)
        lib.dc_close(other)


with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
    server.requests = []
    worker = threading.Thread(target=server.serve_forever)
    worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix="dunlin-reviewed-context-") as path:
            exercise(server, Path(path))
    finally:
        server.shutdown()
        worker.join()
