#!/usr/bin/env python3
"""Exercise the Desktop reader and workspace queue against restored checkpoints."""
import ctypes as C
import hashlib
import json
from contextlib import closing
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import connect

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in [
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], I), ("dc_bind_identity", [P, S], I),
    ("dc_transcript_restore", [P, S, S, S], I),
    ("dc_read_view", [S, S], P), ("dc_workspace_request", [P, S], P),
]:
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result

CHECKPOINT_LIMIT = 8 * 1024 * 1024
CHAT = "restored"


def encode(value):
    return json.dumps(value, separators=(",", ":")).encode()


def decode(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


with tempfile.TemporaryDirectory(prefix="dunlin-attachment-checkpoint-") as tmp:
    data = Path(tmp) / "data"
    data.mkdir(mode=0o700)
    source = Path(tmp) / "source.txt"
    source.write_text("original attachment bytes", encoding="utf-8")
    extra = source.with_name("extra.txt")
    extra.write_text("unexpected queue mutation", encoding="utf-8")
    store = lib.dc_open(bytes(data))
    assert store
    try:
        assert lib.dc_bind_identity(store, b"fixture")
        assert lib.dc_add_chat(store, b"new", b"New chat", b"")

        def read(op, chat=CHAT, **args):
            return decode(lib.dc_read_view(bytes(data), encode(dict(op=op, chat=chat, **args))))

        def request(op, **args):
            return decode(lib.dc_workspace_request(store, encode(dict(op=op, chat=CHAT, **args))))

        def queue(path=source, **fields):
            return request("attachments.queueFile", path=str(path), format="text", **fields)

        def pending(chat=CHAT):
            single = read("attachments.pending", chat)
            assert single == {"ok": True, "data": None}, (chat, single)
            listed = read("attachments.pendingList", chat)
            assert listed["ok"], (chat, listed)
            return listed["data"]

        def restore(chat, chunk_size, count):
            messages = [dict(role=("user", "assistant")[i % 2], content="x" * chunk_size)
                        for i in range(count)]
            archive = encode(dict(title=chat, messages=messages))
            assert lib.dc_transcript_restore(store, chat.encode(), b"fixture", archive)

        assert pending("new")["items"] == []
        restore("short", 100, 2)
        assert pending("short")["items"] == []
        restore(CHAT, 900_000, 6)
        with closing(connect(data / "conversations.sqlite")) as db:
            raw, = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
            assert 4 * 1024 * 1024 < len(raw.encode()) < CHECKPOINT_LIMIT
            print(f"Restored checkpoint bytes={len(raw.encode())}", flush=True)
            empty = pending()
            assert empty["items"] == []
            queued = queue()
            assert queued["ok"], queued
            attachment = queued["data"]
            listed = pending()
            assert listed["items"] == [attachment] and listed["revision"] != empty["revision"]
            assert read("attachments.readQueued", id=attachment["id"])["data"]["text"] == source.read_text()

            db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)

            def replace_state(state):
                with db:
                    db.execute("UPDATE chats SET state=? WHERE id=?", (state, CHAT))

            def stored_effects():
                state, = db.execute("SELECT state FROM chats WHERE id=?", (CHAT,)).fetchone()
                rows = [db.execute(f"SELECT * FROM {table} ORDER BY 1,2").fetchall()
                        for table in ("chat_attachment_queue", "attachment_drafts",
                                      "attachment_resources", "attachment_messages")]
                return hashlib.sha256(state.encode()).hexdigest(), rows

            def remove(revision=listed["revision"], **fields):
                return request("attachments.removeQueued", id=attachment["id"], revision=revision, **fields)

            boundary = raw.ljust(CHECKPOINT_LIMIT)
            replace_state(boundary)
            assert pending() == listed
            assert read("attachments.read", sequence=0, canonicalHash="0" * 64) == {
                "ok": False, "error": "attachment_source_changed",
            }
            before = stored_effects()
            assert remove("0" * 64) == {"ok": False, "error": "attachment_selection_changed"}
            assert stored_effects() == before
            print("PASS fresh, legacy, restored >4 MiB and exact 8 MiB reads; queue bytes and revision")

            invalid = "attachment_history_invalid"
            blocked = "attachment_active_checkpoint"
            cases = [
                ("above envelope", boundary + " ", invalid),
                ("embedded NUL", raw + "\0", invalid),
                ("malformed JSON", raw[:-1], invalid),
                ("invalid messages", '{"messages":{},"active":false}', invalid),
                ("invalid active", '{"messages":[],"active":0}', invalid),
                ("active", raw.replace('"active":false', '"active":true', 1), blocked),
                ("pending", raw[:-1] + ',"pending":{}}', blocked),
            ]
            for label, state, error in cases:
                replace_state(state)
                before = stored_effects()
                for op in ("attachments.pending", "attachments.pendingList"):
                    response = read(op)
                    if error == invalid:
                        assert response == {"ok": False, "error": invalid}, (label, op, response)
                    else:
                        assert response["ok"], (label, op, response)
                for response in (queue(extra), remove()):
                    assert response == {"ok": False, "error": error}, (label, response)
                assert stored_effects() == before, label
                print(f"PASS {label}: reads respect checkpoint validity, mutations leave storage intact")

            run_id = "a" * 64
            checkpoint = json.loads(raw)
            checkpoint["active"] = True
            checkpoint["_dunlin_run"] = run_id
            checkpoint["messages"].append({"role": "user", "content": "Committed input"})
            committed = encode(checkpoint).decode()
            replace_state(committed)
            stale = {"ok": False, "error": "attachment_selection_changed"}
            assert queue(extra, draftRun=run_id) == stale, "checkpoint without run record"
            with db:
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES(?,?,?,?)",
                           (run_id, CHAT, "fixture", "{}"))
            assert queue(extra, draftRun="b" * 64) == stale
            assert remove(draftRun="b" * 64) == stale
            assert queue(extra) == {"ok": False, "error": blocked}
            assert remove() == {"ok": False, "error": blocked}
            before = stored_effects()
            # Settle the fixture run as the module stages the private draft.
            # The earlier check saw "running"; publishing must see "completed".
            with db:
                db.execute(f"""CREATE TRIGGER fixture_settle_after_stage AFTER INSERT ON attachment_drafts
                    WHEN NEW.owner LIKE 'queued-%' BEGIN
                    UPDATE run_records SET status='completed' WHERE id='{run_id}';
                    END""")
            assert queue(extra, draftRun=run_id) == stale
            assert stored_effects() == before, "rejected stage leaked a private draft or changed the queue"
            assert remove(draftRun=run_id) == stale
            with db:
                db.execute("DROP TRIGGER fixture_settle_after_stage")
                db.execute("UPDATE run_records SET status='running' WHERE id=?", (run_id,))
            assert request("attachments.remove", expectedID=attachment["id"], draftRun=run_id) == {
                "ok": False, "error": blocked,
            }
            next_attachment = queue(extra, draftRun=run_id)
            assert next_attachment["ok"], next_attachment
            after_add = pending()
            assert after_add["items"] == [attachment, next_attachment["data"]]
            assert remove(draftRun=run_id) == stale, "stale draft revision"
            assert remove(after_add["revision"], draftRun=run_id)["ok"]
            assert pending()["items"] == [next_attachment["data"]]
            after_remove = stored_effects()
            assert after_remove[0] == before[0] and after_remove[1][-1] == before[1][-1]
            with db:
                db.execute("UPDATE run_records SET status='completed' WHERE id=?", (run_id,))
            assert queue(extra, draftRun=run_id) == stale, "closed run cannot edit via live route"
            print("PASS only the matching committed run can edit next-message drafts; input and bound rows unchanged")

            replace_state(raw)
            latest = pending()
            assert latest["items"] == [next_attachment["data"]]
            assert request("attachments.removeQueued", id=next_attachment["data"]["id"],
                           revision=latest["revision"])["ok"]
            assert pending() == empty
    finally:
        lib.dc_close(store)
