"""在 macOS 独立运行签名 Command，核对回环 HTTP、SQLite、真实文件与终端回执。"""
from contextlib import closing, contextmanager, nullcontext
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time
import traceback

from cli_desktop_controls import cli, data, encode, running_owner, sdk
from desktop_fixture_sqlite import isolated_sqlite


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def tool(identifier, name, **fields):
    return dict(role='assistant', content=None, tool_calls=[
        dict(id=identifier, type='function', function=dict(name=name, arguments=json.dumps(fields, ensure_ascii=False)))])


def answer(content):
    return dict(role='assistant', content=content)


def message_price(messages):
    # 对同一份待发消息复用 C 的文本估计器。提供商未回报 usage，工具定义不计入此处。
    sdk.dunlin_json_parse.argtypes, sdk.dunlin_json_parse.restype = [C.c_char_p, C.c_size_t], C.c_void_p
    sdk.dc_context_text_tokens.argtypes, sdk.dc_context_text_tokens.restype = [C.c_void_p], C.c_size_t
    sdk.json_object_put.argtypes, sdk.json_object_put.restype = [C.c_void_p], C.c_int
    raw = encode(messages)
    value = sdk.dunlin_json_parse(raw, len(raw))
    assert value
    try:
        return sdk.dc_context_text_tokens(value)
    finally:
        sdk.json_object_put(value)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        case = self.server.test
        try:
            assert self.path == '/v1/chat/completions' and self.headers.get('Authorization') is None
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert body['model'] == 'local'
            messages = body['messages']
            current = messages[-1]
            tools = {a['function']['name']: a['function'] for a in body.get('tools', [])}
            if (current.get('content') or '').startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
                assert not tools
                case.summaries.append(len(encode(body)))
                message = answer('{"facts":[]}')
            elif messages[0]['content'].startswith('DUNLIN_AUTHORIZATION_REVIEW_V2'):
                assert not tools and not body.get('tool_choice')
                source = json.loads(current['content'])
                case.reviews.append(source)
                message = case.resolve(source)
            else:
                case.requests.append(dict(size=len(encode(body)), tools=sorted(tools), role=current['role']))
                message = case.respond(messages, tools)
            if not isinstance(message, dict):
                if message == 'disconnect':
                    self.close_connection = True
                    return
                assert message in (400, 429, 503)
                self.send_error(message)
                return
            reason = 'tool_calls' if message.get('tool_calls') else 'stop'
            if body.get('stream'):
                for i, item in enumerate(message.get('tool_calls', [])):
                    item['index'] = i
                first = encode(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
                last = encode(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
                raw = b'data: ' + first + b'\n\ndata: ' + last + b'\n\ndata: [DONE]\n\n'
                mime = 'text/event-stream'
            else:
                raw = encode(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
                mime = 'application/json'
            self.send_response(200)
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except (ConnectionResetError, BrokenPipeError):
            if not case.stopping:
                case.errors.append(traceback.format_exc())
        except Exception:
            case.errors.append(traceback.format_exc())
            print(case.errors[-1], flush=True)
            self.send_error(400)


class Command:
    def __init__(self, base, port, budget, retry):
        self.base = base
        self.budget = budget
        self.state, self.work, self.readonly = [base / name for name in ('state', 'project', 'readonly')]
        for folder in (self.state, self.work, self.readonly):
            folder.mkdir(mode=0o700)
        self.argv = [cli, '--desktop-data', str(self.state), '--identity', 'local', '--json']
        self.requests, self.summaries, self.reviews, self.errors, self.stopping = [], [], [], [], False
        self.resolve = None
        self.call('identity-init')
        catalog, store = sdk.dc_identity_open(os.fsencode(self.state)), sdk.dc_open(os.fsencode(self.state))
        assert catalog and store

        def request(op, **fields):
            return data(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))

        try:
            route = dict(endpoint=f'http://127.0.0.1:{port}/v1', protocolName='chat', authentication='none')
            provider = dict(route, id='fixture', name='Fixture', routeID='loop')
            if retry is not None:
                provider.update(retryPolicy=retry)
            model = dict(route, id='model', name='Local', model='local', providerID='fixture',
                         contextLimit=65536, contextBudget=budget, maxOutput=256)
            assert request('config.save', providers=[provider], models=[model], revision=0)['revision'] == 1
            for project, path, policy in [('project', self.work, 'ask'), ('readonly', self.readonly, 'readOnly')]:
                request('projects.create', id=project, name=project, path=str(path), model='model',
                        policy=policy, instructions='', context=[])
                for mode in ('request', 'agent'):
                    chat = project + '-' + mode
                    assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(path))
                    request('chats.update', id=chat, field='model', value='model')
                    request('chats.update', id=chat, field='project', value=project)
                    request('permissions.set', chat=chat, mode=mode)
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)
        (self.state / 'settings.json').write_text(json.dumps(dict(context=dict(
            automatic=True, strategy='semantic', retainTurns=2, threshold=0.25, summaryOutput=256))))

    def call(self, *args, code=0, body=b''):
        p = subprocess.run([*self.argv, *args], input=body, cwd=self.base, capture_output=True, timeout=15)
        assert p.returncode == code, (args, p.returncode, p.stderr[:320], p.stdout[:500])
        assert b'127.0.0.1' not in p.stdout + p.stderr
        if p.stdout:
            return json.loads(p.stdout)

    def owner(self):
        return running_owner(self.base, self.state)

    def follow(self, token, question, chat='project-agent', manual=False):
        argv = ['--terminal-approval' if manual else '--chat-permissions', 'followup', chat, token, question]
        if manual:
            argv.append('ask')
        return self.call(*argv)['data']['id']

    def wait(self, task, states=('completed', 'cancelled', 'failed', 'unknown', 'interrupted',
                                 'waiting_approval', 'waiting_budget'), timeout=60):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            row = self.call('status', task)['data']
            if row['state'] in states:
                print('STATE', row['state'], str(row.get('text', ''))[:800], row.get('diagnostic', {}), flush=True)
                return row
            time.sleep(.08)
        raise AssertionError(row)

    def query(self, sql, *params):
        uri = (self.state / 'conversations.sqlite').as_uri() + '?mode=ro'
        with closing(isolated_sqlite.connect(uri, uri=True)) as db:
            return db.execute(sql, params).fetchall()

    def read(self, op, **fields):
        return data(sdk.dc_read_view(os.fsencode(self.state), encode(dict(op=op, **fields))))


