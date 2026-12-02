#!/usr/bin/env python3
"""Generate actual desktop service replies for the macOS knowledge source regression."""
import ctypes
import json
from pathlib import Path
import sys
import tempfile


def run(library, output):
    lib = ctypes.CDLL(library)
    pointer, string = ctypes.c_void_p, ctypes.c_char_p
    for name, arguments, result in (
        ("dc_open", [string], pointer),
        ("dc_close", [pointer], None),
        ("dc_bind_identity", [pointer, string], ctypes.c_int),
        ("dc_free", [pointer], None),
        ("dc_knowledge_call", [pointer, string], pointer),
        ("dc_workspace_request", [pointer, string], pointer),
    ):
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = arguments, result

    def call(store, operation, *, workspace=False, **fields):
        request = json.dumps(dict(op=operation, **fields), ensure_ascii=False).encode()
        function = lib.dc_workspace_request if workspace else lib.dc_knowledge_call
        raw = function(store, request)
        assert raw
        try:
            return json.loads(ctypes.string_at(raw))
        finally:
            lib.dc_free(raw)

    def ok(store, operation, **fields):
        reply = call(store, operation, **fields)
        assert reply["ok"], reply
        return reply["data"]

    with tempfile.TemporaryDirectory(prefix="macos-knowledge-source-") as tmp:
        root = Path(tmp)
        paths = [root / name for name in ("reader", "other", "project")]
        for path in paths:
            path.mkdir(mode=0o700)
        reader = lib.dc_open(str(paths[0]).encode())
        other = lib.dc_open(str(paths[1]).encode())
        assert reader and other
        try:
            assert lib.dc_bind_identity(reader, b"reader") == 1
            assert lib.dc_bind_identity(other, b"other") == 1
            ok(reader, "projects.create", workspace=True, id="private",
               name="Private", path=str(paths[2]), instructions="", model="",
               policy="noTools", context=[])
            text = "verificationphrase 原始资料只供本地验证。"
            doc = ok(reader, "knowledge.add", id="doc", name="Guide", text=text,
                     scope="global", scopeID="")
            ok(other, "knowledge.add", id="doc", name="Guide", text=text,
               scope="global", scopeID="")
            listing = ok(reader, "knowledge.list", scope="all", scopeID="")["rows"][0]
            assert listing == doc and listing["body"]["text"] == text

            def resolve(hit):
                keys = ("id", "revision", "scope", "scopeID", "sourceHash")
                return call(reader, "knowledge.source", **{key: hit[key] for key in keys})

            def hit(scope, key):
                return next(row for row in ok(reader, "knowledge.search", scope=scope,
                                              scopeID=key, query="verificationphrase")
                            if row["kind"] == "chunk")

            current = call(reader, "graph.get", id="doc")
            foreign = call(other, "graph.get", id="doc")
            original_chunk = hit("global", "")
            original_source = resolve(original_chunk)
            assert original_source["ok"] and original_source["data"]["text"] == text
            rebuilt = ok(reader, "knowledge.reindex", id="doc", revision=doc["revision"])
            assert rebuilt["revision"] == doc["revision"]
            rebuilt_source = resolve(original_chunk)
            assert rebuilt_source == original_source
            moved = ok(reader, "knowledge.move", id="doc", revision=rebuilt["revision"],
                       scope="project", scopeID="private")
            moved_lookup = call(reader, "graph.get", id="doc")
            moved_source = resolve(original_chunk)
            assert moved_source["error"] == "knowledge_source_changed"
            assert not ok(reader, "knowledge.search", scope="global", scopeID="",
                          query="verificationphrase")
            project_chunk = hit("project", "private")
            project_source = resolve(project_chunk)
            assert project_source["ok"] and project_source["data"]["documentRevision"] == moved["revision"]
            ok(reader, "knowledge.remove", id=project_chunk["id"], revision=project_chunk["revision"])
            removed_chunk = resolve(project_chunk)
            surviving_document = call(reader, "graph.get", id="doc")
            assert removed_chunk["error"] == "knowledge_source_changed" and surviving_document["ok"]
            ok(reader, "knowledge.remove", id="doc", revision=moved["revision"])
            removed_document = call(reader, "graph.get", id="doc")
            assert removed_document["error"] == "knowledge_not_found"
            assert listing["body"]["text"] == text
            print("PASS C service replies for live, rebuilt, moved, deleted and cross-identity sources")
            print("OBSERVED cached list row retained full text after graph.get rejected the deleted document")
            print("OBSERVED deleted chunk rejected by knowledge.source while graph.get still returned its document")
            output.write_text(json.dumps(dict(listing=listing, current=current, foreign=foreign,
                originalChunk=original_chunk, originalSource=original_source, rebuiltSource=rebuilt_source,
                moved=moved, movedLookup=moved_lookup, movedSource=moved_source,
                projectChunk=project_chunk, projectSource=project_source, removedChunk=removed_chunk,
                survivingDocument=surviving_document, removedDocument=removed_document),
                ensure_ascii=False, indent=2) + "\n")
        finally:
            lib.dc_close(other)
            lib.dc_close(reader)


if __name__ == "__main__":
    run(sys.argv[1], Path(sys.argv[2]))
