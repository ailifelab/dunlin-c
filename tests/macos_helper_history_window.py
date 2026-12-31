"""用已有验收库的离线快照比对真实窗口与 Command，禁止加载插件或外部模型。"""
from contextlib import closing
from pathlib import Path
import json
import os
import sqlite3
import subprocess
import sys
import tempfile

from macos_owned_gui import window

root = Path.cwd()/'build/macos-acceptance'
cli, gui, ax, stage, out = map(Path, sys.argv[1:])
assert __debug__ and sys.platform == 'darwin' and root == root.resolve() == Path(os.environ['DUNLIN_COMMAND_KEEP'])
assert stage.resolve().parent == root.parent and stage != root
assert (root/'.dunlin-acceptance').read_text() == 'DunlinCopilot-Acceptance-v1\n'
assert not (root/'state/command-server.json').exists()


def command(*args):
    p = subprocess.run([cli, '--desktop-data', state, '--identity', 'local', '--json', *args],
                       stdin=subprocess.DEVNULL, cwd=work, capture_output=True, timeout=20)
    assert p.returncode == 0, (args, p.returncode, p.stderr[:180])
    assert b'PRIVATE_' not in p.stdout + p.stderr
    return json.loads(p.stdout)


def read(file, query):
    with closing(sqlite3.connect(file.as_uri()+'?mode=ro',uri=True)) as db:
        return db.execute(query).fetchall()


def key(n):
    return f'{n:032x}'


with tempfile.TemporaryDirectory(dir=stage, prefix='helper-history-') as temp:
    work = Path(temp)
    state = work/'state'
    state.mkdir(mode=0o700)
    src, dest = (folder/'conversations.sqlite' for folder in (root/'state',state))
    assert read(src, 'SELECT id FROM projects') == [('acceptance',)]
    assert read(src, 'SELECT models,providers FROM configuration_registry') == [('[]','[]')]
    assert read(src, 'SELECT count(*) FROM extension_bindings WHERE enabled<>0') == [(0,)]
    rows = 'SELECT id,model_helper_jobs.state,revision FROM model_helper_jobs JOIN model_helper_plans USING(call) ORDER BY id'
    assert read(src, rows) == []
    with closing(sqlite3.connect(src.as_uri()+'?mode=ro',uri=True)) as base, closing(sqlite3.connect(dest)) as db:
        base.backup(db)
        # 启动时 C 会把正在运行的任务标成未知，把尚未领取的任务撤销。不得重派。
        for i in range(1,67):
            status = {66:'running',65:'queued',64:'failed'}.get(i,'reported')
            db.execute("INSERT INTO model_helper_plans(call,model,revision,config,input,session,effort,state) "
                       "VALUES(?,'fixture',7,'{}','PRIVATE_INPUT','win-pair','','handed_off')", (key(i+100),))
            db.execute("INSERT INTO model_helper_jobs(id,call,sequence,attempt,tokens,effort,state,text,error) "
                       "VALUES(?,?,1,1,256,'',?,'PRIVATE_TEXT','PRIVATE_ERROR')", (key(i),key(i+100),status))
        db.commit()
    with window(gui,ax,work,out) as (run,expect,proc):
        print('WINDOW',proc.pid)
        assert run('front') == '0'
        expect('agents.open','chat.row.win-pair',limit=12)
        assert run('press','chat.row.win-pair') == '0'
        expect('三份验收文件均已成功修改。',limit=12)
        assert run('press','agents.open') == '0'
        expect('agents.dispatch.open',limit=10)
        pages = [command('helper-history')]
        pages.append(command('helper-history',pages[0]['before']))
        assert [len(p['helpers']) for p in pages] == [64,2] and 'before' not in pages[1]
        assert [r['id'] for p in pages for r in p['helpers']] == [key(i) for i in reversed(range(1,67))]
        assert [r['state'] for r in pages[0]['helpers'][:3]] == ['unknown','cancelled','failed']
        assert not command('helper-list')['helpers']
        print('COMMAND', [len(p['helpers']) for p in pages], pages[0]['helpers'][:3])
        snapshot = read(dest,rows)
        expect('agents.helpers.open',limit=5)
        assert run('press','agents.helpers.open') == '0'
        try:
            labels = dict(unknown='结果未知',cancelled='已取消',failed='失败',reported='已回报')
            for index, page in enumerate(pages):
                expected = [r['id']+' · '+r['model']+' · 版本 7 · '+labels[r['state']] for r in page['helpers']]
                view = expect('agents.helpers.refresh',*expected,
                              absent=('PRIVATE_','agents.helpers.run','agents.helpers.cancel'),limit=10)
                assert sum(line in view for line in expected) == len(expected)
                print('PASS exact GUI id, model, revision and state for page',index+1,len(expected))
                if index == 0:
                    assert run('press','agents.helpers.next') == '0'
            assert run('press','agents.helpers.refresh') == '0'
            expect(key(66), '结果未知', 'agents.helpers.next', absent=(key(1)+' · ','PRIVATE_'))
            assert run('focus','agents.helpers.id') == '0'
            assert run('set','agents.helpers.id',key(1)) == '0'
            expect('agents.helpers.id   '+key(1))
            assert run('press','agents.helpers.find') == '0'
            expect(key(1)+' · fixture · 版本 7 · 已回报', absent=(key(66)+' · ','agents.helpers.next','PRIVATE_'))
            assert command('helper-show',key(1))['helper'] == pages[1]['helpers'][-1]
            assert run('focus','agents.helpers.id') == '0'
            assert run('set','agents.helpers.id','e'*32) == '0'
            expect('agents.helpers.id   '+'e'*32)
            assert run('press','agents.helpers.find') == '0'
            expect('无法读取请求', absent=(key(1)+' · ','agents.helpers.next','PRIVATE_'))
            print('PASS exact helper-show and nonexistent id clears stale content')
            assert run('press','agents.helpers.pending') == '0'
            expect('暂无可运行的辅助请求', absent=('PRIVATE_', 'agents.helpers.next'))
            assert run('press','agents.helpers.pending') == '0'
            expect(key(66), 'agents.helpers.next')
            assert command('helper-history') == pages[0] and snapshot == read(dest,rows)
        finally:
            run('press','agents.helpers.close', required=False)
    assert proc.returncode == 0 and snapshot == read(dest,rows)
    assert read(src,rows) == []
    print('PASS refresh and pending filter, no replay, no private text, original empty')
