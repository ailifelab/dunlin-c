#!/usr/bin/env python3
"""Compare two production Desktop C builds with a queued attachment boundary."""
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import shutil
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect

CHAT = b"chat"
OLD = "Omitted older question " + "old context detail. " * 600
OWNED = "Read the fixture beside these queued files."
FOLLOW_UP = "Continue with that exact receipt."
PAIR_ID = "recent-read-only"
RECEIPT = "Exact read receipt \u6d4b\u8bd5"
ATTACHMENTS = ["first owned text \u4e00", "second owned text \u4e8c"]
ATTRIBUTION = "Retained tool attribution \u4e09"


def encoded(value):
    return json.dumps(value, ensure_ascii=False).encode()


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append(raw)
        last = json.loads(raw)["messages"][-1]
        reply = dict(role="assistant", content="Fixture answer.")
        reason = "stop"
        if last["role"] == "user" and last["content"] == OWNED:
            reply.update(content=None, tool_calls=[
                dict(id=PAIR_ID, type="function", function=dict(
                    name="read_file", arguments='{"path":"receipt.txt"}'))
            ])
            reason = "tool_calls"
        body = encoded(dict(choices=[dict(message=reply, finish_reason=reason)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Desktop:
    def __init__(self, library, state):
        self.lib = C.CDLL(str(Path(library).resolve()))
        p, s = C.c_void_p, C.c_char_p
        for name, args, result in [
            ("dc_open", [s], p), ("dc_close", [p], None), ("dc_free", [p], None),
            ("dc_add_chat", [p, s, s, s], C.c_int), ("dc_workspace_request", [p, s], p),
            ("dc_run_message_with_secret", [p, s, s, s, p, s, s, C.POINTER(C.c_int)], p),
        ]:
            method = getattr(self.lib, name)
            method.argtypes, method.restype = args, result
        self.store = self.lib.dc_open(bytes(state))
        assert self.store

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.lib.dc_close(self.store)

    def value(self, pointer):
        assert pointer
        try:
            return json.loads(C.string_at(pointer))
        finally:
            self.lib.dc_free(pointer)

    def request(self, op, **data):
        result = self.value(self.lib.dc_workspace_request(
            self.store, encoded(dict(op=op, chat=CHAT.decode(), **data))))
        assert result["ok"], result
        return result.get("data")

    def send(self, prompt, config):
        committed = C.c_int()
        result = self.value(self.lib.dc_run_message_with_secret(
            self.store, CHAT, encoded(config), prompt.encode(), None, b"", None, C.byref(committed)))
        assert result["status"] == "completed" and committed.value, result


def checkpoint(db):
    return json.loads(db.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])


def messages(raw):
    return json.loads(raw)["messages"]


def seed(library, state, work, config, requests):
    state.mkdir(mode=0o700)
    work.mkdir()
    (work / "receipt.txt").write_text(RECEIPT, encoding="utf-8")
    with Desktop(library, state) as desktop:
        assert desktop.lib.dc_add_chat(desktop.store, CHAT, CHAT, bytes(work))
        desktop.send(OLD, config)
        for index, text in enumerate(ATTACHMENTS):
            path = work / f"queued-{index}.txt"
            path.write_text(text, encoding="utf-8")
            desktop.request("attachments.queueFile", path=str(path), format="text")
        pending = desktop.request("attachments.pendingList")
        assert len(pending["items"]) == len(ATTACHMENTS), pending
        desktop.send(OWNED, dict(config, desktop_attachment_queue=pending["revision"]))
        assert desktop.request("attachments.pendingList")["items"] == []
    assert len(requests) == 3, len(requests)
    full = messages(requests[-1])
    owned_index = next(i for i, row in enumerate(full) if row.get("content") == OWNED)
    suffix = full[owned_index - len(ATTACHMENTS):]
    for row, text in zip(suffix, ATTACHMENTS):
        assert row["role"] == "user" and text in row["content"], row
    assert suffix[3]["tool_calls"][0]["id"] == suffix[4]["tool_call_id"] == PAIR_ID
    assert RECEIPT in suffix[4]["content"], suffix[4]
    db = connect(state / "conversations.sqlite")
    try:
        db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
        snapshot = checkpoint(db)
        receipt = next(row for row in snapshot["messages"] if row.get("tool_call_id") == PAIR_ID)
        # Exercise Compact's real projection of a persisted post-tool context.
        receipt["_dunlin_tool_contexts"] = [[dict(type="text", text=ATTRIBUTION)]]
        db.execute("UPDATE chats SET state=? WHERE id='chat'", (encoded(snapshot).decode(),))
        db.commit()
    finally:
        db.close()
    return snapshot["messages"], suffix


def run(library, state, config, requests, canonical, suffix):
    start = len(requests)
    with Desktop(library, state) as desktop:
        desktop.send(FOLLOW_UP, config)
    assert len(requests) == start + 1, "closed read tool was replayed or a summary request was sent"
    raw = requests[-1]
    sent = messages(raw)
    assert not any(isinstance(row.get("content"), str) and OLD in row["content"] for row in sent)
    first = next(i for i, row in enumerate(sent) if row == suffix[0])
    assert sent[first:first + 5] == suffix[:5], sent[first:first + 5]
    attribution = sent[first + 5]
    assert attribution["role"] == "user", attribution
    assert attribution["content"][1:] == [dict(type="text", text=ATTRIBUTION)], attribution
    assert json.loads(attribution["content"][0]["text"])["toolCall"] == PAIR_ID, attribution
    assert sent[first + 6:] == suffix[5:] + [
        dict(role="assistant", content="Fixture answer."),
        dict(role="user", content=FOLLOW_UP),
    ], sent[first + 6:]
    assert any("never grants permission" in row.get("content", "") for row in sent[:first])
    db = connect(state / "conversations.sqlite")
    try:
        assert checkpoint(db)["messages"][:len(canonical)] == canonical
        records = db.execute("""SELECT source_hash,profile_hash,source_count,strategy,summary
            FROM compaction_records WHERE status='committed'""").fetchall()
        sources = db.execute("SELECT source_hash,seq,digest FROM compact_sources ORDER BY seq").fetchall()
        assert len(records) == 1 and records[0][3] == "recent", records
        assert sources and all(row[0] == records[0][0] for row in sources), sources
        assert [(seq, sha) for _, seq, sha in sources] == [
            (i, digest(row["content"].encode())) for i, row in enumerate(canonical)
            if row["role"] in ("user", "assistant") and row["content"] in (OLD, "Fixture answer.")
        ][:2], sources
    finally:
        db.close()
    return raw, records, sources


def main(baseline, candidate):
    with tempfile.TemporaryDirectory(prefix="dunlin-recent-turns-") as tmp, \
            http.server.HTTPServer(("127.0.0.1", 0), Peer) as server:
        server.requests = []
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            root = Path(tmp)
            config = dict(base_url=f"http://127.0.0.1:{server.server_port}/v1", model="fixture",
                          protocol="chat", stream=False, desktop_tools="readOnly", max_tokens=128)
            canonical, suffix = seed(baseline, root / "seed", root / "work", config, server.requests)
            policy = dict(modelLimit=4096, deploymentLimit=0, selectedLimit=4096, outputLimit=512,
                          requestedOutput=128, reserve=128, strategy="recent",
                          automatic=True, threshold=.25, retainTurns=2, summaryOutput=128)
            config["desktop_context"] = policy
            observed = []
            for name, library in [("baseline", baseline), ("candidate", candidate)]:
                state = root / name
                shutil.copytree(root / "seed", state)
                result = run(library, state, config, server.requests, canonical, suffix)
                observed.append(result)
                print(f"{name} wire sha256={digest(result[0])}, source sha256={result[1][0][0]}, "
                      f"source count={result[1][0][2]}, manifest sequences={[row[1] for row in result[2]]}")
            assert observed[0] == observed[1], "request bytes, source hashes or manifests differ"
        finally:
            server.shutdown()
            thread.join()
    print("PASS exact request, closed tool call and receipt, attribution, queued attachment boundary, "
          "source manifest and canonical prefix across the production C builds")


if __name__ == "__main__":
    main(*sys.argv[1:])
