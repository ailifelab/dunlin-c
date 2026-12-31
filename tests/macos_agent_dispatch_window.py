"""复用专门的 macOS 验收目录，核对协作面板与签名 Command。仅允许空队列的投递操作。"""
from contextlib import closing
from pathlib import Path
import hashlib
import json
import os
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import subprocess
import sys

from macos_acceptance_project import ROOT, check_root
from macos_owned_gui import window

cli, lib, gui, ax, root, out = map(Path, sys.argv[1:7])
assert __debug__ and sys.platform == 'darwin' and root == ROOT and str(ROOT) == os.environ['DUNLIN_COMMAND_KEEP']
check_root(root)
state = root / 'state'
settings = (state / 'settings.json').read_bytes()


def check_empty():
    uri = (state / 'conversations.sqlite').as_uri() + '?mode=ro'
    with closing(sqlite3.connect(uri, uri=True)) as db:
        assert db.execute('select id from projects').fetchall() == [('acceptance',)]
        assert not db.execute('select 1 from agent_settlement_reports where sequence is null').fetchone()
        assert not db.execute("select 1 from agent_jobs where state in ('running','queued','waiting','cancel_requested')").fetchone()
        tables = ('agent_jobs','agent_settlement_reports','tool_records','chats','compact_memory')
        return {t: hashlib.sha256(repr(db.execute('SELECT * FROM '+t+' ORDER BY 1,2,3').fetchall()).encode()).hexdigest()
                for t in tables}


def command(*args):
    result = subprocess.run([cli, '--desktop-data', state, '--identity', 'local', '--json', *args],
                            stdin=subprocess.DEVNULL, capture_output=True, cwd=root, timeout=20)
    assert result.returncode == 0, (args,result.stderr[:190])
    return json.loads(result.stdout)


before = check_empty()
assert command('agent-native')['jobs'] == command('agent-native','acceptance')['jobs'] == []
tasks = command('agent-tasks','acceptance')
assert tasks['pageCount'] == len(tasks['jobs'])
jobs = {j['task']:j for j in tasks['jobs'] if j['task'].startswith(('win-pair · ', 'win-same · ', 'win-partial · '))}
assert len(jobs)==9
print('COMMAND',tasks['pageCount'],'native pending 0',[(name,j['state'],j.get('failureReason'),j.get('effectFailure')) for name,j in jobs.items()])
try:
    with window(gui,ax,root,out) as (run,expect,proc):
        assert run('front')=='0'
        expect('chat.row.win-pair','agents.open')
        assert run('press','chat.row.win-pair')=='0'
        expect('chat.send','agents.open','三份验收文件均已成功修改。')
        assert run('press','agents.open')=='0'
        screen=expect('agents.dispatch.open','最多并发 2 项',*jobs.keys())
        print('PANEL',proc.pid,'all nine visible')
        assert run('press','agents.dispatch.open')=='0'
        try:
            expect('暂无待自动派发的任务','agents.dispatch.review','agents.dispatch.project')
            assert run('press','agents.dispatch.project')=='0'
            expect('暂无待自动派发的任务','agents.dispatch.count')
            assert run('press','agents.dispatch.refresh')=='0'
            expect('暂无待自动派发的任务','agents.dispatch.review')
            assert run('press','agents.dispatch.review')=='0'
            expect('agents.dispatch.confirm','agents.dispatch.cancel','所有项目')
            assert run('press','agents.dispatch.cancel')=='0'
            expect('agents.dispatch.review',absent=('agents.dispatch.confirm','agents.dispatch.result'))
            assert before == check_empty()
            print('PASS read native queue, project filter, refresh and cancel, no state change')
            # 无人、无模型、无待送达回报的专用项目。两次显式提交都应返回零。
            for iteration in range(2):
                assert run('press','agents.dispatch.review')=='0'
                expect('agents.dispatch.confirm','确认投递所有项目的待送回报',absent=('agents.dispatch.result',))
                assert before==check_empty() and not command('agent-native')['jobs']
                assert run('press','agents.dispatch.confirm')=='0'
                screen=expect('agents.dispatch.result','已送达 0 份回报','暂无待自动派发的任务',absent=('agents.dispatch.confirm',))
                assert before==check_empty()
                print('PASS round',iteration+1,[r for r in screen.splitlines() if 'agents.dispatch.result' in r])
        finally:
            run('press','agents.dispatch.close',required=False)
            expect('agents.dispatch.open',absent=('agents.dispatch.close',),limit=6)
    assert proc.returncode==0 and before==check_empty()
    print('PASS no replay, unchanged five tables',before)
finally:
    check_root(root)
    assert (state/'settings.json').read_bytes()==settings
