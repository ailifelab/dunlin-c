#!/usr/bin/env python3
"""Read existing compaction provenance and check the actual loopback request."""
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect


def wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


lib = C.CDLL(sys.argv[1])
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in [
    ("dc_open", [S], P), ("dc_bind_identity", [P, S], I),
    ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_transcript_restore", [P, S, S, S], I),
    ("dc_workspace_request", [P, S], P), ("dc_run", [P, S, S, S, P], P),
]:
    call = getattr(lib, name)
    call.argtypes = args
    call.restype = result


def decode(result):
    assert result
    try:
        return json.loads(C.string_at(result))
    finally:
        lib.dc_free(result)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        assert not self.headers.get("Authorization")
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        content = wire({"choices": [{"index": 0, "message": {"role": "assistant", "content": "OK"},
                                    "finish_reason": "stop"}]})
        self.send_response(200)
        self.send_header("Content-Length", str(len(content)))
        self.end_headers()
        self.wfile.write(content)


def transcript(texts):
    return [dict(role="assistant" if n % 2 else "user", content=text) for n, text in enumerate(texts)]


source = "保留这句原文。DO NOT DELETE → Dev12."
second = "Only after approval."
padding = "z" * 524288
# Closed turns with large earlier messages exercise the existing Compact request
# cap. Later smaller turns make desktop compaction exercise quote insertion.
history = transcript([source, "source reply", second, "second reply"] + [padding] * 10
                     + ["older " + "notes " * 150, "note reply",
                        "middle " + "notes " * 150, "middle reply",
                        "recent question", "recent answer"])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
