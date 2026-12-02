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


lib = C.CDLL(sys.argv[1], mode=C.RTLD_GLOBAL)
projector = C.CDLL(sys.argv[2]).fixture_project_sources
P, S, I = C.c_void_p, C.c_char_p, C.c_int
projector.argtypes = [P, S, S]
projector.restype = I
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

            def run(identity, keys=None, model_limit=8192, record=1):
                policy = dict(modelLimit=model_limit, deploymentLimit=0, selectedLimit=model_limit,
                              outputLimit=256, requestedOutput=128, reserve=128,
                              strategy="recent", automatic=True, threshold=.25, retainTurns=2,
                              summaryOutput=128)
                if keys is not None:
                    policy["reinclude"] = dict(record=record, digests=keys)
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

            fresh = sql.execute(
                "SELECT id,source_count,source_hash FROM compaction_records "
                "WHERE id<>1 AND status='committed' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            assert fresh and fresh[1] > 0, fresh
            fresh_sources = preview(b"alice", fresh[0])
            rows = fresh_sources.get("data", [])
            print(f"fresh committed record={fresh[:2]}, source sequences={[m['seq'] for m in rows]}", flush=True)
            assert fresh_sources["ok"] and rows, fresh_sources
            assert all(m["seq"] > 5 for m in rows), "evicted identical padding must not steal a source position"
            note = next(m for m in rows if m["seq"] == 14)
            assert note["text"] == history[14]["content"]
            assert [(m["seq"], m["digest"]) for m in rows] == sql.execute(
                "SELECT seq,digest FROM compact_sources WHERE chat='chat' AND source_hash=? ORDER BY seq",
                (fresh[2],),
            ).fetchall()
            for row in rows:
                assert row["text"] == current["messages"][row["seq"]]["content"]
                assert row["digest"] == digest(row["text"])
            print("PASS fresh normal-entry compaction registers exact canonical source rows in a 5 MiB history")
            before = len(server.requests)
            reinclude = run(b"alice", ["14:" + note["digest"]], record=fresh[0])
            assert reinclude["status"] == "completed" and len(server.requests) == before + 1, reinclude
            quotes = [m["content"] for m in server.requests[-1]["messages"]
                      if m.get("content", "").startswith("Previously quoted chat text")]
            assert len(quotes) == 1 and json.loads(quotes[0].split(": ", 1)[1]) == [note["text"]], quotes
            print("PASS newly registered source can be selected again and reaches the next loopback request")


            # Avoid the prior compaction cache and exceed the scan ceiling.
            over_scan = json.loads(state)
            over_scan["fixture_padding"] = "x" * (4 * 1024**2)
            over_scan["messages"][14]["content"] += " [uncached new source]"
            set_state(wire(over_scan).decode())
            last_record = sql.execute("SELECT MAX(id) FROM compaction_records").fetchone()[0]
            before = len(server.requests)
            refused = run(b"alice")
            assert refused["status"] == "budget" and len(server.requests) == before, refused
            attempts = sql.execute(
                "SELECT status,error FROM compaction_records WHERE id>? ORDER BY id", (last_record,)
            ).fetchall()
            assert attempts == [("failed", "原文读取超出预算，未应用整理结果。")], attempts
            print("PASS oversized fresh compaction reports source scan exhaustion and never commits a source-less record")

            def latest_projection(view):
                last = sql.execute("SELECT MAX(id) FROM compaction_records").fetchone()[0]
                outcome = projector(stores[b"alice"], b"chat", wire(view))
                records = sql.execute(
                    "SELECT id,status,error,source_hash FROM compaction_records WHERE id>? ORDER BY id", (last,)
                ).fetchall()
                return outcome, records

            def manifest_rows(record):
                return sql.execute("SELECT count(*) FROM compact_sources WHERE chat='chat' AND source_hash=?",
                                   (record[3],)).fetchone()[0]

            def check_unproven_suffix(label, view):
                outcome, records = latest_projection(view)
                print(f"{label}: outcome={outcome}, record={[r[1:3] for r in records]}", flush=True)
                assert outcome == 1 and len(records) == 1 and records[0][1:3] == (
                    "failed", "无法保存原文来源。"
                ), (outcome, records)
                assert manifest_rows(records[0]) == 0

            set_state(state)
            view = json.loads(state)["messages"][-6:]
            view[-1]["content"] += " [changed after projection]"
            check_unproven_suffix("mismatched suffix", view)
            incomplete = json.loads(state)
            incomplete["messages"] = incomplete["messages"][-2:]
            incomplete["fixture_padding"] = "s" * (5 * 1024**2)
            set_state(wire(incomplete).decode())
            check_unproven_suffix("missing suffix rows", view)
            print("PASS unproven suffix rejects the entire manifest and keeps the fitting original request")

            mixed = json.loads(state)
            mixed["messages"][-5:-5] = [
                dict(role="assistant", tool_calls=[dict(id="settled", type="function",
                     function=dict(name="fixture", arguments="{}"))]),
                dict(role="tool", tool_call_id="settled", content="settled result"),
            ]
            # Use a genuinely paired tool result with no absolute source markers.
            del mixed["messages"][-5]
            assert 4 * 1024**2 < len(wire(mixed)) < 8 * 1024**2
            set_state(wire(mixed).decode())
            outcome, records = latest_projection(mixed["messages"][-7:])
            print(f"untagged mixed projection: outcome={outcome}, records={records}", flush=True)
            assert outcome == 2 and len(records) == 1 and records[0][1] == "committed", (outcome, records)
            assert manifest_rows(records[0]) == 0
            assert preview(b"alice", records[0][0]) == {"ok": True, "data": []}
            print("PASS untagged mixed projection may compact, with no inferred source links")


        finally:
            if "sql" in locals():
                sql.close()
            for store in stores.values():
                lib.dc_close(store)
finally:
    server.shutdown()
    server.server_close()
    thread.join()