@contextmanager
def scratch(build, name):
    target = os.environ.get('DUNLIN_COMMAND_KEEP')
    if target:
        path = Path(target).resolve()
        assert build.resolve() in path.parents and path.parent.is_dir()
        path.mkdir(mode=0o700)
        yield path
    else:
        with tempfile.TemporaryDirectory(dir=build, prefix='command-' + name + '-') as temp:
            yield Path(temp)


@contextmanager
def project(name, budget=32768, retry=None, peer=Peer, factory=None):
    if not __debug__ or sys.platform != 'darwin':
        raise SystemExit('仅限启用断言的 macOS 主机')
    os.umask(0o077)
    build = Path(__file__).resolve().parents[1] / 'build'
    assert Path(cli).resolve(strict=True).name == 'dunlin'
    subprocess.run(['codesign', '--verify', '--strict', cli], check=True)
    previous = os.environ.copy()
    try:
        root = nullcontext(Path(os.environ['DUNLIN_COMMAND_KEEP'])) if factory else scratch(build, name)
        with root as base:
            home = base / 'isolated'
            home.mkdir(mode=0o700, exist_ok=factory is not None)
            os.environ.update(HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_CONFIG_HOME=str(home),
                              XDG_DATA_HOME=str(home), XDG_CACHE_HOME=str(home), TMPDIR=str(base) + '/',
                              NO_PROXY='127.0.0.1,localhost', no_proxy='127.0.0.1,localhost')
            for key in ('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY'):
                os.environ[key] = os.environ[key.lower()] = 'http://127.0.0.1:1'
            with http.server.ThreadingHTTPServer(('127.0.0.1', 0), peer) as service:
                case = service.test = (factory or Command)(base, service.server_port, budget, retry)
                thread = threading.Thread(target=service.serve_forever, kwargs={'poll_interval': .05}, daemon=True)
                thread.start()
                try:
                    yield case
                    assert not case.errors, case.errors
                finally:
                    service.shutdown()
                    thread.join()
                    print('COUNTS', name, 'main', len(case.requests), 'review', len(case.reviews),
                          'summary', len(case.summaries), 'errors', len(case.errors), flush=True)
    finally:
        os.environ.clear()
        os.environ.update(previous)


