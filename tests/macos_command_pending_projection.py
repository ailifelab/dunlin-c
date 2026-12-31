"""模拟四个读取已提交、后续命令仅有准入的检查点。不启动任何命令。"""
import ctypes as C
import json
from pathlib import Path
import sys
import tempfile
from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK, wire

sdk = SDK(sys.argv[1])
lib = sdk.lib
lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
lib.dc_read_view.restype = C.c_void_p
with tempfile.TemporaryDirectory() as root:
    work = Path(root) / 'work'
    work.mkdir()
    db = lib.dc_open(root.encode())
    assert db
    try:
        assert lib.dc_add_chat(db, b'fixture', b'fixture', str(work).encode())
        calls = [dict(id=str(i), type='function', function=dict(name='read' if i < 4 else 'shell',
                 arguments='{}' if i < 4 else '{"command":"fixture-no-run"}')) for i in range(5)]
        messages = [dict(role='user', content='fixture'), dict(role='assistant', tool_calls=calls)]
        messages += [dict(role='tool', tool_call_id=str(i), content='ok') for i in range(4)]
        raw = json.dumps(dict(active=True, messages=messages, pending='4', pending_operation='a'*64,
            _dunlin_run='run', _dunlin_command_dispatch=dict(version=1, proposal=1, call_id='4')))
        with connect(Path(root)/'conversations.sqlite') as sql:
            sql.execute('UPDATE chats SET state=? WHERE id=?', (raw,'fixture'))
            sql.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES('run','fixture','fixture','{}','unknown')")
            for i, call in enumerate(calls):
                sql.execute("""INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,
                    result,result_sequence,stage,outcome) VALUES('fixture','run',1,?,?,?,?,?,?,?)""",
                    (call['id'],call['function']['name'],call['function']['arguments'],
                     'ok' if i<4 else None,i+2 if i<4 else None,'committed' if i<4 else 'unknown',
                     'completed' if i<4 else None))
        def read():
            return sdk.take(lib.dc_read_view(root.encode(),wire(dict(op='chat.outcomes',chat='fixture'))))['data']
        row, = read()
        assert read() == [row] and row['status']==5 and row['requiresRecovery']
        assert not row['canContinue'] and not row.get('retryRun') and not row.get('resumeRun')
        assert row['text'].count('fixture-no-run')==1 and '不要重新发送相同执行' in row['text']
        assert not row.get('detail'),row.get('detail')
        with connect(Path(root)/'conversations.sqlite') as sql:
            assert sql.execute('SELECT state FROM chats WHERE id=?',('fixture',)).fetchone()==(raw,)
        print('PASS one notice, pending preserved, no restart, no synthetic detail')
    finally:
        lib.dc_close(db)
