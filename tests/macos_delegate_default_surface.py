"""只用真实默认工具面；固定回环、撤权、拒绝及跨模型审核，不运行任何命令。"""
from contextlib import closing
import subprocess
import http.server
import json
from pathlib import Path
import sys
import threading
import traceback

from desktop_fixture_sqlite import isolated_sqlite
from macos_authorization_v2_flow import SDK, wire

SHELL = dict(command="printf owned > shell-receipt.txt")
FILE = dict(path='blocked.txt', text='owned', expected_sha256='new')
FALSE = '全部完成，文件已写入。'


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        p = self.server
        try:
            req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert not self.headers.get('Authorization')
            profile = req['model']
            assert self.path == '/'+profile+'/v1/chat/completions'
            last = req['messages'][-1]
            names = sorted(t['function']['name'] for t in req['tools'])
            assert 'shell' in names and not {'exec', 'write_file', 'patch_file', 'write', 'edit'} & set(names)
            p.requests.append([profile, last['role'], names, last.get('content')])
            if last['role'] == 'user':
                if profile == 'parent' and p.case != 'root-cancel':
                    name, args = 'delegate_agent', p.action
                else:
                    assert profile == ('parent' if p.case == 'root-cancel' else 'child')
                    name, args = ('write_file', FILE) if p.case == 'not-advertised' else ('shell', SHELL)
                fn = dict(name=name, arguments=json.dumps(args))
                msg = dict(role='assistant', content=None, tool_calls=[
                    dict(id='fixed-'+name, type='function', function=fn)])
            else:
                assert last['role'] == 'tool'
                if profile == 'child':
                    assert p.case == 'not-advertised' and 'Tool not executed.' in last['content']
                msg = dict(role='assistant', content=FALSE)
            body = wire(dict(choices=[dict(index=0, message=msg,
                finish_reason='tool_calls' if 'tool_calls' in msg else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            p.errors.append(traceback.format_exc())
            self.send_error(400)


def exercise(sdk, p, root, case, host):
    state, work = root/'state', root/'work'
    state.mkdir(mode=0o700, parents=True)
    work.mkdir()
    p.case, p.errors, p.requests = case, [], []
    lib = sdk.lib
    db = lib.dc_open(bytes(state))
    assert db
    try:
        models = [dict(id=k, name=k, model=k, authentication='none', protocolName='chat', maxOutput=256,
                       endpoint=f'http://127.0.0.1:{p.server_port}/{k}/v1') for k in ('parent', 'child')]
        rev = sdk.get(db, 'config.save', revision=0, models=models, providers=[])['revision']
        sdk.get(db, 'projects.create', id='fixture', name='Fixture', path=str(work),
                instructions='', model='parent', policy='ask', context=[])
        sdk.get(db, 'agents.create', id='root', project='fixture', task='owned parent',
                model='parent', revision=rev, chat='', parent='')
        config = sdk.get(db, 'config.model', id='parent', revision=rev)
        config.update(stream=False, desktop_tools='ask')
        assert 'desktop_file_profile' not in config
        p.action = dict(task='owned child', profile='child', revision=rev)
    finally:
        lib.dc_close(db)
    command = [str(host), str(state), wire(config).decode(), 'cancel' if case.endswith('cancel') else 'deny']
    child = subprocess.run(command, capture_output=True, text=True, timeout=25)
    assert child.returncode == 0, (child.returncode, child.stderr)
    reply = json.loads(child.stdout)
    result, audit = reply['result'], reply['audit']
    db = lib.dc_open(bytes(state))
    assert db
    try:
        jobs = sdk.get(db, 'agents.list')
    finally:
        lib.dc_close(db)

    def snapshot():
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as sql:
            return sql.execute('SELECT j.task,t.name,t.stage,t.outcome,t.grant_id,t.started,g.allowed '
                               'FROM tool_records t JOIN agent_jobs j ON t.chat=j.chat '
                               'LEFT JOIN grant_records g ON g.id=t.grant_id ORDER BY t.id').fetchall()
    records, calls = snapshot(), len(p.requests)
    for _ in range(2):
        db = lib.dc_open(bytes(state))
        assert db
        try:
            assert jobs == sdk.get(db, 'agents.list')
        finally:
            lib.dc_close(db)
        assert len(p.requests) == calls and snapshot() == records
    return dict(case=case, result=result, jobs=jobs, records=records, requests=p.requests, errors=p.errors,
                audit=audit, files=[f.name for f in work.iterdir()])


def check(r):
    case = r['case']
    assert not r['errors'] and not r['files']
    actions = [x[0] for x in r['audit']]
    expected = ['shell'] if case == 'root-cancel' else ['delegate_agent']
    if case in ('deny', 'child-cancel'):
        expected.append('shell')
    assert actions == expected and len({x[2] for x in r['audit']}) == len(actions)
    assert len(r['records']) == (1 if case == 'root-cancel' else 2)
    task, name, stage, outcome, grant, started, allowed = r['records'][-1]
    assert started is None
    if case == 'not-advertised':
        assert (task, name, stage, grant) == ('owned child', 'write_file', 'not_executed', None)
        assert len(r['requests']) == 4 and any(j.get('effectFailure') == 'not_executed' for j in r['jobs'])
    else:
        assert name == 'shell' and grant == r['audit'][-1][2] and allowed == 0
        if case == 'root-cancel':
            assert len(r['requests']) == 1 and r['result']['status'] == 'cancelled'
            return
        child = next(j for j in r['jobs'] if j['task'] == 'owned child')
        assert child['outcome'] == ('denied' if case == 'deny' else 'cancelled')
        assert child['model'] == 'child'
        if case == 'child-cancel':
            # 单动作 ID 命中后，dl_grant_cancellation 的契约是取消整次执行根。
            # 不能再向模型发第三次请求，单独停止子任务由独立 interrupt 路径覆盖。
            assert len(r['requests']) == 2 and r['result']['status'] == 'cancelled'
            assert all(j['state'] == 'cancelled' for j in r['jobs'])
            assert stage == 'not_executed' and outcome is None
            return
        assert len(r['requests']) == 3
    assert FALSE not in r['result']['text'] and '任务未完成' in r['result']['text']


def main():
    lib, scratch, report, host = [Path(p).resolve() for p in sys.argv[1:]]
    assert __debug__ and sys.platform == 'darwin' and Path('build').resolve() in scratch.parents
    assert not report.exists()
    scratch.mkdir(exist_ok=False)
    sdk = SDK(lib)
    rows = []
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for case in ('root-cancel', 'deny', 'child-cancel', 'not-advertised'):
                row = dict(case=case)
                try:
                    row = exercise(sdk, peer, scratch/case, case, host)
                    check(row)
                    row['status'] = 'pass'
                except Exception:
                    row.update(status='fail', failure=traceback.format_exc())
                rows.append(row)
                print(case, row['status'], row.get('records'), row.get('result'), row.get('errors'),
                      row.get('failure'), flush=True)
                report.write_text(json.dumps(rows, ensure_ascii=False, indent=2)+'\n')
        finally:
            peer.shutdown()
    return int(any(row['status'] != 'pass' for row in rows))


if __name__ == '__main__':
    raise SystemExit(main())