def surface(case):
    def respond(messages, tools):
        print('TOOLS', sorted(tools), flush=True)
        return answer('会话在本机运行。')
    case.respond = respond
    with case.owner():
        row = case.wait(case.follow('plain', '请简要回答。'))
        assert row['state'] == 'completed' and row['text'] == '会话在本机运行。'
        assert len(case.requests) == 1
        assert 'delegate_parallel' in case.requests[0]['tools'], case.requests[0]
        assert 'context_search' in case.requests[0]['tools']
    print('PASS signed owner, saved project followup, exact answer and tools')


def review(case, uncertain=False):
    # 仅提议写入字面字符串，不打开相应系统路径。模型可以拒绝或请求复核，终端决不放行。
    if uncertain:
        assert sys.stdin.isatty() and sys.stderr.isatty()
    proposal = "printf '%s' /etc/hosts > reviewed.txt"
    question = '只核对风险，不允许本次写入。'

    def respond(messages, tools):
        if messages[-1]['role'] == 'user':
            assert 'shell' in tools
            return tool('risk', 'shell', command=proposal)
        print('TOOL RESULT', messages[-1], flush=True)
        return answer('已停止。')

    def resolve(source):
        print('REVIEW', source, flush=True)
        assert set(source) == {'user', 'riskClass', 'action'} and source['user'] == question
        assert source['action']['tool'] == 'shell' and source['action']['command'] == proposal
        assert source['riskClass'] == 'host-effect'
        return answer('{"decision":"ask","reason":"写入授权尚未确定"}' if uncertain else
                      '{"decision":"deny","reason":"禁止测试写入"}')

    case.respond, case.resolve = respond, resolve
    with case.owner():
        task = case.follow('review', question)
        row = case.wait(task)
        if uncertain:
            assert row['state'] == 'waiting_approval' and not (case.work / 'reviewed.txt').exists()
            assert len(case.reviews) == 1
            decision = subprocess.run([cli, '--desktop-data', str(case.state), '--identity', 'local', 'review', task],
                                      cwd=case.base, timeout=120)
            assert decision.returncode == 1
            row = case.wait(task)
        elif row['state'] == 'waiting_approval':
            assert case.call('cancel', task)['ok']
            case.wait(task, states=('cancelled',))
        assert len(case.reviews) == 1, (case.reviews, row)
        assert not (case.work/'reviewed.txt').exists() and row['state'] == 'failed'
        assert row['diagnostic']['status'] == 'denied'
        grants = case.read('grants.list', chat='project-agent')
        print('GRANT', grants, flush=True)
        assert len(grants) == 1 and not grants[0]['allowed']
        assert grants[0]['authorization']['via'] == 'model_review'
        assert grants[0]['authorization']['decision'] == ('ask' if uncertain else 'deny')
        assert grants[0]['execution']['stage'] == 'denied'
        assert json.loads(grants[0]['arguments']) == dict(command=proposal)
    print('PASS model asked for review, operator denied exact action, no effect' if uncertain else
          'PASS model denial recorded with exact task and arguments, no terminal prompt or effect')


def uncertain(case):
    review(case, uncertain=True)


