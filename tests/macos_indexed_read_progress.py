"""检索后完整重读的提示只进入实际请求。不同版本、同内容不同路径和截断回执不能触发。"""
from contextlib import closing
import http.server
import json
import os
import threading
from macos_indexed_read_history import (lib, state, project, CODE, FILE, Peer, SDK, SETTINGS,
                                        child, connect, wire)
from macos_memory_lifecycle import Model

LIMIT = '下方是索引命中的同版本文件的完整读取记录'
state.mkdir(mode=0o700, parents=True)
project.mkdir(mode=0o700)
(project / FILE).write_text(CODE)
other = project / 'other.c'
other.write_text(CODE)

with http.server.HTTPServer(('127.0.0.1', 0), Peer) as peer:
    peer.work, peer.main, peer.summaries, peer.errors = project, [], [], []
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    try:
        child(peer.server_port, 'seed')
        assert not peer.errors
        peer.RequestHandlerClass = Model
        peer.summaries, peer.private_in_summary = 0, False
        sdk = SDK(lib)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        try:
            cfg = wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1', model='owned',
                            protocol='chat', stream=False, desktop_auth='none', max_tokens=256,
                            desktop_tools='readOnly', desktop_context=SETTINGS))

            def exercise(mode):
                def read(req):
                    hits = json.loads(req['messages'][-1]['content'])
                    assert any(r.get('path') == FILE for r in hits)
                    assert LIMIT not in str(req)
                    if mode == 'changed':
                        (project / FILE).write_text(CODE.replace('804430', '980011'))
                    args = dict(path=str(other if mode == 'other' else project / FILE))
                    if mode == 'short':
                        args['max_bytes'] = 24
                    return ('read_file', args)
                peer.steps = [('context_search', dict(query='mistral_probe_gain')), read, '已记录读取范围。']
                n = len(peer.main)
                result = sdk.take(sdk.lib.dc_run(db, b'lookup', cfg, ('核对历史接口 ' + mode).encode(), None))
                assert not peer.errors and result['status'] == 'completed' and not peer.steps, (result, peer.errors)
                assert len(peer.main) == n + 3
                rows = peer.main[-1]['messages']
                assert [m['role'] for m in rows[-2:]] == ['assistant', 'tool']
                receipt = json.loads(rows[-1]['content'])
                assert receipt['truncated'] is (mode == 'short')
                count = sum(LIMIT in (m.get('content') or '') for m in rows)
                print(mode, receipt['path'], 'coverage notes', count, flush=True)
                assert count == int(mode == 'full')
                if count:
                    assert LIMIT in rows[-3]['content'] and '授权' in rows[-3]['content']
                    assert rows[-4]['role'] == 'tool' and receipt['text'] == CODE
                with closing(connect(state / 'conversations.sqlite')) as sql:
                    assert not sql.execute('SELECT id FROM chats WHERE instr(state,?)', (LIMIT,)).fetchall()
                    assert not sql.execute('SELECT seq FROM compact_memory WHERE instr(excerpt,?)', (LIMIT,)).fetchall()
                    assert not sql.execute('SELECT id FROM tool_records WHERE instr(result,?)', (LIMIT,)).fetchall()
                    assert not sql.execute("SELECT id FROM tool_records WHERE stage!='committed' OR outcome!='completed'").fetchall()
            for key in ('full', 'short', 'other', 'changed'):
                exercise(key)
            print('PASS transient coverage follows matched full read only, history, receipts and index unchanged')
        finally:
            sdk.lib.dc_close(db)
    finally:
        peer.shutdown()
        worker.join()
