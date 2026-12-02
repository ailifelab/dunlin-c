#!/usr/bin/env python3
"""Normal Desktop compaction with a real, closed read-only pair and a 5 MiB history."""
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


def decode(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


pair_prompt = "read fixture"
pair_id = "read-only"
tool_call = dict(id=pair_id, type="function",
                 function=dict(name="read_file", arguments='{"path":"clip.txt"}'))


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        assert not self.headers.get("Authorization")
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        request = json.loads(raw)
        assert all("_dunlin_source_seq" not in row for row in request["messages"])
        self.server.requests.append(raw)
        last = request["messages"][-1]
        if last["role"] == "user" and last["content"] == pair_prompt:
            message = dict(role="assistant", content=None, tool_calls=[tool_call])
            finish = "tool_calls"
        else:
            message = dict(role="assistant", content="fixture response")
            finish = "stop"
        body = wire(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def request_messages(raw):
    return json.loads(raw)["messages"]


def pair(messages):
    index = next(i for i, row in enumerate(messages) if row.get("tool_call_id") == pair_id)
    assert messages[index - 1]["tool_calls"] == [tool_call]
    return messages[index - 1:index + 1]


def exercise(root, server):
    duplicate = "保留原文 — exact repeated note"
    pad = "p" * 524288
    restore = [dict(role="user" if i % 2 == 0 else "assistant", content=text)
               for i, text in enumerate([duplicate, "old reply"] + [pad] * 10 +
                                        [duplicate, "nearby " + "note " * 180])]
    stores = {}
    try:
        for identity in (b"alice", b"bob"):
            home = root / identity.decode()
            home.mkdir(mode=0o700)
            store = lib.dc_open(bytes(home))
            assert store
            stores[identity] = store
            assert lib.dc_bind_identity(store, identity)
            assert lib.dc_transcript_restore(store, b"chat", identity,
                                             wire(dict(title="Mixed provenance", messages=restore)))
        fixture = root / "alice" / "Chat Workspace" / "clip.txt"
        fixture.write_text("owned read-only fixture receipt")

        config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                      protocol="chat", stream=False, desktop_tools="readOnly", max_tokens=128,
                      enable_thinking=False, omlx_chat_template="owned-mixed-template")
        policy = dict(modelLimit=8192, deploymentLimit=0, selectedLimit=8192,
                      outputLimit=256, requestedOutput=128, reserve=128, strategy="recent",
                      automatic=True, threshold=.25, retainTurns=2, summaryOutput=128)

        def run(prompt, context=None, identity=b"alice"):
            settings = config if context is None else dict(config, desktop_context=context)
            return decode(lib.dc_run(stores[identity], b"chat", wire(settings), prompt.encode(), None))

        def completed(prompt, context=None):
            reply = run(prompt, context)
            assert reply["status"] == "completed", reply

        def preview(identity, record):
            return decode(lib.dc_workspace_request(stores[identity],
                          wire(dict(op="context.sources", chat="chat", id=record))))

        completed(pair_prompt)
        assert len(server.requests) == 2
        original_pair = pair(request_messages(server.requests[-1]))
        assert fixture.read_text() in original_pair[1]["content"]
        print("original pair request sha256=" + hashlib.sha256(server.requests[-1]).hexdigest())
        completed("recent question")
        assert pair(request_messages(server.requests[-1])) == original_pair
        database = root / "alice" / "conversations.sqlite"
        sql = connect(database)

        def checkpoint():
            return sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]

        original = json.loads(checkpoint())
        assert 5 * 1024**2 < len(checkpoint().encode()) < 6 * 1024**2
        before = len(server.requests)
        completed("Recall the source.", policy)
        assert len(server.requests) == before + 1
        compacted_request = server.requests[-1]
        print("compacted request sha256=" + hashlib.sha256(compacted_request).hexdigest())
        request = json.loads(compacted_request)
        assert request["enable_thinking"] is False
        assert request["chat_template_kwargs"] == {"chat_template": "owned-mixed-template"}
        assert all(row.get("tool_call_id") != pair_id and tool_call not in row.get("tool_calls", [])
                   for row in request["messages"])
        assert pad not in server.requests[-1].decode()
        assert json.loads(checkpoint())["messages"][:len(original["messages"])] == original["messages"]

        record = sql.execute("SELECT id FROM compaction_records WHERE status='committed'").fetchone()[0]
        reply = preview(b"alice", record)
        expected = [dict(seq=seq, text=original["messages"][seq]["content"],
                         digest=digest(original["messages"][seq]["content"]))
                    for seq in (*range(6, 15), 17)]
        print(f"closed pair completed through dc_run; fresh record {record} source sequences "
              f"{[row['seq'] for row in reply.get('data', [])]}", flush=True)
        assert reply["ok"] and [row["seq"] for row in reply["data"]] == [row["seq"] for row in expected]
        assert reply["data"] == expected
        key = "12:" + digest(duplicate)
        selection = dict(policy, reinclude=dict(record=record, digests=[key]))
        before = len(server.requests)
        assert preview(b"bob", record) == {"ok": True, "data": []}
        assert run("Foreign follow-up", selection, b"bob")["status"] == "failed"
        assert len(server.requests) == before

        completed("Use the selected original.", selection)
        quoted = [row["content"] for row in request_messages(server.requests[-1])
                  if row.get("content", "").startswith("Previously quoted chat text")]
        assert len(quoted) == 1 and json.loads(quoted[0].split(": ", 1)[1]) == [duplicate]
        print("PASS exact repeated source selected at its surviving canonical position; foreign selection produced zero requests")

        def restore_checkpoint(snapshot):
            sql.execute("UPDATE chats SET state=? WHERE id='chat'", (wire(snapshot).decode(),))
            sql.commit()

        # Model projection is identical, but this genuinely omitted journal
        # row shifts surviving canonical origins, including both pair members.
        moved = dict(original, messages=original["messages"][:12] + [
            dict(role="user", content="Omitted source text", _dunlin_cancelled_input=True)
        ] + original["messages"][12:])
        restore_checkpoint(moved)
        assert pair(moved["messages"]) == pair(original["messages"])
        assert moved["messages"].index(pair(moved["messages"])[0]) == 16
        expected_moved = [dict(row, seq=row["seq"] + (row["seq"] >= 12)) for row in expected]
        assert [row["seq"] for row in preview(b"alice", record)["data"]] == list(range(6, 12))
        before = len(server.requests)
        assert run("Refuse the moved source ticket.", selection)["status"] == "failed"
        assert len(server.requests) == before
        completed("Recall the source.", policy)
        assert len(server.requests) == before + 1
        assert server.requests[-1] == compacted_request
        shifted = sql.execute("SELECT MAX(id) FROM compaction_records WHERE status='committed'").fetchone()[0]
        assert shifted > record
        shifted_rows = preview(b"alice", shifted)
        assert shifted_rows["ok"] and [row["seq"] for row in shifted_rows["data"]] == [
            row["seq"] for row in expected_moved]
        assert shifted_rows["data"] == expected_moved
        selection = dict(policy, reinclude=dict(record=shifted, digests=["13:" + digest(duplicate)]))
        completed("Select the relocated source.", selection)
        quotes = [row["content"] for row in request_messages(server.requests[-1])
                  if row.get("content", "").startswith("Previously quoted chat text")]
        assert len(quotes) == 1 and json.loads(quotes[0].split(": ", 1)[1]) == [duplicate]
        print("PASS moved pair and omitted row keep identical wire bytes; stale selection refused and new sequence resolves")

        # Place the same proposal in the oldest turn without a receipt.
        # Compact cannot evict this incomplete batch to fit the request.
        unclosed = dict(original, messages=original["messages"][:2] + [original_pair[0]] +
                        original["messages"][2:])
        restore_checkpoint(unclosed)
        before = len(server.requests)
        last_record = sql.execute("SELECT MAX(id) FROM compaction_records").fetchone()[0]
        blocked = run("An incomplete batch must stay closed to dispatch.", policy)
        assert blocked["status"] == "budget" and len(server.requests) == before, blocked
        assert sql.execute("SELECT MAX(id) FROM compaction_records").fetchone()[0] == last_record
        assert json.loads(checkpoint()) == unclosed
        print("PASS unclosed turn blocks eviction, creates no record and sends no model request")

        restore_checkpoint(original)

        def workspace(op, **fields):
            answer = decode(lib.dc_workspace_request(stores[b"alice"], wire(dict(op=op, **fields))))
            assert answer["ok"], answer
            return answer["data"]

        memory = workspace("memory.create", id="owned-memory", text="Synthetic knowledge note.",
                           subject="alice", kind="preference", scope="global", scopeID="")
        workspace("memory.update", id=memory["id"], revision=memory["revision"], status="confirmed")
        config.update(model="fixture-knowledge", desktop_knowledge=dict(memory=True, rag=False))
        completed("Recall with knowledge enabled.", policy)
        assert "Synthetic knowledge note." in request_messages(server.requests[-1])[-1]["content"]
        with_knowledge = sql.execute(
            "SELECT MAX(id) FROM compaction_records WHERE status='committed'").fetchone()[0]
        assert with_knowledge > last_record
        proven = preview(b"alice", with_knowledge)
        print(f"knowledge projection source sequences {[row['seq'] for row in proven.get('data', [])]}")
        assert proven["ok"] and [row["seq"] for row in proven["data"]] == [row["seq"] for row in expected]
        assert proven["data"] == expected
        assert json.loads(checkpoint())["messages"][-2]["content"] == "Recall with knowledge enabled."
        print("PASS knowledge annex reaches only the request; unchanged prefix keeps its original sources")
    finally:
        if "sql" in locals():
            sql.close()
        for store in stores.values():
            lib.dc_close(store)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
server.requests = []
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory(prefix="dunlin-mixed-source-") as directory:
        exercise(Path(directory), server)
finally:
    server.shutdown()
    server.server_close()
    thread.join()
