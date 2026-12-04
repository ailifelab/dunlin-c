#!/usr/bin/env python3
"""Owned C/SQLite observations; lease expiry never manufactures tool success."""
import ctypes as C
import json
from pathlib import Path
import sys
import tempfile
from desktop_fixture_sqlite import isolated_sqlite as sqlite3

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open', [S], P), ('dc_close', [P], None),
                           ('dc_free', [P], None), ('dc_read_view', [S, S], P)]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result

with tempfile.TemporaryDirectory(prefix='grant-observation-', dir=sys.argv[2]) as tmp:
    root = Path(tmp)
    store = lib.dc_open(str(root).encode())
    assert store
    lib.dc_close(store)
    db = sqlite3.connect(root / 'conversations.sqlite')
    origins = bool(db.execute("SELECT 1 FROM sqlite_master WHERE name='tool_record_origins'").fetchone())
    def grant(tool='shell', chat='a'):
        return db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,allowed,status) "
                          "VALUES(?,?,'{}','hash',1,'expired')", (chat, tool)).lastrowid
    serial = 0
    def record(gid, tool='shell', chat='a', stage='committed', outcome='cancelled',
               kind='host', source='host', package='', version='', capability='shell'):
        global serial
        serial += 1
        rid = db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,outcome,grant_id) "
                         "VALUES(?,'owned-query',?,?,?,'{}',?,?,?)",
                         (chat, serial, 'call-' + str(serial), tool, stage, outcome, gid)).lastrowid
        if origins:
            db.execute('INSERT INTO tool_record_origins(record,kind,source,package,version,capability) '
                       'VALUES(?,?,?,?,?,?)', (rid, kind, source, package, version, capability))
        return rid
    cancelled = grant(); record(cancelled)
    extension = grant('ext_alias'); record(extension, 'ext_alias', outcome='completed', kind='extension',
        source='registry-a', package='package', version='1', capability='sample')
    other = grant('ext_other'); record(other, 'ext_other', outcome='completed', kind='extension',
        source='registry-b', package='package', version='2', capability='sample')
    unknown = grant('mcp_opaque'); record(unknown, 'mcp_opaque', stage='unknown', outcome=None,
        kind='mcp', source='server', capability='original-tool')
    legacy = grant()
    foreign = grant(); record(foreign, chat='b')
    duplicate = grant(); record(duplicate); record(duplicate)
    old_approval = grant(); new_approval = grant(); record(new_approval, stage='running', outcome=None)
    nested = grant(); record(nested, tool='run_code')
    unconfirmed = grant(); record(unconfirmed, outcome=None)
    interrupted = grant(); record(interrupted, stage='interrupted', outcome=None)
    for _ in range(205):
        g = grant('write_file'); record(g, 'write_file', outcome='completed', capability='write_file')
    db.commit()
    persisted = {name: db.execute('SELECT * FROM ' + name + ' ORDER BY 1').fetchall()
                 for name in ['grant_records', 'tool_records'] + (['tool_record_origins'] if origins else [])}
    def request(**fields):
        ptr = lib.dc_read_view(str(root).encode(), json.dumps(dict(op='grants.list', **fields)).encode())
        assert ptr
        try: return json.loads(C.string_at(ptr))
        finally: lib.dc_free(ptr)
    def query(**fields):
        reply = request(**fields)
        assert reply['ok'], reply
        return reply['data']
    def one(g): return query(recordID=g)[0]
    first = one(cancelled)
    if len(sys.argv) > 3: Path(sys.argv[3]).write_text(json.dumps(first, indent=2) + '\n')
    assert first.get('execution', {}).get('status') == 'cancelled', first
    assert first['status'] == 'expired' and first['origin']['kind'] == 'host'
    assert one(unknown)['execution']['status'] == 'unknown'
    assert one(unknown)['execution']['outcome'] is None
    for gid in [legacy, foreign, duplicate, old_approval, nested]:
        row = one(gid)
        assert row['execution']['status'] == 'unrecorded', row
        assert row['origin']['kind'] == 'unrecorded', row
    assert one(new_approval)['execution']['status'] == 'running'
    assert one(unconfirmed)['execution']['status'] == 'unconfirmed'
    assert one(interrupted)['execution']['status'] == 'interrupted'
    assert [r['id'] for r in query(originKind='extension', originSource='registry-a',
        originPackage='package', capability='sample', limit=1)] == [extension]
    assert [r['id'] for r in query(originKind='extension', capability='sample', limit=1)] == [other]
    assert [r['id'] for r in query(originKind='extension', capability='sample', before=other, limit=1)] == [extension]
    assert [r['id'] for r in query(originKind='mcp', capability='original-tool')] == [unknown]
    assert [r['id'] for r in query(executionStatus='cancelled')] == [cancelled]
    assert [r['id'] for r in query(executionStatus='unknown', scope='history')] == [unknown]
    assert query(originKind='extension', originSource='registry-a', chat='b') == []
    assert query(originKind='extension', originSource="registry-a' OR 1=1 --") == []
    assert query(capability='sample', recordID=unknown) == []
    assert query(executionStatus='completed', recordID=unknown) == []
    assert len(query()) == 200
    assert len(query(recordID=duplicate)) == 1
    for key, value in [('originKind', 'invented'), ('executionStatus', 'invented'),
                       ('originSource', None), ('capability', 1), ('originPackage', []),
                       ('capability', 'x' * 257)]:
        reply = request(**{key: value})
        assert not reply['ok'] and reply['error'] == 'invalid_grant_filter', reply
    # Opening a read-only view must not create the newly added metadata table.
    assert persisted == {name: db.execute('SELECT * FROM ' + name + ' ORDER BY 1').fetchall()
                         for name in persisted}
    db.execute('DROP TABLE tool_record_origins'); db.commit()
    assert one(cancelled)['origin']['kind'] == 'unrecorded'
    assert one(cancelled)['execution']['status'] == 'cancelled'
    assert query(originKind='extension') == []
    assert not db.execute("SELECT 1 FROM sqlite_master WHERE name='tool_record_origins'").fetchone()
    db.close()
    print('PASS expiry versus execution, unknown NULL, exact unique association, legacy read, '
          'origin/capability/status intersections before paging and literal filter validation')
