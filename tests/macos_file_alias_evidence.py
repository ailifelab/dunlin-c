"""从 macOS 真实 dsh-rc3 工具声明取证，核对路径、逐动作授权、落盘与完成反馈。"""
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
from macos_delegation_approval import GROUP, TASKS, execute
from macos_plan_evidence import plan
import macos_task_continuity as turn


OLD, NEW = 'a isolated fixture', 'a replaced fixture'
TARGET = 'a.txt'
DRAFT = '所有约定事项均已完成。'
DIGEST = hashlib.sha256(OLD.encode()).hexdigest()
# 工具声明来自实际模型请求。不同名字的路径字段不能回退或互相替代。
PATHS = dict(read='file_path', write='file_path', edit='file_path',
             read_file='path', write_file='path', patch_file='path')


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        p = self.server
        try:
            assert not self.headers.get('Authorization')
            req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            messages = req['messages']
            # 复核提示可以追加在真正目标之后，不属于另一项用户任务。
            who = next(m['content'] for m in reversed(messages)
                       if m['role'] == 'user' and m['content'] in p.scripts)
            assert who in p.scripts
            calls = p.log[who]
            i = len(calls)
            assert i < len(p.scripts[who]), (who, i)
            step = p.scripts[who][i]
            functions = {f['function']['name']: f['function']['parameters'] for f in req['tools']}
            if not calls:
                if who == 'parent':
                    # 只在刚建成的隔离项目准备两个同内容文件，用于检验路径差异。
                    for file in ('write-left.txt', 'other.txt'):
                        with (p.root/'work'/file).open('x') as out:
                            out.write(OLD)
                elif who in TASKS:
                    p.entered.append(who)
                    if p.parallel:
                        p.barrier.wait()
                elif any(isinstance(s, tuple) and s[1].get('file_path') == 'other.txt'
                         for s in p.scripts[who]):
                    with (p.root/'work/other.txt').open('x') as out:
                        out.write(OLD)
                p.surface[who] = {k: v for k, v in functions.items() if k in PATHS}
            last = messages[-1]
            if last['role'] == 'tool' and who == 'parent':
                p.receipts.setdefault(who, []).append(json.loads(last['content']))
            calls.append((last['role'], step))
            if isinstance(step, tuple):
                name, args = step
                schema = functions[name]
                if name in PATHS:
                    key = PATHS[name]
                    other = 'file_path' if key == 'path' else 'path'
                    assert key in schema['required'] and other not in schema['properties']
                    assert set(schema['required']) <= set(args) <= set(schema['properties'])
                fn = dict(name=name, arguments=json.dumps(args, ensure_ascii=False))
                msg = dict(role='assistant', content=None, tool_calls=[
                    dict(id='fixed-'+str(i), type='function', function=fn)])
            else:
                msg = dict(role='assistant', content=step)
            body = wire(dict(choices=[dict(index=0, message=msg,
                         finish_reason='tool_calls' if 'tool_calls' in msg else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            p.errors.append(traceback.format_exc())
            self.send_error(400)


def records(root):
    with closing(isolated_sqlite.connect(root/'state/conversations.sqlite')) as db:
        rows = db.execute("SELECT j.task,t.name,t.arguments,t.result,t.stage,t.outcome,t.grant_id,g.allowed "
                          "FROM tool_records t LEFT JOIN agent_jobs j ON t.chat=j.chat "
                          "LEFT JOIN grant_records g ON g.id=t.grant_id AND g.chat=t.chat AND g.tool=t.name "
                          "AND g.args=t.arguments ORDER BY t.id").fetchall()
    result = []
    for task, name, args, body, stage, outcome, grant, allowed in rows:
        try:
            body = json.loads(body)
        except ValueError:
            pass
        result.append(dict(task=task, tool=name, args=json.loads(args), receipt=body,
                           stage=stage, outcome=outcome, grant=grant, allowed=allowed))
    return result


def read_cases():
    for family in ('read', 'read_file'):
        for mark, literal, expected in (
            ('ascii', ' absent.txt ', True), ('cn', '：absent.txt，', True),
            ('quote', '“absent.txt”', True), ('bracket', '【absent.txt】', True),
            ('period', '、absent.txt。', True), ('suffix', ' absent.txt.bak ', False),
            ('directory', ' dir/absent.txt ', False), ('han', ' 甲absent.txt，', False)):
            goal = '核对' + literal + '并检查 b.txt。'
            labels = ['核对' + literal, '检查 b.txt']
            first = (family, {PATHS[family]: 'absent.txt'})
            answer = DRAFT if expected else '已核对 b.txt，未读取到其他样本。'
            yield family+'-'+mark, goal, labels, [first, turn.SECOND], answer, expected
        for latter in ('read', 'read_file'):
            path = 'receipt.txt'
            steps = [(family, {PATHS[family]: path}), turn.WRITE, (latter, {PATHS[latter]: path})]
            yield family+'-fix-'+latter, '检查 receipt.txt 缺失则创建后复读。', ['检查 receipt.txt', '复核'], steps, DRAFT, False


def changes(name, field, path):
    before = dict(file_path=path, expected_sha256='0'*64)
    if name == 'write':
        before.update(content=NEW)
    else:
        before.update(old_string='isolated', new_string='replaced', replace_all=False)
    after = dict(before, expected_sha256=DIGEST)
    if field:
        after[field] = dict(file_path='other.txt', content='alternative', new_string='changed',
                            old_string='a isolated', replace_all=True)[field]
    text = after['content'] if name == 'write' else OLD.replace(after['old_string'], after['new_string'])
    return [(name, before), ('read_file', dict(path=path)), (name, after)], text


def scripts(p, mapping):
    p.scripts = mapping
    p.log = {key: [] for key in mapping}
    p.surface = {}


def direct(sdk, p, key, goal, labels, tools, answer, fail, row):
    steps = [plan(labels, 0)] + tools + [plan(labels, 2), answer]
    # 为旧版错误地要求复核的情况保留一次应答，实际请求数仍按预期严格断言。
    scripts(p, {goal: steps + [answer]})
    turn.QUESTION, turn.STEPS[key] = goal, steps
    row.update(turn.exercise(sdk, p, p.root, key))
    row['records'] = records(p.root)
    assert not row['errors'] and not row['approvals'] and row['questions'] == [goal]
    assert len(p.log[goal]) == len(steps)+int(fail) and row['reopened'] == int(fail)
    result = row['result']
    if fail:
        assert result['status'] == 'failed' and '任务未完成' in result['text'] and DRAFT not in result['text']
    else:
        assert result['status'] == 'completed' and answer in result['text'] and row['storedAnswer'] == result['text']
    return [r for r in row['records'] if r['tool'] != 'todo_write']


def read_check(sdk, p, row, key, goal, labels, tools, answer, fail):
    recs = direct(sdk, p, key, goal, labels, tools, answer, fail, row)
    assert [(r['tool'], r['args']) for r in recs] == tools
    assert [r['outcome'] for r in recs] == ['failed']+['completed']*(len(recs)-1)
    assert all(r['stage'] == 'committed' for r in recs)
    if fail:
        assert '读取 absent.txt 失败' in row['result']['text']
    if len(tools) == 3:
        assert row['file'] == 'isolated receipt' and recs[1]['allowed'] == 1 and len(row['grants']) == 1
    else:
        assert row['file'] is None and not row['grants']


def change_check(sdk, p, row, key, mode, name, field):
    path = TARGET if mode == 'direct' else 'write-left.txt'
    steps, text = changes(name, field, path)
    fail = bool(field)
    if mode == 'direct':
        recs = direct(sdk, p, key, '修改 a.txt 后核对。', ['修改 a.txt', '核对结果'], steps, DRAFT, fail, row)
        assert '直接文件写入 1 次 '+steps[-1][1]['file_path']+'，' in row['result']['text']
        assert ('文件版本冲突' in row['result']['text']) == fail
    else:
        p.parallel = mode == 'parallel'
        delegation = ('delegate_parallel', GROUP) if p.parallel else ('delegate_agent', dict(task=TASKS[0]))
        mapping = {'parent': [delegation, DRAFT], TASKS[0]: steps+[DRAFT]}
        if p.parallel:
            mapping[TASKS[1]] = [('write', dict(file_path='write-right.txt', content='right', expected_sha256='new')), DRAFT]
        scripts(p, mapping)
        row.update(execute(sdk, p, 'agent', p.root), case=key)
        row['records'] = records(p.root)
        recs = [r for r in row['records'] if r['task'] == TASKS[0]]
        assert not row['errors'] and not row['outside'] and not row['approvals']
        assert sorted(row['entered']) == (TASKS if p.parallel else TASKS[:1])
        assert {k: len(v) for k, v in p.log.items()} == {k: len(v) for k, v in mapping.items()}
        jobs = {j['task']: j for j in row['jobs']}
        parent, = row['receipts']['parent']
        if p.parallel:
            assert row['files'][TASKS[1]] == 'right' and 'effectFailure' not in parent[1]
            parent = parent[0]
        assert parent['status'] == 'completed' and parent['child'] == jobs[TASKS[0]]['id']
        expected = 'file_version_conflict' if fail else None
        for obj in (row['result'], parent, jobs['parent'], jobs[TASKS[0]]):
            assert obj.get('effectFailure') == expected
        assert row['result']['status'] == 'completed'
        if fail:
            assert DRAFT not in row['result']['text'] and '任务未完成' in row['result']['text']
            assert '文件版本冲突' in row['result']['text']
        else:
            assert row['result']['text'] == DRAFT
    assert [(r['tool'], r['args']) for r in recs] == steps
    a, read, b = recs
    assert all(r['stage'] == 'committed' for r in recs)
    assert a['outcome'] == 'execution_failed' and a['receipt']['error'] == 'file_version_conflict'
    assert a['receipt']['effectApplied'] is False and a['receipt']['path'] == path
    assert a['allowed'] == b['allowed'] == 1 and a['grant'] != b['grant'] and read['grant'] is None
    assert read['outcome'] == b['outcome'] == 'completed'
    assert read['receipt']['sha256'] == b['args']['expected_sha256'] == DIGEST
    assert b['receipt']['status'] == 'written' and b['receipt']['path'] == b['args']['file_path']
    assert b['receipt']['sha256'] == hashlib.sha256(text.encode()).hexdigest()
    assert (p.root/'work'/path).read_text() == (OLD if field == 'file_path' else text)
    assert (p.root/'work'/b['args']['file_path']).read_text() == text


def main():
    lib, scratch, report = [Path(p).resolve() for p in sys.argv[1:]]
    assert __debug__ and sys.platform == 'darwin' and Path('build').resolve() in scratch.parents
    assert not report.exists()
    scratch.mkdir()
    sdk = SDK(lib)
    sdk.lib.dc_open_chat_worker.argtypes = [P, S]
    sdk.lib.dc_open_chat_worker.restype = P
    sdk.lib.dc_run_with_secret.argtypes = [P, S, S, S, C.POINTER(Hooks), S]
    sdk.lib.dc_run_with_secret.restype = P
    sdk.lib.dc_agent_execute.argtypes = [P, S, S, S, C.POINTER(Hooks)]
    sdk.lib.dc_agent_execute.restype = P
    cases = [(read_check, args) for args in read_cases()]
    for mode in ('direct', 'serial', 'parallel'):
        for name, fields in (('write', ['content']), ('edit', ['new_string', 'old_string', 'replace_all'])):
            for field in (None, 'file_path', *fields):
                key = '-'.join([mode, name, field or 'repair'])
                cases.append((change_check, (key, mode, name, field)))
    rows = []
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for check, args in cases:
                peer.root = scratch/args[0]
                row = dict(case=args[0])
                try:
                    check(sdk, peer, row, *args)
                    row['status'] = 'pass'
                except Exception:
                    row.update(status='fail', failure=traceback.format_exc())
                row.update(requests=peer.log, surface=peer.surface)
                rows.append(row)
                print(row['case'], row['status'], row.get('failure', '').splitlines()[-2:-1], flush=True)
                report.write_text(json.dumps(rows, ensure_ascii=False, indent=2)+'\n')
        finally:
            peer.shutdown()
    return int(any(row['status'] != 'pass' for row in rows))


if __name__ == '__main__':
    raise SystemExit(main())
