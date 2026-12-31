"""旧代码页路径需从本会话索引找回。首次摘要与原始回执仍由原来的验收逐字检查。"""
from contextlib import closing
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading

from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK, wire
from macos_basic_truncated_checkpoint import CODE, FILE, GUARD, MATH, Peer, QUESTION, SETTINGS, digest, memo

lib, stage = Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2]).resolve()
assert __debug__ and sys.platform == 'darwin' and (Path.cwd() / 'build') in stage.parents
state, project = stage / 'state', stage / 'p'


def child(port, step):
    sdk = SDK(lib)
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    try:
        config = wire(dict(base_url=f'http://127.0.0.1:{port}/v1', model='owned',
                           protocol='chat', stream=False, desktop_auth='none', max_tokens=256,
                           desktop_tools='readOnly', desktop_context=SETTINGS))
        if step == 'seed':
            assert sdk.lib.dc_add_chat(store, b'lookup', b'lookup', os.fsencode(project))
            prompts = [MATH, QUESTION, *[memo(i) for i in range(1, 10)]]
        else:
            prompts = ['查接口。']
        for text in prompts:
            result = sdk.take(sdk.lib.dc_run(store, b'lookup', config, text.encode(), None))
            assert result['status'] == 'completed',result
    finally:
        sdk.lib.dc_close(store)


def run():
    state.mkdir(mode=0o700, parents=True)
    project.mkdir(mode=0o700)
    (project / FILE).write_text(CODE)
    with http.server.HTTPServer(('127.0.0.1',0), Peer) as peer:
        peer.work, peer.main, peer.summaries, peer.errors = project, [], [], []
        if '--prior' in sys.argv:
            # 模拟按原样复述旧摘要的回复，检验真正发出的摘要请求是否重新核对了原始回答。
            def checkpoint(payload):
                rows = payload['messages'][:-1]
                if FILE in str(rows):
                    return '## Primary Request and Intent\n'+QUESTION+'\n## Pending Jobs\nRead '+FILE
                assert '微风探头' not in str(rows) and 'context_search' in str(rows)
                assert '804430' in str(rows) and 'mistral_probe_gain' in str(rows)
                return '## Critical Context\ncontext_search mistral_probe_gain · 804430'
            peer.checkpoint = checkpoint
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            for step in ('seed', 'restart'):
                subprocess.run([sys.executable, '-B', __file__, str(lib), str(stage), str(peer.server_port), step],
                               check=True, timeout=60)
                assert not peer.errors,peer.errors
                if step == 'seed':
                    spot = len(peer.main)
        finally:
            peer.shutdown()
            worker.join()
    with closing(connect(state / 'conversations.sqlite')) as db:
        checkpoints = db.execute("SELECT source_count, summary FROM compaction_records WHERE chat='lookup' AND status='committed' ORDER BY id").fetchall()
        memory = db.execute("SELECT role,excerpt FROM compact_memory WHERE chat='lookup' ORDER BY seq").fetchall()
        records = db.execute("SELECT name,stage,outcome,result FROM tool_records ORDER BY id").fetchall()
        assert db.execute("SELECT COUNT(*) FROM compact_memory WHERE chat<>'lookup'").fetchone()[0] == 0
    assert len(checkpoints) >= 3 and checkpoints[0][0] == 7
    assert FILE in checkpoints[0][1] and 'BYTE_' not in str(checkpoints)
    assert any(r=='tool' and 'mistral_probe_gain' in e and FILE in e for r,e in memory)
    assert any(r=='user' and QUESTION==e for r,e in memory)
    assert [x[:3] for x in records] == [('read_file','committed','completed'),('context_search','committed','completed')]
    assert json.loads(records[0][3])['text'] == CODE
    first = peer.main[spot]['messages']
    last = peer.main[spot+1]['messages'][-1]
    observed = str(first)
    print('cuts', [n for n,s in checkpoints], 'path in summary', [FILE in s for n,s in checkpoints],
          'before search',FILE in observed, 'retrieved',FILE in str(last),flush=True)
    assert FILE not in observed and '微风探头' not in observed and 'BYTE_' not in observed
    assert GUARD in observed and 'context_search' in observed
    if '--prior' in sys.argv:
        assert '804430' in observed and 'Pending Jobs' not in observed
        assert any('Earlier indexed read' in str(q) for q in peer.summaries)
    else:
        assert digest(records[0][3]) in observed
    assert last['role']=='tool' and FILE in str(last) and '微风探头' in str(last)
    assert 'BYTE_' not in str(memory) and (project / FILE).read_text()==CODE
    print('PASS first verified page, old receipt digest, goal, guard, query, source and no replay')


if __name__=='__main__':
    if len(sys.argv)==3 or sys.argv[3:]==['--prior']:run()
    else:child(int(sys.argv[3]),sys.argv[4])
