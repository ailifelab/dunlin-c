#!/usr/bin/env python3
"""Read-only grant filters intersect before pagination; owned SQLite data only."""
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

with tempfile.TemporaryDirectory(prefix='grant-filter-', dir=sys.argv[2]) as tmp:
    root = Path(tmp)
    store = lib.dc_open(str(root).encode())
    assert store
    lib.dc_close(store)
    db = sqlite3.connect(root / 'conversations.sqlite')
    rows = [('a', 'shell', '{}', 'hash', 1, 'expired'),
            ('b', 'patch_file', '{}', 'hash', 0, 'denied'),
            ('a', 'shell', '{}', 'hash', 0, 'denied')]
    # >200 unrelated newer rows must not hide a matching older record.
    rows += [('b', 'patch_file', '{}', 'hash', 1, 'expired')] * 205
    rows += [('a', 'shell', '{}', 'hash', 1, 'issued_once')]
    db.executemany('INSERT INTO grant_records(chat,tool,args,args_hash,allowed,status) '
                   'VALUES(?,?,?,?,?,?)', rows)
    db.commit()
    before = db.execute('SELECT * FROM grant_records ORDER BY id').fetchall()

    def request(**fields):
        ptr = lib.dc_read_view(str(root).encode(),
                               json.dumps(dict(op='grants.list', **fields)).encode())
        assert ptr
        try:
            return json.loads(C.string_at(ptr))
        finally:
            lib.dc_free(ptr)

    def query(**fields):
        result = request(**fields)
        assert result['ok'], result
        return result['data']

    assert [r['id'] for r in query(scope='history', tool='shell', status='denied', limit=1)] == [3]
    assert [r['id'] for r in query(chat='a', tool='shell', status='expired', limit=1)] == [1]
    assert query(chat='b', tool='shell') == []
    assert query(scope='active', status='expired') == []
    assert query(recordID=3, status='expired') == []
    assert query(recordID=3, chat='b') == []
    assert query(tool="shell' OR 1=1 --") == []
    assert query(tool='%') == []
    matching = query(scope='history', tool='shell', limit=1)
    assert [r['id'] for r in matching] == [3]
    assert [r['id'] for r in query(scope='history', tool='shell', before=3, limit=1)] == [1]
    assert query(scope='history', tool='shell', before=1, limit=1) == []
    assert len(query(scope='history', tool='', status='')) == 200
    assert len(query(scope='history', tool='patch_file')) == 200
    assert len(query(scope='history', tool='patch_file', before=9)) == 6
    assert query(scope='active', status='issued_once')[0]['id'] == 209
    for key, value in [('tool', None), ('tool', []), ('tool', 1), ('tool', 'sh\0ell'),
                       ('tool', 'x' * 257), ('status', None), ('status', []),
                       ('status', 'unknown'), ('status', 'denied\0expired')]:
        result = request(**{key: value})
        # The strict JSON reader rejects embedded NUL before broker dispatch.
        expected = 'unsupported_read_view' if isinstance(value, str) and '\0' in value else 'invalid_grant_filter'
        assert not result['ok'] and result['error'] == expected, (key, value, result)
    assert query(chat='') == query()
    for bad_chat in ([], {}, False, 1, None):
        result = request(chat=bad_chat)
        assert not result['ok'] and result['error'] == 'invalid_grant_filter', (
            bad_chat, result.get('ok'), len(result.get('data', [])))
    after = db.execute('SELECT * FROM grant_records ORDER BY id').fetchall()
    assert before == after
    db.close()
    print('PASS exact grant filters intersect scope/chat/record/cursor before LIMIT; '
          '209 rows, SQL literals, invalid fields and read-only persistence')
