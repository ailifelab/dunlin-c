#!/usr/bin/env python3
"""A missing optional chat metadata row must not disable native chat deletion."""
import ctypes as C
import json
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import connect as fixture_connect

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
p, s = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [s], p), ("dc_close", [p], None),
    ("dc_add_chat", [p, s, s, s], C.c_int),
    ("dc_chats", [p], p), ("dc_delete_chat", [p, s], C.c_int),
    ("dc_free", [p], None),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result

with tempfile.TemporaryDirectory(prefix="dunlin-chat-delete-metadata-") as temp:
    root = Path(temp)
    data, work = root / "data", root / "work"
    data.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    store = lib.dc_open(str(data).encode())
    assert store
    try:
        assert lib.dc_add_chat(store, b"orphan", b"Completed chat", str(work).encode())
        with fixture_connect(data / "conversations.sqlite") as db:
            db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
            db.execute("DELETE FROM chat_properties WHERE chat='orphan'")
        raw = lib.dc_chats(store)
        assert raw
        try:
            chats = json.loads(C.string_at(raw))
        finally:
            lib.dc_free(raw)
        assert len(chats) == 1 and chats[0]["id"] == "orphan", chats
        assert chats[0]["active"] is False, chats[0]
        assert lib.dc_delete_chat(store, b"orphan") == 1
        raw = lib.dc_chats(store)
        assert raw
        try:
            assert json.loads(C.string_at(raw)) == []
        finally:
            lib.dc_free(raw)
        assert lib.dc_add_chat(store, b"running", b"Running chat", str(work).encode())
        with fixture_connect(data / "conversations.sqlite") as db:
            db.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)
            db.execute("UPDATE chats SET state=? WHERE id='running'", (json.dumps({"active": True}),))
        raw = lib.dc_chats(store)
        assert raw
        try:
            running = json.loads(C.string_at(raw))
        finally:
            lib.dc_free(raw)
        assert len(running) == 1 and running[0]["active"] is True, running
        assert lib.dc_delete_chat(store, b"running") == int(sys.platform == "darwin")
    finally:
        lib.dc_close(store)
print("PASS missing chat_properties does not falsely mark a completed chat active; deletion removes it")
