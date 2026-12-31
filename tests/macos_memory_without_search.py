"""从已索引的只读会话切到无工具模式。旧路径必须可见，文件正文仍不可泄露。"""
from contextlib import closing
import http.server
import os
import threading
from macos_indexed_read_history import (lib, state, project, CODE, FILE, GUARD, Peer, SDK, SETTINGS,
                                        child, connect, memo, wire)


def run():
    state.mkdir(mode=0o700, parents=True)
    project.mkdir(mode=0o700)
    (project / FILE).write_text(CODE)
    with http.server.HTTPServer(('127.0.0.1', 0), Peer) as peer:
        peer.work, peer.main, peer.summaries, peer.errors = project, [], [], []
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            child(peer.server_port, 'seed')
            assert not peer.errors
            assert 'context_search' in str(peer.main[-1]['tools'])
            start = len(peer.main)
            sdk = SDK(lib)
            store = sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                config = wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1', model='owned',
                                   protocol='chat', stream=False, desktop_auth='none', max_tokens=256,
                                   desktop_tools='noTools', desktop_context=SETTINGS))
                for i in range(10, 16):
                    result = sdk.take(sdk.lib.dc_run(store, b'lookup', config, memo(i).encode(), None))
                    assert result['status'] == 'completed', result
            finally:
                sdk.lib.dc_close(store)
        finally:
            peer.shutdown()
            worker.join()
    assert not peer.errors and len(peer.main) == start + 6
    assert not any(r.get('tools') for r in peer.main[start:])
    with closing(connect(state / 'conversations.sqlite')) as db:
        records = db.execute("SELECT name,stage,outcome FROM tool_records ORDER BY id").fetchall()
        rows = db.execute("SELECT source_count,profile_hash,summary FROM compaction_records "
                          "WHERE chat='lookup' AND status='committed' ORDER BY id").fetchall()
    assert records == [('read_file', 'committed', 'completed')]
    assert len(rows) >= 4 and (project / FILE).read_text() == CODE
    print('cuts', [r[0] for r in rows], 'profiles', len({r[1] for r in rows}),
          'path in summary', [FILE in r[2] for r in rows])
    body = str(peer.main[-1]['messages'])
    assert FILE in body and GUARD in body and 'BYTE_' not in body and 'return speed +' not in body
    assert FILE in rows[-1][2] and rows[0][1] != rows[-1][1]
    print('PASS noTools kept file name and restriction, omitted implementation, one read, separate profile')


if __name__ == '__main__':
    run()
