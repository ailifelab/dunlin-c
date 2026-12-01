"""Verify Desktop can reopen the legacy graph schema and share it with a trusted SDK host."""
import ctypes as C
import ctypes.util
import json
import os
from pathlib import Path
import sys
import tempfile


class Relation(C.Structure):
    _fields_ = [(name, C.c_char_p) for name in ('id', 'source', 'target', 'type', 'evidence', 'digest')]


desktop = C.CDLL(sys.argv[1])
sqlite = C.CDLL(ctypes.util.find_library('sqlite3'))
pointer, string, integer = C.c_void_p, C.c_char_p, C.c_int
for dll, functions in (
    (desktop, (
        ('dc_open', [string], pointer),
        ('dc_close', [pointer], None),
        ('dc_bind_identity', [pointer, string], integer),
        ('dc_knowledge_call', [pointer, string], pointer),
        ('dc_free', [pointer], None),
        ('dc_knowledge_graph_open', [pointer, string, C.POINTER(pointer)], integer),
        ('dc_knowledge_graph_close', [pointer], None),
        ('dc_knowledge_graph_put', [pointer, C.POINTER(Relation), C.c_int64, C.POINTER(C.c_int64)], integer),
    )),
    (sqlite, (
        ('sqlite3_open', [string, C.POINTER(pointer)], integer),
        ('sqlite3_exec', [pointer, string, pointer, pointer, pointer], integer),
        ('sqlite3_close', [pointer], integer),
    )),
):
    for name, args, result in functions:
        fn = getattr(dll, name)
        fn.argtypes, fn.restype = args, result


def request(store, op, **fields):
    wire = desktop.dc_knowledge_call(store, json.dumps(dict(op=op, **fields)).encode())
    assert wire
    try:
        return json.loads(C.string_at(wire))
    finally:
        desktop.dc_free(wire)


with tempfile.TemporaryDirectory(prefix='desktop-embedded-graph-') as tmp:
    store = desktop.dc_open(os.fsencode(tmp))
    assert store and desktop.dc_bind_identity(store, b'owner-a')
    try:
        assert request(store, 'memory.subject.add', id='person-b', name='Person B')['ok']
        assert request(store, 'knowledge.add', id='guide', name='Existing guide',
                       text='persistent graph fixture', scope='global', scopeID='')['ok']
    finally:
        desktop.dc_close(store)

    db = pointer()
    assert sqlite.sqlite3_open(os.fsencode(Path(tmp)/'conversations.sqlite'), C.byref(db)) == 0
    assert sqlite.sqlite3_exec(db, b'DROP INDEX graph_relationship_source; DROP INDEX graph_relationship_target;',
                               None, None, None) == 0
    graph = pointer()
    assert desktop.dc_knowledge_graph_open(db, b'owner-a', C.byref(graph)) == 0
    relation = Relation(b'edge', b'owner-a', b'person-b', b'mentor', b'source:1', b'1'*64)
    revision = C.c_int64()
    assert desktop.dc_knowledge_graph_put(graph, C.byref(relation), 0, C.byref(revision)) == 0
    assert revision.value == 1
    desktop.dc_knowledge_graph_close(graph)
    assert sqlite.sqlite3_close(db) == 0

    store = desktop.dc_open(os.fsencode(tmp))
    assert store and desktop.dc_bind_identity(store, b'owner-a')
    try:
        existing = request(store, 'graph.get', id='guide')
        assert existing['ok'] and existing['data']['body']['text'] == 'persistent graph fixture'
        found = request(store, 'graph.get', id='edge')
        assert found['ok'] and found['data']['body']['evidenceID'] == 'source:1'
        removed = request(store, 'memory.remove', id='edge', revision=1)
        assert not removed['ok'] and removed['error'] == 'trusted_graph_required', removed
        assert request(store, 'graph.get', id='edge') == found
    finally:
        desktop.dc_close(store)
print('PASS migrated existing Desktop graph rows, retained evidence and rejected revocation through the generic memory operation')
