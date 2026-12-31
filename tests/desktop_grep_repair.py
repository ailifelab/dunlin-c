"""在本机模型回环中核对 grep 参数纠正和连续失败上限。"""
import argparse
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import tempfile
import threading


INVALID = 'Invalid arguments. invalid POSIX extended regular expression.'
MATCHES = [dict(path='notes.txt', lineNumber=1, line='ticket 7')]
A, B = '[[:', '[a-'


def wire(value):
    return json.dumps(value).encode()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            messages = body['messages']
            assert 'grep' in [item['function']['name'] for item in body['tools']], body
            case = next(item['content'] for item in reversed(messages) if item['role'] == 'user')
            assert case == self.server.case, case
            self.server.counts[case] += 1
            count = self.server.counts[case]
            patterns = self.server.patterns
            # 逐次核对已配对的历史，防止重放旧提议、重复回填或丢失上一条反馈。
            if not self.server.legacy:
                calls = [call for row in messages for call in (row.get('tool_calls') or [])]
                results = [row for row in messages if row['role'] == 'tool']
                expected = [f'grep-{i}' for i in range(1, count)]
                assert [call['id'] for call in calls] == expected, calls
                assert [row['tool_call_id'] for row in results] == expected, results
                assert [row['content'] for row in results[:-1]] == self.server.observed, results
            if count == 1:
                assert messages[-1]['role'] == 'user'
                pattern = patterns[0]
            elif count <= len(patterns):
                feedback = messages[-1]
                assert feedback['role'] == 'tool' and feedback['tool_call_id'] == f'grep-{count-1}', feedback
                assert feedback['content'].startswith(INVALID), feedback
                self.server.observed.append(feedback['content'])
                pattern = patterns[count - 1]
            else:
                assert case == 'repair' and count == 3, (case, count)
                output = messages[-1]
                assert output['role'] == 'tool' and output['tool_call_id'] == 'grep-2', output
                matches = json.loads(output['content'])['matches']
                assert matches == MATCHES, matches
                self.server.observed.append(output['content'])
                pattern = None

            if pattern is None:
                message = dict(role='assistant', content='Found the ticket.')
            else:
                message = dict(role='assistant', content=None, tool_calls=[
                    dict(id='grep-' + str(count), type='function', function=dict(
                        name='grep', arguments=json.dumps(dict(pattern=pattern, path='notes.txt'))))])
            raw = wire(dict(choices=[dict(index=0, message=message,
                                          finish_reason='stop' if pattern is None else 'tool_calls')]))
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except Exception as error:
            self.server.errors.append(repr(error))
            self.send_error(500)


parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
parser.add_argument('sdk', type=Path)
parser.add_argument('--legacy-single-correction', action='store_true',
                    help='仅复验旧版每回合一次纠正契约，第二次无效提议后必须停止')
options = parser.parse_args()
if not __debug__:
    parser.error('回归检查依赖断言，请关闭 Python 优化模式')