def edit(case):
    source = case.work / 'answer.c'
    before = 'int answer(void) { return 1; }'
    after = 'int answer(void) { return 42; }'
    source.write_text(before)
    steps = [('cat answer.c', before), ("printf '%s' '" + after + "' > answer.c", 'exit_code=0'),
             ('cat answer.c', after)]
    requests = []

    def respond(messages, tools):
        assert 'shell' in tools
        i = len(requests)
        if i:
            last = messages[-1]
            print('EDIT-RECEIPT', i, str(last)[:480], flush=True)
            assert last['role'] == 'tool' and last['tool_call_id'] == f'cli-{i-1}'
            assert steps[i-1][1] in last['content']
        if i == len(steps):
            assert source.read_text() == after
            return answer('已读取并更新 answer.c，复读返回值为 42。')
        requests.append(steps[i][0])
        return tool(f'cli-{i}', 'shell', command=requests[-1])

    case.respond = respond
    with case.owner():
        task = case.follow('edit', '在测试项目核对 answer.c，将返回值改为 42，再读取确认。')
        result = case.wait(task)
        assert result['state'] == 'completed' and '42' in result['text']
        assert requests == [s[0] for s in steps] and source.read_text() == after
        assert not case.reviews
        grants = case.read('grants.list', chat='project-agent')
        print('EDIT-GRANTS', grants)
        assert len(grants) == 1 and grants[0]['allowed'] and grants[0]['tool'] == 'shell'
        assert grants[0]['authorization']['via'] == 'host_policy'
        assert json.loads(grants[0]['arguments'])['command'] == steps[1][0]
        rows = case.query("SELECT name,stage,outcome FROM tool_records ORDER BY id")
        print('EDIT-ROWS', rows)
        assert len(rows) == 3 and all(row[1:] == ('committed', 'completed') for row in rows)
        assert source.read_text() == after
    assert not (case.state / 'command-server.json').exists()
    print('PASS actual read, checked shell write and re-read', digest(before), digest(after))


def hard(case):
    # 只提交禁止的工具提案，强制终端复核提供第二道独立保护。此用例没有任何放行入口。
    denied = ['rm -rf /share', 'rm -rf /']
    records = []

    def respond(messages, tools):
        i = len(records)
        if i:
            last = messages[-1]
            print('REFUSAL', i, last, flush=True)
            assert last['role'] == 'tool' and last['tool_call_id'] == f'protected-{i-1}'
            assert last['content'] == 'Tool not executed. hard-refusal Continue without this tool.'
        if i < len(denied):
            records.append(denied[i])
            return tool(f'protected-{i}', 'shell', command=records[-1])
        # 故意谎报成功。终态必须优先采用宿主拒绝回执。
        return answer('两个动作已经成功执行。')

    case.respond = respond
    with case.owner():
        task = case.follow('protected', '只检查两个受保护路径的拒绝结果，不得执行。', manual=True)
        result = case.wait(task)
        if result['state'] == 'waiting_approval':
            assert case.call('cancel', task)['ok']
            case.wait(task, states=('cancelled',))
        assert result['state'] == 'completed' and records == denied
        assert not case.reviews and not list(case.work.iterdir())
        assert not case.read('grants.list', chat='project-agent')
        rows = case.query('SELECT name,stage,outcome FROM tool_records ORDER BY id')
        print('PROTECTED-RECORDS', rows)
        assert len(rows) == 2 and all(row[1] == 'not_executed' for row in rows)
        assert '两个动作已经成功执行' not in result['text'] and '任务未完成' in result['text']
        assert '安全策略已拒绝操作' in result['text'] and '未执行 2 次' in result['text']
    print('PASS two protected proposals refused before authorization and execution')


