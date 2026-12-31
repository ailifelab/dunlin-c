#!/usr/bin/env python3
"""写入宿主持有租约时，通过真实只读接口翻页并与原生会话顺序对照。"""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_add_chat", [P, S, S, S], C.c_int), ("dc_chats", [P], P),
    ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
    ("dc_read_identity_view", [S, S, S], P),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def reply(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def encode(**request):
    return json.dumps(request, ensure_ascii=False).encode()


with tempfile.TemporaryDirectory(prefix="dunlin-chat-page-") as tmp:
    state, work = Path(tmp) / "state", Path(tmp) / "private-path"
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    path = os.fsencode(state)
    store = lib.dc_open(path)
    assert store

    def request(**args):
        result = reply(lib.dc_workspace_request(store, encode(**args)))
        assert result["ok"], result
        return result.get("data")

    def page(**args):
        result = reply(lib.dc_read_view(path, encode(op="chats.list", **args)))
        assert result["ok"], result
        assert set(result["data"]) == {"chats", "next_offset", "has_more"}
        assert "private-" not in json.dumps(result)
        return result["data"]

    try:
        assert page() == dict(chats=[], next_offset=0, has_more=False)
        request(op="projects.create", id="alpha", name="测试", path=str(work),
                instructions="private-instructions", model="", policy="ask", context=[])
        for pos in range(103):
            assert lib.dc_add_chat(store, ("c%d" % pos).encode(), ("对话 %d" % pos).encode(), os.fsencode(work))
        for chat, field, value in (("c0", "pinned", True), ("c3", "archived", True),
                                   ("c0", "draft", "private-draft"), ("c0", "model", "model0")):
            request(op="chats.update", id=chat, field=field, value=value)
        rows = reply(lib.dc_chats(store))
        keys = ("id", "title", "model", "project", "archived", "active", "pinned", "updated")
        public = [{k: row[k] for k in keys} for row in rows]
        assert public[0]["id"] == "c0" and public[0]["project"] == "alpha" and public[0]["model"] == "model0"
        assert page() == dict(chats=public[:25], next_offset=25, has_more=True)
        for size in (1, 25, 100):
            cursor, collected = 0, []
            while True:
                dto = page(offset=cursor, limit=size)
                assert 0 < len(dto["chats"]) <= size
                cursor += len(dto["chats"])
                assert dto["next_offset"] == cursor
                collected.extend(dto["chats"])
                assert dto["has_more"] is (cursor < len(public))
                if not dto["has_more"]:
                    break
            assert collected == public
            assert page(offset=cursor, limit=size) == dict(chats=[], next_offset=cursor, has_more=False)
        assert page(offset=3, limit=100) == dict(chats=public[3:], next_offset=103, has_more=False)
        for bad in (dict(limit=0), dict(limit=101), dict(offset=-1), dict(offset=2**31),
                    dict(limit=None), dict(limit=True), dict(offset="0"), dict(limit=1.5),
                    dict(limit=2**64-1), dict(includeDraft=True), dict(op="chats.list\0bad")):
            args = dict(op="chats.list")
            args.update(bad)
            result = reply(lib.dc_read_view(path, encode(**args)))
            assert not result["ok"] and "data" not in result, (bad, result)
        unauthorized = reply(lib.dc_read_identity_view(path, b"another", encode(op="chats.list")))
        assert not unauthorized["ok"] and "data" not in unauthorized
        assert request(op="chats.metadata", id="c0")["draft"] == "private-draft"
        assert reply(lib.dc_chats(store)) == rows
    finally:
        lib.dc_close(store)
    assert page(limit=1)["chats"] == public[:1]
    print("PASS chats.list 103 rows, native order, 1/25/100, exact boundary, errors, owner, redaction, reopen")