sdk = C.CDLL(str(options.sdk.resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_run', [P, S, S, S, P], P),
    ('dc_workspace_request', [P, S], P),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancel', Cancel)]


def decode(output):
    assert output
    try:
        return json.loads(C.string_at(output))
    finally:
        sdk.dc_free(output)


def check_receipts(store, server, events, reply):
    name, patterns, observed = server.case, server.patterns, server.observed

    def request(op, **fields):
        response = decode(sdk.dc_workspace_request(store, wire(dict(op=op, chat=name, **fields))))
        assert response['ok'], response
        return response['data']

    # 列表按新到旧返回，长结果只有预览。完整参数、结果和实际执行记录以详情为准。
    page = request('tools.list')
    assert not page['more'] and len(page['items']) == len(patterns), page
    rows = [request('tools.detail', id=row['id']) for row in reversed(page['items'])]
    assert len({row['run'] for row in rows}) == 1, rows
    assert len(observed) == server.counts[name] - 1, observed
    expected_events = []
    for index, (row, pattern) in enumerate(zip(rows, patterns), 1):
        ident = f'grep-{index}'
        assert (row['chat'], row['callID'], row['name']) == (name, ident, 'grep'), row
        assert json.loads(row['arguments']) == dict(pattern=pattern, path='notes.txt'), row
        assert row['resultSequence'] == row['sourceSequence'] + 1 and not row['unknownEffect'], row
        assert not {'grantID', 'grantStatus', 'grantAllowed'}.intersection(row), row
        if index <= len(observed):
            assert row['result'] == observed[index - 1], row
        if name == 'repair' and index == 2:
            assert (row['stage'], row['outcome']) == ('committed', 'completed'), row
            assert json.loads(row['result'])['matches'] == MATCHES, row
            execution = row['execution']
            assert execution['status'] == execution['postStatus'] == 'completed', execution
            assert execution['output'] == row['result'], execution
            expected_events.extend([('tool.start', ident), ('tool.finalized', ident)])
        else:
            assert row['stage'] == 'not_executed' and row['result'].startswith(INVALID), row
            assert not {'outcome', 'started', 'executionMs', 'execution'}.intersection(row), row
            expected_events.append(('tool.invalid_arguments', ident))
    assert events == expected_events, (events, expected_events)
    if name == 'repair':
        assert reply['text'] == 'Found the ticket.', reply
    else:
        # 最后一条错误不会再发给模型，仍须落库并与终止消息一致。
        assert 'identical arguments 3 consecutive times' in reply['text'], reply
        assert reply['text'].endswith(rows[-1]['result']), reply
    print(name, 'requests', server.counts[name], 'receipts',
          [(row['callID'], row['stage'], row.get('outcome')) for row in rows], 'events', events)


# A、B 是两种不同的非法表达式。切换参数要重置计数，调用 ID 变化不能重置计数。
cases = [('repair', 'completed', 3, ('(?i)[', r'(?i)TICKET \d'))]
if options.legacy_single_correction:
    cases.append(('repeat', 'failed', 2, (A, B)))
else:
    cases.extend([('repeat', 'failed', 4, (A, B, B, B)),
                  ('identical', 'failed', 3, (A, A, A))])


with tempfile.TemporaryDirectory(prefix='dunlin-grep-repair-') as directory, \
        http.server.HTTPServer(('127.0.0.1', 0), Peer) as server:
    server.legacy = options.legacy_single_correction
    server.counts = {case[0]: 0 for case in cases}
    server.errors = []
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    root = Path(directory)
    data, work = root / 'data', root / 'work'
    data.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    target = work / 'notes.txt'
    target.write_text('ticket 7\n', encoding='utf-8')
    store = sdk.dc_open(os.fsencode(data))
    assert store
    approvals = []
    events = []

    @Event
    def event(_, kind, ident):
        if kind in (b'tool.invalid_arguments', b'tool.start', b'tool.finalized'):
            events.append((kind.decode(), (ident or b'').decode('ascii', 'replace')))

    @Approve
    def approval(_, name, args):
        approvals.append((name, args))
        return 0

    hooks = Hooks(None, event, approval, Cancel())
    try:
        config = wire(dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port),
                           model='owned-grep-fixture', protocol='chat', stream=False, desktop_tools='ask'))
        for name, status, count, patterns in cases:
            server.case, server.patterns, server.observed = name, patterns, []
            events.clear()
            case = name.encode()
            assert sdk.dc_add_chat(store, case, case, os.fsencode(work))
            reply = decode(sdk.dc_run(store, case, config, case, C.byref(hooks)))
            assert not server.errors, server.errors
            assert (reply['status'], server.counts[name]) == (status, count), (name, reply, server.counts)
            if not server.legacy:
                check_receipts(store, server, events, reply)
            assert not approvals and target.read_bytes() == b'ticket 7\n'
    finally:
        sdk.dc_close(store)
        server.shutdown()
        worker.join()
if options.legacy_single_correction:
    print('PASS legacy grep correction, repair 3 requests, repeated malformed expression stops after 2 requests')
else:
    print('PASS grep syntax correction executes once, ABBB/AAA stop after 4/3 requests, exact receipts and no approval')