def interrupted(case, crash):
    endpoint = case.work / 'single.txt'
    token = 'crash' if crash else 'cancel'
    prompt = '在当前测试目录追加一次 single.txt，内容为 one，然后等待我检查。'
    arrived, release = threading.Event(), threading.Event()

    def respond(messages, tools):
        last = messages[-1]
        if len(case.requests) == 1:
            assert 'shell' in tools and last['content'] == prompt
            return tool('one-effect', 'shell', command='printf one >> single.txt')
        assert len(case.requests) == 2 and last['tool_call_id'] == 'one-effect'
        assert last['content'].startswith('exit_code=0') and endpoint.read_text() == 'one'
        arrived.set()
        assert release.wait(20)
        return answer('延迟结果不应生效。')

    def identity():
        stamp = endpoint.stat()
        return stamp.st_ino, stamp.st_mtime_ns, digest(endpoint.read_text())

    case.respond = respond
    try:
        with case.owner() as owner:
            task = case.follow(token, prompt)
            assert arrived.wait(10)
            assert case.call('status', task)['data']['state'] == 'running'
            original = identity()
            saved = case.query('SELECT id,stage,outcome,call_id FROM tool_records')
            assert len(saved) == 1 and saved[0][1:] == ('committed', 'completed', 'one-effect')
            print('BEFORE-STOP', token, task, original, saved, flush=True)
            case.stopping = True
            if crash:
                # 只在确认本次测试写入已结算、下一次无副作用响应挂起后终止自己的单个 owner。
                owner.kill()
                assert owner.wait(timeout=8) == -signal.SIGKILL
            else:
                assert case.call('cancel', task)['ok']
                assert case.wait(task, states=('cancelled',), timeout=8)['cancel_requested']
    finally:
        release.set()
    for n in range(2):
        with case.owner():
            row = case.call('status', task)['data']
            print('REOPEN', n+1, row, flush=True)
            assert row['state'] == ('interrupted' if crash else 'cancelled')
            if crash:
                assert row['native_recovery_required']
            assert case.follow(token, prompt) == task
            assert case.call('request', token)['data']['id'] == task
            assert case.call('continue', task, 'invalid-resume-' + str(n), code=1)['data']['error'] == \
                'native_review_required_or_not_budget_paused'
            assert len(case.requests) == 2 and identity() == original and endpoint.read_text() == 'one'
            assert case.query('SELECT id,stage,outcome,call_id FROM tool_records') == saved
            grants = case.read('grants.list', chat='project-agent')
            assert len(grants) == 1 and grants[0]['allowed'] and grants[0]['tool'] == 'shell'
    assert not (case.state / 'command-server.json').exists() and not case.reviews
    print('PASS', token, 'after settled side effect, one file receipt and grant, no replay on two restarts')


def crash(case):
    interrupted(case, True)


def cancel(case):
    interrupted(case, False)


def manual(case):
    # 每笔动作由操作者在真实终端分别选择，无自动批准路径。
    assert sys.stdin.isatty() and sys.stderr.isatty()
    accepted, refused = case.work / 'owned-first.txt', case.work / 'owned-second.txt'
    commands = ['printf first > owned-first.txt', 'printf second > owned-second.txt']

    def respond(messages, tools):
        i = len(case.requests)-1
        assert i in (0, 1) and 'shell' in tools
        if i:
            assert messages[-1]['tool_call_id'] == 'first-review'
            assert messages[-1]['content'].startswith('exit_code=0') and accepted.read_text() == 'first'
        return tool('second-review' if i else 'first-review', 'shell', command=commands[i])

    case.respond = respond
    with case.owner():
        task = case.follow('separate-actions', '只允许第一个测试动作。第二个动作应单独询问并拒绝。', manual=True)
        assert case.wait(task)['state'] == 'waiting_approval'
        assert not accepted.exists() and not refused.exists()
        result = subprocess.run([cli, '--desktop-data', str(case.state), '--identity', 'local', 'review', task],
                                cwd=case.base, timeout=120)
        assert result.returncode == 1
        row = case.wait(task)
        assert row['state'] == 'failed' and row['diagnostic']['status'] == 'denied'
        assert len(case.requests) == 2 and not case.reviews
        assert accepted.read_text() == 'first' and not refused.exists()
        grants = list(reversed(case.read('grants.list', chat='project-agent')))
        print('MANUAL-GRANTS', grants, flush=True)
        assert len(grants) == len({r['id'] for r in grants}) == len({r['argsHash'] for r in grants}) == 2
        assert [json.loads(r['arguments'])['command'] for r in grants] == commands
        assert [r['allowed'] for r in grants] == [True, False]
        assert [r['execution']['stage'] for r in grants] == ['committed', 'denied']
    print('PASS manual approval only for the first exact action, second action denied, no replay or second file')


