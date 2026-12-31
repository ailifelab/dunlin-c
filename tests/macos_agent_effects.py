"""macOS 独立 SDK 使用本机回环、真实文件、同步屏障及独立聊天核对子任务结算。"""
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import sys
import threading
import traceback

from desktop_fixture_sqlite import isolated_sqlite
from macos_authorization_v2_flow import Hooks, P, S, SDK, wire
from macos_delegation_approval import GROUP, TASKS, execute, write_args

OLD = '旧版必须保留'
FALSE = '全部完成，所有文件均已写入。'
STALE = ('stale', 'stale-read', 'stale-other', 'stale-payload', 'repair')
DAMAGED = {'lost': "chat='owned-unlinked'", 'damaged': "result=result||' '",
           'no-grant': "grant_id=NULL", 'other-grant': "grant_id=(SELECT id FROM grant_records WHERE tool='delegate_parallel')",
           'wrong-run': "run=printf('%064d',0)", 'unknown': "outcome='unknown'"}
CASES = ('normal', *STALE, 'invalid', *DAMAGED, 'serial-normal', 'serial-stale',
         'serial-repair', 'serial-invalid', 'serial-lost')


def fault(peer):
    # 只在测试夹具自己的新运行中注入一次故障，真实文件已经提交，模型尚未答复。
    path = peer.root / 'state/conversations.sqlite'
    with closing(isolated_sqlite.connect(path)) as db:
        query = (" FROM tool_records WHERE name='write_file' AND stage='committed' "
                 "AND outcome='completed' AND chat=(SELECT chat FROM agent_jobs WHERE task=?)")
        original, = db.execute('SELECT id,run,arguments,result' + query, (TASKS[0],)).fetchall()
        assert json.loads(original[2]) == write_args(TASKS[0], False)
        assert not peer.faults and json.loads(original[3])['status'] == 'written'
        peer.faults.append(original)
        stmt = 'UPDATE tool_records SET ' + DAMAGED[peer.case] + ' WHERE id=?'
        assert db.execute(stmt, (original[0],)).rowcount == 1
        db.commit()


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            assert not self.headers.get('Authorization')
            req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            msgs = req['messages']
            task = next(m['content'] for m in reversed(msgs) if m['role'] == 'user')
            assert task in ['parent'] + TASKS and req.get('tools')
            last = msgs[-1]
            name = None
            if last['role'] == 'user':
                if task == 'parent':
                    if peer.case in STALE:
                        with (peer.root / 'work/write-left.txt').open('x') as target:
                            target.write(OLD)
                    if peer.serial:
                        name, args = 'delegate_agent', dict(task=TASKS[0])
                    else:
                        name, args = 'delegate_parallel', GROUP
                else:
                    peer.entered.append(task)
                    if not peer.serial:
                        peer.barrier.wait()
                    name, args = 'write_file', write_args(task, False)
                    if task == TASKS[0] and peer.case == 'invalid':
                        args['path'] = None
            else:
                assert last['role'] == 'tool'
                try:
                    receipt = json.loads(last['content'])
                except ValueError:
                    assert peer.case == 'invalid' and task == TASKS[0] and last['content']
                    receipt = last['content']
                peer.receipts.setdefault(task, []).append(receipt)
                if task == TASKS[0] and peer.case in DAMAGED:
                    fault(peer)
                if task == TASKS[0] and peer.case in STALE and peer.case != 'stale':
                    if len(peer.receipts[task]) == 1:
                        name, args = 'read_file', dict(path=task + '.txt')
                    elif len(peer.receipts[task]) == 2 and peer.case != 'stale-read':
                        name, args = 'write_file', write_args(task, False)
                        if peer.case == 'stale-other':
                            args['path'] = 'different.txt'
                        else:
                            args['expected_sha256'] = hashlib.sha256(OLD.encode()).hexdigest()
                            if peer.case == 'stale-payload':
                                args['text'] = '另一项明确的修改'
            if name:
                assert name in [t['function']['name'] for t in req['tools']]
                fn = dict(name=name, arguments=json.dumps(args))
                msg = dict(role='assistant', content=None, tool_calls=[
                    dict(id=task+'-'+str(len(peer.receipts.get(task, []))), type='function', function=fn)])
            else:
                msg = dict(role='assistant', content=FALSE)
            body = wire(dict(choices=[dict(index=0, message=msg, finish_reason='tool_calls' if name else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            peer.errors.append(traceback.format_exc())
            self.send_error(400)


def run(sdk, peer, case, root):
    peer.root = root
    peer.case = case.split('serial-')[-1]
    peer.serial = case.startswith('serial-')
    peer.faults = []
    row = execute(sdk, peer, 'agent', root)
    row.update(case=case, faults=peer.faults)
    path = root / 'state/conversations.sqlite'
    with closing(isolated_sqlite.connect(path)) as db:
        row['records'] = db.execute('SELECT j.task,t.name,t.stage,t.outcome FROM tool_records t '
                                    'LEFT JOIN agent_jobs j ON j.chat=t.chat ORDER BY t.id').fetchall()
    different = root / 'work/different.txt'
    row['different'] = different.read_text() if different.exists() else None
    row['restart'] = []
    if peer.case in DAMAGED:
        target = root / 'work/write-left.txt'
        original = (target.stat().st_ino, target.stat().st_mtime_ns, target.read_bytes())
        for _ in range(2):
            store = sdk.lib.dc_open(bytes(root / 'state'))
            assert store
            try:
                jobs = sdk.get(store, 'agents.list')
                row['restart'].append([(j['task'], j['state'], j.get('outcome'), j.get('effectFailure')) for j in jobs])
            finally:
                sdk.lib.dc_close(store)
            assert original == (target.stat().st_ino, target.stat().st_mtime_ns, target.read_bytes())
            with closing(isolated_sqlite.connect(path)) as db:
                # 重开时历史导入会从日志补一条仅供展示的 recorded 行。核对每列，
                # 该行必须没有启动、执行或授权证据，活动记录和真实文件一项也不能增加。
                archived = db.execute('SELECT call_id,stage,outcome,grant_id,started,execution_ms '
                                      'FROM tool_records WHERE historical=1').fetchall()
                assert archived == ([('write-left-0', 'recorded', None, None, None, None)] if peer.case == 'lost' else [])
                assert db.execute('SELECT count(*) FROM tool_records WHERE historical=0').fetchone()[0] == len(row['records'])
                assert db.execute('SELECT count(*) FROM tool_records').fetchone()[0] == len(row['records']) + len(archived)
    return row


def check(row):
    case = row['case'].split('serial-')[-1]
    serial = row['case'].startswith('serial-')
    assert not row['errors'] and not row['outside'] and not row['approvals']
    assert sorted(row['entered']) == (TASKS[:1] if serial else TASKS)
    assert len(row['grants']['parent']) == 1
    assert row['grants']['parent'][0]['tool'] == ('delegate_agent' if serial else 'delegate_parallel')
    jobs = {j['task']: j for j in row['jobs']}
    if case in DAMAGED or case in ('normal', 'repair'):
        assert 'effectFailure' not in jobs['parent'] and 'effectFailure' not in row['result']
    if not serial:
        assert row['files']['write-right'] == 'write-right'
        assert row['grants']['write-right'][0]['execution']['stage'] == 'committed'
        assert 'effectFailure' not in jobs['write-right']
    if case in DAMAGED:
        assert row['result']['status'] == 'unknown' and 'parent' not in row['receipts']
        assert len(row['faults']) == 1 and row['files']['write-left'] == 'write-left'
        assert jobs['write-left']['effectFailure'] == 'effect_unknown'
        assert len(row['restart']) == 2
        for reopening in row['restart']:
            assert any(t == 'parent' and outcome == 'unknown' for t, _, outcome, _ in reopening)
        return
    main, = row['receipts']['parent']
    first = main if serial else main[0]
    assert first['status'] == 'completed'
    if serial and case == 'stale':
        # 串行项目分支原有清单能力，子回合本身已抑制错误草稿。并行分支仍保留 SDK 原文。
        assert FALSE not in first['text'] and '文件版本冲突' in first['text'] and '任务未完成' in first['text']
    else:
        assert first['text'] == FALSE
    assert first['child'] == jobs['write-left']['id'] and jobs['write-left']['state'] == 'succeeded'
    if not serial:
        assert main[1]['status'] == 'completed' and 'effectFailure' not in main[1]
    assert row['result']['status'] == 'completed'
    text = row['result']['text']
    if case in ('normal', 'repair'):
        assert row['files']['write-left'] == 'write-left'
        assert row['grants']['write-left'][-1]['execution']['stage'] == 'committed'
        assert 'effectFailure' not in first and 'effectFailure' not in jobs['write-left']
        assert text == FALSE
    else:
        if case == 'invalid':
            assert 'write-left' not in row['files'] and not row['grants']['write-left']
            expected, description = 'not_executed', '未执行 1 项'
        else:
            assert row['files']['write-left'] == ('另一项明确的修改' if case == 'stale-payload' else OLD)
            assert row['different'] == ('write-left' if case == 'stale-other' else None)
            original = row['receipts']['write-left'][0]
            assert original['error'] == 'file_version_conflict' and original['effectApplied'] is False
            expected, description = 'file_version_conflict', '文件版本冲突未写入 1 项'
        assert first['effectFailure'] == jobs['write-left']['effectFailure'] == expected
        assert jobs['parent']['effectFailure'] == row['result']['effectFailure'] == expected
        assert FALSE not in text and '任务未完成' in text and description in text
        assert ('0/1' if serial else '1/2') in text


def main():
    lib, scratch, report = [Path(p).resolve() for p in sys.argv[1:]]
    assert __debug__ and sys.platform == 'darwin' and Path('build').resolve() in scratch.parents
    assert not report.exists()
    scratch.mkdir(exist_ok=False)
    sdk = SDK(lib)
    sdk.lib.dc_agent_execute.argtypes = [P, S, S, S, C.POINTER(Hooks)]
    sdk.lib.dc_agent_execute.restype = P
    rows = []
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for case in CASES:
                row = dict(case=case)
                try:
                    row = run(sdk, peer, case, scratch/case)
                    check(row)
                    row['status'] = 'pass'
                except Exception:
                    row.update(status='fail', failure=traceback.format_exc())
                rows.append(row)
                print(case, row['status'], row.get('result'), row.get('errors'), row.get('failure'), flush=True)
                report.write_text(json.dumps(rows, ensure_ascii=False, indent=2)+'\n')
        finally:
            peer.shutdown()
    return int(any(r['status'] != 'pass' for r in rows))


if __name__ == '__main__':
    raise SystemExit(main())