server.requests = []
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory(prefix="dunlin-source-") as folder:
        root = Path(folder)
        stores = {}
        try:
            for identity in (b"alice", b"bob"):
                path = root / identity.decode()
                path.mkdir(mode=0o700)
                store = lib.dc_open(bytes(path))
                assert store
                stores[identity] = store
                assert lib.dc_bind_identity(store, identity)
                assert lib.dc_transcript_restore(store, b"chat", identity,
                                                 wire(dict(title="Owned source fixture", messages=history)))

            # Seed previously committed records without running an unrelated
            # strategy or requiring a model to create the historical state.
            database = root / "alice" / "conversations.sqlite"
            sql = connect(database)
            state = sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]
            assert 5 * 1024**2 < len(state.encode()) < 6 * 1024**2
            sql.execute("""INSERT INTO compaction_records
                        (id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status)
                        VALUES(1,'chat','fixture-source','fixture-profile','recent',2,'fixture',2048,512,'committed')""")
            sql.executemany("INSERT INTO compact_sources VALUES('chat','fixture-source',?,?)",
                            [(0, digest(source)), (2, digest(second))])
            sql.commit()

            def preview(identity, record=1):
                return decode(lib.dc_workspace_request(stores[identity],
                              wire(dict(op="context.sources", chat="chat", id=record))))

            def run(identity, keys, model_limit=8192):
                policy = dict(modelLimit=model_limit, deploymentLimit=0, selectedLimit=model_limit,
                              outputLimit=256, requestedOutput=128, reserve=128,
                              strategy="recent", automatic=True, threshold=.25, retainTurns=2,
                              summaryOutput=128, reinclude=dict(record=1, digests=keys))
                config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                              protocol="chat", stream=False, desktop_tools="noTools",
                              max_tokens=128, desktop_context=policy)
                return decode(lib.dc_run(stores[identity], b"chat", wire(config), b"Recall the source.", None))

            def set_state(value):
                sql.execute("UPDATE chats SET state=? WHERE id='chat'", (value,))
                sql.commit()

            reply = preview(b"alice")
            print(f"state bytes={len(state.encode())}, initial sources reply={reply!r}", flush=True)
            assert reply == {"ok": True, "data": [
                dict(seq=0, digest=digest(source), text=source),
                dict(seq=2, digest=digest(second), text=second)]}, reply
            assert preview(b"bob") == {"ok": True, "data": []}
            assert preview(b"alice", 99) == {"ok": True, "data": []}
            key = "0:" + digest(source)
            other_key = "2:" + digest(second)
            probe = json.loads(state)
            probe["messages"][2]["content"] = "The previewed text was edited."
            set_state(wire(probe).decode())
            assert preview(b"alice")["data"] == [reply["data"][0]]
            before = len(server.requests)
            for identity, keys in [(b"alice", [key, other_key]), (b"alice", ["0:" + "0" * 64]),
                                   (b"bob", [key])]:
                refused = run(identity, keys)
                assert refused["status"] == "failed" and "来源不再可用" in refused["text"], refused
            assert len(server.requests) == before
            assert sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0] == wire(probe).decode()
            sql.execute("UPDATE compact_sources SET digest=? WHERE seq=0", ("f" * 64,))
            sql.commit()
            assert preview(b"alice") == {"ok": True, "data": []}
            refused = run(b"alice", [key])
            assert refused["status"] == "failed" and "来源不再可用" in refused["text"], refused
            assert len(server.requests) == before
            sql.execute("UPDATE compact_sources SET digest=? WHERE seq=0", (digest(source),))
            sql.commit()
            print("PASS stale row omitted, changed provenance and forged digest refused before dispatch, foreign store denied")

            # A scan limit is not a stale ticket. Keep payload valid JSON so
            # the boundary is exercised independently of parse errors.
            probe["fixture_padding"] = "x" * (4 * 1024**2)
            set_state(wire(probe).decode())
            too_large = preview(b"alice")
            assert too_large == {"ok": False, "error": "context_source_budget"}, too_large
            refused = run(b"alice", [key])
            assert refused["status"] == "failed" and "原文读取超出预算" in refused["text"], refused
            assert len(server.requests) == before
            set_state(state)
            print("PASS scan exhaustion reports a source budget error before dispatch")

            # Large rows needed only for this storage test are above the normal
            # request budget. Use the same state to verify the run cap first.
            strict = run(b"alice", [key], model_limit=512)
            assert strict["status"] != "completed" and len(server.requests) == before, strict
            set_state(state)
            print(f"PASS original model budget blocks request: {strict['status']}")

            # A valid checkpoint can still have more source text than the
            # source response envelope. A lookup for one valid key must not
            # load unrelated rows or inherit the preview's aggregate error.
            sql.executemany("INSERT INTO compact_sources VALUES('chat','fixture-source',?,?)",
                            [(seq, digest(padding)) for seq in range(4, 14)])
            sql.commit()
            assert preview(b"alice") == {"ok": False, "error": "context_source_budget"}
            too_many = run(b"alice", ["4:" + digest(padding)] * 9)
            assert too_many["status"] == "failed" and "原文读取超出预算" in too_many["text"], too_many
            assert len(server.requests) == before
            print("PASS preview and selected quotation envelopes bounded independently of scan; small selection still eligible")

            # Normal submission preserves full history in the store. Choose a
            # bounded final set of recent turns so the built-in projection fits.
            result = run(b"alice", [key])
            assert result["status"] == "completed", result
            assert len(server.requests) == before + 1, len(server.requests)
            quoted = [m["content"] for m in server.requests[-1]["messages"]
                      if m.get("content", "").startswith("Previously quoted chat text")]
            assert len(quoted) == 1 and json.loads(quoted[0].split(": ", 1)[1]) == [source], quoted
            assert len(wire(server.requests[-1])) < 4194304
            assert all(padding not in m.get("content", "") for m in server.requests[-1]["messages"])
            assert server.requests[-1]["messages"][-1]["content"] == "Recall the source."
            current = json.loads(sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])
            assert [m["content"] for m in current["messages"][:len(history)]] == [m["content"] for m in history]
            print("PASS exact UTF-8 reference reaches loopback model; canonical 5 MiB history preserved")
        finally:
            if "sql" in locals():
                sql.close()
            for store in stores.values():
                lib.dc_close(store)
finally:
    server.shutdown()
    server.server_close()
    thread.join()
