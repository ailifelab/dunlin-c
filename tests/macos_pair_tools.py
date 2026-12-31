"""通过 swarm_fixture.py 的离线模型验证 macOS 项目并行委派与文件权限。"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import unittest

if sys.platform != 'darwin' or not __debug__:
    raise SystemExit('需要启用断言的 macOS 测试环境')
lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_agent_execute', [P, S, S, S, P], P),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result

Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancelled', Cancel)]


def encode(obj):
    return json.dumps(obj).encode()


def take(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def call(key, name, **args):
    fn = dict(name=name, arguments=json.dumps(args))
    return dict(role='assistant', content=None, tool_calls=[dict(id=key, type='function', function=fn)])


class Model(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        try:
            message = self.server.respond(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        except Exception as error:
            # 传回主线程，避免夹具异常被当作可重试的网络错误。
            self.server.errors.append(error)
            self.send_error(400)
            return
        finish = 'tool_calls' if 'tool_calls' in message else 'stop'
        body = encode(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Pair(unittest.TestCase):
    def test_text(self):
        self.exercise('text')

    def test_text_deny_pair(self):
        self.exercise('text-deny-pair')

    def test_separate(self):
        self.exercise('separate', dsh=False)

    def test_separate_dsh(self):
        self.exercise('separate', dsh=True)

    def test_conflict(self):
        self.exercise('conflict')

    def test_forbidden(self):
        self.exercise('forbidden', dsh=False)

    def test_deny_write(self):
        self.exercise('deny-write')

    def test_deny_pair(self):
        self.exercise('deny-pair')

    def exercise(self, case, dsh=True):
        build = Path(__file__).resolve().parents[1]/'build'
        root = Path(os.environ.get('DUNLIN_PAIR_TOOLS', build/'tool1')).resolve()
        assert build.resolve() in root.parents
        root.mkdir(parents=True, exist_ok=True)
        folder = tempfile.TemporaryDirectory(prefix='pair-', dir=root)
        self.addCleanup(folder.cleanup)
        tmp = Path(folder.name)
        work, state = tmp/'work', tmp/'state'
        work.mkdir()
        state.mkdir(mode=0o700)
        tasks = ['left', 'right']
        paths = ['shared.txt'] * 2 if case == 'conflict' else ['left.txt', 'right.txt']
        text_only = case.startswith('text')
        deny_pair = case.endswith('deny-pair')
        initial = ['原始内容：'+path for path in paths]
        for path, content in zip(paths, initial):
            (work/path).write_text(content)
        barrier = threading.Barrier(2, timeout=6)
        approvals, reads, visits, receipts, snapshots = [], [], [], [], []
        mutations = ['write_file', 'patch_file']
        allowed = {'read_file', 'list_files', 'read', 'glob', 'grep', *mutations}
        if dsh:
            allowed.update({'write', 'edit'})
        if text_only:
            allowed.clear()
        forbidden = {'shell', 'exec', 'host_exec', 'delegate_agent', 'delegate_parallel', 'workflow'}
        outcomes = {}
        server = http.server.HTTPServer(('127.0.0.1', 0), Model)
        self.addCleanup(server.server_close)
        server.errors = []

        def respond(request):
            messages = request['messages']
            task = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
            last = messages[-1]
            names = [t['function']['name'] for t in request.get('tools', [])]
            tools = set(names)
            if task == 'parent':
                if last['role'] == 'user':
                    assert 'delegate_parallel' in tools, tools
                    args = dict(tasks=tasks)
                    if not text_only:
                        args['tools'] = 'project'
                    return call('pair', 'delegate_parallel', **args)
                assert last['tool_call_id'] == 'pair', last
                receipts.append(last['content'])
                return dict(role='assistant', content='parent finished')

            i = tasks.index(task)
            path = paths[i]
            # 每轮都检查，防止读取或写入回执之后恢复父任务的命令、嵌套委派等权限。
            assert not tools & forbidden, (task, tools & forbidden)
            assert tools == allowed and len(names) == len(allowed), (
                task, dsh, '缺少', allowed-tools, '额外', tools-allowed, names)
            if last['role'] == 'user':
                visits.append(task)
                if text_only:
                    barrier.wait()
                    return dict(role='assistant', content=task)
                if case == 'forbidden':
                    # 即使模型主动提出未公布的工具，也必须在派发和审批前拦截。
                    if i == 0:
                        return call('blocked-left', 'shell', command='printf PAIR_UNEXPECTED')
                    return call('blocked-right', 'delegate_agent', task='nested')
                return call('read-'+task, 'read_file', path=path)

            if case == 'forbidden':
                assert last['role'] == 'tool' and last['tool_call_id'] == 'blocked-'+task, last
                assert last['content'].startswith('Tool not executed.'), last
                assert task not in outcomes
                outcomes[task] = 'blocked'
                return dict(role='assistant', content=task+' blocked')
            receipt = json.loads(last['content'])
            assert receipt['path'] == path, receipt
            if last['tool_call_id'] == 'read-'+task:
                assert receipt['sha256'] == digest(initial[i]) and receipt['text'] == initial[i], receipt
                reads.append(task)
                # 只有两份真实读取回执均到达后才允许提出写入，冲突双方使用相同旧摘要。
                barrier.wait()
                change = dict(text=task) if i == 0 else dict(old_text=initial[i], new_text=task)
                return call('edit-'+task, mutations[i], path=path,
                            expected_sha256=receipt['sha256'], **change)
            assert last['tool_call_id'] == 'edit-'+task and task not in outcomes, last
            if receipt.get('error'):
                assert case == 'conflict' and receipt['error'] == 'file_version_conflict', receipt
                assert receipt['reason'] == 'digest_mismatch' and receipt['effectApplied'] is False, receipt
                outcomes[task] = 'conflict'
            else:
                assert receipt['status'] == 'written' and receipt['sha256'] == digest(task), receipt
                outcomes[task] = 'written'
            return dict(role='assistant', content=task+' '+outcomes[task])

        server.respond = respond

        origin=[]
        stream=[]
        approval_sources=[]
        @Event
        def event(_, name, data):
            if name in (b'agent.children',b'agent.children.states'):
                stream.append(data.decode())
            if name == b'agent.approval':
                origin.append(json.loads(data))
            if name == b'agent.children':
                snapshots.append(json.loads(data))

        @Approve
        def approve(_, name, raw):
            tool, args = name.decode(), json.loads(raw)
            approvals.append((tool, args))
            if tool in mutations:
                approval_sources.append((tool,origin[-1] if origin else None))
            if tool == 'delegate_agent':
                return int(args.get('task') in tasks and not (deny_pair and args['task'] == 'right'))
            if tool not in mutations or deny_pair or text_only or case == 'forbidden':
                return 0
            i = mutations.index(tool)
            return int(args.get('path') == paths[i] and args.get('expected_sha256') == digest(initial[i])
                       and not (case == 'deny-write' and i == 0))

        hooks = Hooks(None, event, approve, Cancel(lambda _: 0))
        db = lib.dc_open(os.fsencode(state))
        assert db
        self.addCleanup(lib.dc_close, db)

        def ok(op, **kw):
            reply = take(lib.dc_workspace_request(db, encode(dict(op=op, **kw))))
            assert reply['ok'], reply
            return reply.get('data')

        model = dict(id='a', name='Agent A', endpoint=f'http://127.0.0.1:{server.server_port}/v1',
                     model='owned-a', protocolName='chat', maxOutput=256, authentication='none')
        revision = ok('config.save', revision=0, models=[model], providers=[])['revision']
        ok('projects.create', id='project', name='project', path=str(work), instructions='',
           model='a', policy='ask', context=[])
        ok('agents.create', id='parent', project='project', model='a', task='parent',
           revision=revision, chat='', parent='')
        cfg = ok('config.model', id='a', revision=revision)
        cfg.update(stream=False, desktop_tools='ask')
        # 关闭时必须省略该字段，空字符串会触发配置错误。
        if dsh:
            cfg['desktop_file_profile'] = 'dsh-rc3'
        else:
            cfg.pop('desktop_file_profile', None)
        result = take(lib.dc_agent_execute(db, b'parent', encode(cfg), b'', C.byref(hooks)))
        if server.errors:
            raise server.errors[0]
        jobs = ok('agents.list')
        children = [j for j in jobs if j['parent'] == 'parent']
        assert [(n, a.get('task')) for n, a in approvals[:2]] == [
            ('delegate_agent', t) for t in tasks], (result, approvals, receipts)
        files = [(work/path).read_text() for path in paths]
        if deny_pair:
            assert result['status'] == 'denied' and not children and not visits, (result, children, visits)
            assert len(approvals) == 2 and files == initial
            return
        assert result['status'] == 'completed' and len(receipts) == 1, (result, receipts)
        assert sorted(visits) == tasks and len(children) == 2, (visits, children)
        assert any(s['running'] == 2 for s in snapshots), snapshots
        entries = json.loads(receipts[0])
        assert len(entries) == 2 and {e['child'] for e in entries} == {j['id'] for j in children}, entries
        if text_only:
            assert [e['text'] for e in entries] == tasks and len(approvals) == 2
            assert files == initial
            return
        if case == 'forbidden':
            assert len(jobs) == 3 and len(approvals) == 2 and files == initial, (jobs, approvals)
            assert outcomes == {t: 'blocked' for t in tasks}, outcomes
            assert [e['text'] for e in entries] == [t+' blocked' for t in tasks], entries
            return
        assert len(approval_sources)==2
        for tool,source in approval_sources:
            assert source and source['task']==tasks[mutations.index(tool)],approval_sources
            assert source['job'] in {j['id'] for j in children}
        if case=='separate' and not dsh:
            (root/'tool-stream.jsonl').write_text('\n'.join(stream)+'\n')
        assert sorted(reads) == tasks and sorted(n for n, _ in approvals[2:]) == sorted(mutations), approvals
        for name, args in approvals[2:]:
            i = mutations.index(name)
            assert args['path'] == paths[i] and args['expected_sha256'] == digest(initial[i]), args
        if case == 'deny-write':
            assert files == [initial[0], 'right'] and outcomes == {'right': 'written'}, (files, outcomes)
            assert [e['status'] for e in entries] == ['denied', 'completed'], entries
            return
        assert all(j['state'] == 'succeeded' for j in children), children
        assert [e['text'] for e in entries] == [t+' '+outcomes[t] for t in tasks], entries
        if case == 'conflict':
            # 不预设哪个线程胜出，落盘内容必须与唯一成功的回执相符。
            assert sorted(outcomes.values()) == ['conflict', 'written'], outcomes
            assert files[0] in tasks and outcomes[files[0]] == 'written', files
        else:
            assert files == tasks and all(v == 'written' for v in outcomes.values()), (files, outcomes)


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