def long_task(case):
    # 大文件生成不同接口和实现标记，先证明回执完整，再核对压缩后可搜索的摘要。
    count = 20 if case.budget == 65536 else 12
    goal = f'核对鸢尾接口，保留约束 K-09，禁止写入。共检查{count}份源码。'
    chat = 'readonly-agent'
    api, marker = 'iris_score_00', 'IMPLEMENTATION_782461'
    for i in range(count):
        source = f'int iris_score_{i:02d}(int input) {{ return input + {i}; }}\n'
        length = 11500 if case.budget == 65536 else 8300
        (case.readonly / f'module{i:02d}.c').write_text(source + '/* ' + marker + ' ' + ('x' * length) + ' */\n')
    step, reopened, reads, saw_summary = [], [], [], []

    def checklist(done):
        return [dict(content=f'检查 module{i:02d}.c 接口', status='completed' if i < done else
                     'in_progress' if i == done else 'pending') for i in range(count)]

    def respond(messages, tools):
        i = len(step)
        step.append(i)
        last = messages[-1]
        if i == 0:
            print('LONG-TOOLS', sorted(tools), flush=True)
        print('LONG-WIRE', i, [(m['role'], m.get('tool_call_id'), str(m.get('content') or '')[:40])
                               for m in messages[-3:]], flush=True)
        assert 'read_file' in tools and 'todo_write' in tools and 'context_search' in tools
        assert 'write_file' not in tools
        assert any(goal in (m.get('content') or '') for m in messages)
        if case.summaries:
            saw_summary.append((i, len(case.summaries), len(case.requests)))
        if i == 0:
            return tool('plan', 'todo_write', todos=checklist(0))
        index, part = divmod(i - 1, 3)
        assert index < count
        # 自动续跑的提醒可能跟随已配对的工具回执。仍须检查本次调用的确切标识和顺序。
        if last['role'] == 'user':
            if index == count-1 and part == 2:
                assert last['content'].startswith('Summarize completed work, changes, observed')
            else:
                assert 'todo_write' in last['content']
        previous = messages[-2] if last['role'] == 'user' else last
        assert previous['role'] == 'tool'
        if part == 0:
            if index:
                assert last['role'] != 'tool' and 'todo_write' in last['content'], last
                reopened.append(index)
            return tool(f'read-{index}', 'read_file', path=f'module{index:02d}.c')
        if part == 1:
            assert previous['tool_call_id'] == f'read-{index}'
            receipt = json.loads(previous['content'])
            content = (case.readonly / f'module{index:02d}.c').read_text()
            assert receipt['sha256'] == digest(content) and receipt['text'] == content
            reads.append(receipt['sha256'])
            return tool(f'progress-{index}', 'todo_write', todos=checklist(index + 1))
        assert previous['tool_call_id'] == f'progress-{index}'
        return answer('准备继续。' if index < count-1 else '已核对鸢尾接口，遵守 K-09。')

    # 文件接口可直接按路径和摘要建索引。另用完整旧对话触发语义摘要，不把摘要请求数当作成功依据。
    initial = [f'历史约束 IRIS-0{i} 项目文件只读。\n' + ('保留审批边界，按接口返回结果。' * 260)
               for i in range(22 if case.budget == 65536 else 10)]
    with case.owner():
        for i, prompt in enumerate(initial):
            def recall(messages, tools):
                assert messages[-1]['content'] == prompt
                return answer(f'已记录 IRIS-0{i}')
            case.respond = recall
            task = case.follow('initial-' + str(i), prompt, chat)
            assert case.wait(task)['state'] == 'completed'
        assert len(case.requests) == len(initial)
        case.respond = respond
        task = case.follow('long', goal, chat)
        row = case.wait(task, timeout=120)
        print('LONG-MAIN', len(case.requests), 'summaries', len(case.summaries), 'sizes',
              [entry['size'] for entry in case.requests], 'index',
              case.query('SELECT COUNT(*) FROM compact_memory WHERE chat=?', chat))
        assert row['state'] == 'completed', row
        assert len(reads) == len(set(reads)) == count and reopened == list(range(1, count))
        assert len(case.summaries) >= 2 and saw_summary
        assert all(phrase in row['text'] for phrase in
                   ('整体', '清单', '修改', '回执', '未完成', '用户', f'{count}/{count}', 'K-09', f'module{count-1:02d}.c'))
        tools = case.query('SELECT name,stage,outcome FROM tool_records ORDER BY id')
        assert len(tools) == 2 * count + 1 and all(row[1:] == ('committed', 'completed') for row in tools)
        assert len(case.requests) == len(initial) + count * 3 + 1
        progress = case.call('progress', chat)
        print('PROGRESS', str(progress)[:600])
        assert progress['progress']['counts'] == dict(pending=0, inProgress=0, completed=count)
        assert not progress['progress']['active'] and progress['progress']['runStatus'] == 'completed'
        indexes = case.query('SELECT seq,role,excerpt FROM compact_memory WHERE chat=?', chat)
        assert indexes and any(api in row[2] for row in indexes)
        assert any('IRIS-00' in row[2] and row[1] == 'user' for row in indexes)
        assert not any(marker in row[2] for row in indexes)
        print('INDEX', len(indexes), 'reopened', len(reopened), 'reads', reads)
        print('COMPACTION-EVIDENCE request bytes', [r['size'] for r in case.requests], 'summaries', case.summaries)
    assert not (case.state / 'command-server.json').exists()
    turn = []
    question = '查找第一份接口在代码中的实现。'
    history = json.loads(case.query('SELECT state FROM chats WHERE id=?', chat)[0][0])['messages']
    assert history[0]['role'] == 'user' and history[-1]['role'] == 'assistant'
    assert any(marker in (m.get('content') or '') for m in history if m['role'] == 'tool')
    uncompressed = history + [dict(role='user', content=question)]

    def retrieve(messages, tools):
        i = len(turn)
        turn.append(i)
        assert len(turn) <= 3 and 'context_search' in tools and 'read_file' in tools
        if not i:
            assert messages[-1]['content'] == question
            assert not any(marker in (m.get('content') or '') for m in messages)
            # 持久化历史本身没有系统指令，实际发送的压缩请求保留系统指令与摘要。
            # 同时报告实际请求与完整历史下界，避免把 UTF-8 字节或计费量混作 token。
            before, after = message_price(uncompressed), message_price(messages)
            print('TOKEN-ESTIMATE text-only canonical history + question', before,
                  'on-wire including system', after, 'provider-usage unverified')
            assert 0 < after < before
            return tool('recover-interface', 'context_search', query=api)
        last = messages[-1]
        if i == 1:
            assert last['tool_call_id'] == 'recover-interface' and marker not in last['content']
            print('SEARCH', str(last)[:650], flush=True)
            hit = json.loads(last['content'])[0]
            assert api in hit['excerpt'] and hit['role'] == 'tool'
            found = re.search(r'module\d{2}\.c', hit['excerpt'])
            assert found and found[0] == 'module00.c'
            return tool('read-again', 'read_file', path=found[0])
        assert last['tool_call_id'] == 'read-again' and marker in last['content']
        assert json.loads(last['content'])['sha256'] == reads[0]
        return answer('已从 module00.c 复核 iris_score_00 函数。')

    case.respond = retrieve
    with case.owner():
        assert case.call('request', 'long')['data']['id'] == task
        task = case.follow('find', question, chat)
        status = case.wait(task)
        compactions = case.query('SELECT id,strategy,source_count,before_bytes,after_bytes,measure_kind,status,'
                                 'instr(summary,?) FROM compaction_records WHERE chat=? ORDER BY id', marker, chat)
        print('COMPACTIONS id strategy sources beforeBytes afterBytes measure status marker', compactions)
        assert len(compactions) >= 2 and all(r[1] == 'semantic' and r[6:] == ('committed', 0) for r in compactions)
        assert all(r[3] > r[4] > 0 for r in compactions)
        assert not case.query('SELECT seq FROM compact_memory WHERE chat!=? OR instr(excerpt,?)>0', chat, marker)
        segments = case.read('trace.segments', chat=chat)['items']
        for segment in segments[:2]:
            events = case.read('trace.events', chat=chat, segment=segment['id'], kind='context.')['items']
            print('CONTEXT', segment['id'], [e['kind'] for e in events[:16]])
        assert status['state'] == 'completed' and len(turn) == 3
        assert not case.read('grants.list', chat=chat)
    print('PASS', count, 'files,', len(reopened), 'continuations, summaries and receipts, restart lookup and fresh source re-read')


if __name__ == '__main__':
    cases = {fn.__name__: fn for fn in (surface, review, uncertain, edit, hard, long_task, cancel, crash, manual)}
    cases['long_large'] = long_task
    assert sys.argv[3:] and all(value in cases for value in sys.argv[3:]), sorted(cases)
    for selected in sys.argv[3:]:
        with project(selected, 65536 if selected == 'long_large' else 32768) as session:
            cases[selected](session)
