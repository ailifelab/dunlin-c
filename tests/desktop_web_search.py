#!/usr/bin/env python3
"""Exercise explicit Exa search configuration through the desktop Agent path."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import sqlite3
import sys
import tempfile
import threading
import time

P, S = C.c_void_p, C.c_char_p
Cancel = C.CFUNCTYPE(C.c_int, P)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Event = C.CFUNCTYPE(None, P, S, S)
Load = C.CFUNCTYPE(C.c_int, P, S, C.c_int64, C.POINTER(P))
Body = C.CFUNCTYPE(C.c_int, P, S, C.c_size_t)
token = b'private-web-search-key-fixture'


class HTTPRequest(C.Structure):
    _fields_ = [('url', S), ('json', S), ('bearer', S), ('stream', C.c_int),
                ('timeout_ms', C.c_long), ('user', P), ('body', Body), ('cancelled', Cancel)]


Post = C.CFUNCTYPE(C.c_int, P, C.POINTER(HTTPRequest), C.POINTER(C.c_long))


class Transport(C.Structure):
    _fields_ = [('post', Post), ('user', P)]


class Host(C.Structure):
    _fields_ = [('user', P), ('revision', C.c_int64), ('load', Load), ('transport', Transport)]


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancelled', Cancel)]


ROLE = dict(zip(('OK', 'FAILED', 'EXPIRED', 'ABORTED'), range(4)))
requests, approvals, loads, posts, settled = {}, [], [], [], []
proposals = {}
caller = threading.get_ident()
owner = caller
cancel_threads = set()
dispatch_threads = set()
libc = C.CDLL(None)
libc.strdup.argtypes, libc.strdup.restype = [S], P
allow, cancellation_armed, key_available = True, False, True
load_delay = 0
stage = None
mutex = threading.Condition()


class Desktop:
    def __init__(self, path):
        self.lib = C.CDLL(path)
        for symbol, args, result in (
            ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
            ('dc_open_agent_worker', [P], P),
            ('dc_add_chat', [P, S, S, S], C.c_int),
            ('dc_run', [P, S, S, S, C.POINTER(Hooks)], P),
            ('dc_workspace_request', [P, S], P),
            ('dc_read_view', [S, S], P),
        ):
            function = getattr(self.lib, symbol)
            function.argtypes, function.restype = args, result
        self.configure = getattr(self.lib, 'dc_web_search_set_host', None)
        if self.configure:
            self.configure.argtypes, self.configure.restype = [P, C.POINTER(Host)], C.c_int

    def run(self, store, chat, model_config, prompt):
        global owner
        owner = caller
        cancel_threads.clear()
        dispatch_threads.clear()
        result = self.lib.dc_run(store, chat.encode(), json.dumps(model_config).encode(),
                                 prompt.encode() if prompt else None, C.byref(hooks))
        assert result
        try:
            assert cancel_threads <= {caller, owner}, (cancel_threads, caller, owner)
            assert dispatch_threads <= {owner}
            raw = C.string_at(result)
            assert token not in raw
            return json.loads(raw)
        finally:
            self.lib.dc_free(result)

    def view(self, op, chat, **options):
        raw = self.lib.dc_read_view(os.fsencode(stage), json.dumps(dict(op=op, chat=chat, **options)).encode())
        assert raw
        try:
            reply = json.loads(C.string_at(raw))
        finally:
            self.lib.dc_free(raw)
        assert reply['ok'], reply
        return reply['data']


@Approve
def approve(_, tool, raw):
    assert threading.get_ident() == owner
    approvals.append((tool.decode(), json.loads(raw)))
    return int(allow)


@Cancel
def cancelled(_):
    cancel_threads.add(threading.get_ident())
    if cancellation_armed:
        with mutex:
            return int(any(query == 'user-stop' for query in posts))
    return 0


@Load
def load(_, identity, revision, secret):
    assert threading.get_ident() == owner and identity == os.fsencode(stage)
    loads.append(revision)
    assert approvals and approvals[-1][0] == 'web_search' and allow
    if load_delay:
        time.sleep(load_delay)
    if not key_available:
        return 0
    secret[0] = libc.strdup(token)
    return 1


def row(name):
    return dict(url='https://example.org/' + name, title=name, highlights=['source ' + name])


@Post
def post(_, pointer, http_status):
    request = pointer.contents
    assert threading.get_ident() != owner
    assert request.url == b'https://api.exa.ai/search' and request.bearer == token
    assert token not in request.json and request.timeout_ms > 0
    wire = json.loads(request.json)
    assert wire['numResults'] == 8 and wire['contents'] == {'highlights': True}
    query = wire['query']
    with mutex:
        posts.append(query)
        mutex.notify_all()

    def wait_for(peer):
        with mutex:
            deadline = time.monotonic() + 4
            while peer not in posts:
                left = deadline - time.monotonic()
                assert left > 0, 'both approved searches must have been dispatched'
                mutex.wait(left)

    if query == 'north':
        wait_for('south')
        time.sleep(.08)
        rows = [row(x) for x in ('shared', 'north-b', 'north-c', 'north-d', 'north-e')]
    elif query == 'south':
        wait_for('north')
        rows = [row(x) for x in ('south-a', 'shared', 'south-c', 'south-d', 'south-e')]
    elif query == 'no-matches':
        rows = []
    elif query == 'host-label':
        rows = [dict(url='https://EXAMPLE.org:8443/host', highlights=['摘要'],
                     publishedDate='2026-01-01')]
    elif query == 'provider-fail':
        wait_for('slow-peer')
        http_status[0] = 429
        with mutex:
            settled.append(query)
        return ROLE['FAILED']
    elif query in ('slow-peer', 'user-stop', 'timed'):
        deadline = time.monotonic() + 4
        while not request.cancelled(request.user):
            assert time.monotonic() < deadline, 'cancellation did not propagate'
            time.sleep(.005)
        with mutex:
            settled.append(query)
        return ROLE['ABORTED']
    else:
        rows = [row(query)]
    body = json.dumps({'results': rows}).encode()
    assert request.body(request.user, body, len(body))
    http_status[0] = 200
    with mutex:
        settled.append(query)
    return ROLE['OK']


@Event
def observe(_, name, text):
    global owner
    # 异步协调线程负责本轮提交、授权与加载，查询线程只能调用注入的传输。
    if name in (b'chat.commit', b'tool.pre_execute', b'model.start'):
        owner = threading.get_ident()
        dispatch_threads.add(owner)


hooks = Hooks(None, observe, approve, cancelled)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers['Content-Length']))
        assert token not in body
        request = json.loads(body)
        messages = request['messages']
        index = max(i for i, message in enumerate(messages) if message['role'] == 'user')
        prompt = messages[index]['content']
        requests.setdefault(prompt, []).append(request)
        if prompt in proposals and (len(messages) == index + 1 or prompt.startswith('invalid-')):
            if prompt.startswith('invalid-') and len(messages) > index + 1:
                assert messages[-1]['role'] == 'tool' and 'Invalid arguments' in messages[-1]['content']
                assert len(requests[prompt]) <= 3
            name, args = proposals[prompt]
            message = dict(role='assistant', content=None, tool_calls=[dict(
                id=f'tool-{prompt}' if not prompt.startswith('invalid-') else f'tool-{prompt}-{len(requests[prompt])}', type='function',
                function=dict(name=name, arguments=json.dumps(args)))])
            finish = 'tool_calls'
        else:
            message, finish = dict(role='assistant', content='Finished.'), 'stop'
        reply = json.dumps(dict(choices=[dict(message=message, finish_reason=finish)])).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def tools(prompt, index=0):
    return {value['function']['name']: value['function']
            for value in requests[prompt][index].get('tools', [])}


def main():
    global stage, allow, cancellation_armed, key_available, load_delay
    old_only = len(sys.argv) == 3 and sys.argv[2] == '--expect-feature'
    desktop = Desktop(sys.argv[1])
    previous = None if len(sys.argv) < 3 or old_only else Desktop(sys.argv[2])
    reference = json.loads(Path(sys.argv[3]).read_text()) if len(sys.argv) > 3 else None
    with tempfile.TemporaryDirectory(prefix='dunlin-web-search-') as tmp, Server(('127.0.0.1', 0), Model) as server:
        base = Path(tmp).resolve()
        stage, work = base/'state', base/'workspace'
        stage.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',
                      model='owned', stream=False, protocol='chat', desktop_tools='ask')
        slicing = dict(desktop_native_round_budget=True, max_rounds=1)
        host = Host(None, 19, load, Transport(post, None))
        if previous:
            old_store = previous.lib.dc_open(os.fsencode(stage))
            assert old_store and previous.lib.dc_add_chat(old_store, b'legacy', b'legacy', os.fsencode(work))
            proposals['legacy'] = ('inspect_environment', {'programs': ['sh']})
            assert previous.run(old_store, 'legacy', dict(config, **slicing), 'legacy')['status'] == 'round_paused'
            if reference and previous.configure:
                assert previous.configure(old_store, C.byref(host))
                assert previous.lib.dc_add_chat(old_store, b'legacy-search', b'legacy-search', os.fsencode(work))
                proposals['legacy-search'] = ('web_search', {'queries': ['one-query']})
                assert previous.run(old_store, 'legacy-search',
                                    dict(config, desktop_file_profile='dsh-rc3', **slicing),
                                    'legacy-search')['status'] == 'round_paused'
            previous.lib.dc_close(old_store)
        store = desktop.lib.dc_open(os.fsencode(stage))
        assert store
        worker = None
        active_store = store
        try:
            def execute(name, args=None, permission=None, **overrides):
                allow_old = allow
                approvals.clear()
                loads.clear()
                posts.clear()
                settled.clear()
                assert desktop.lib.dc_add_chat(active_store, name.encode(), name.encode(), os.fsencode(work))
                if permission:
                    raw = desktop.lib.dc_workspace_request(active_store, json.dumps(
                        dict(op='permissions.set', chat=name, mode=permission)).encode())
                    assert raw
                    try:
                        assert json.loads(C.string_at(raw))['ok']
                    finally:
                        desktop.lib.dc_free(raw)
                if args is not None:
                    proposals[name] = ('web_search', args)
                result = desktop.run(active_store, name, dict(config, **overrides), name)
                assert allow == allow_old
                return result

            if old_only:
                if desktop.configure:
                    assert desktop.configure(store, C.byref(host))
                assert execute('old-probe')['status'] == 'completed'
                assert 'web_search' in tools('old-probe'), 'approved search configuration has no model tool'
                return

            assert execute('unconfigured')['status'] == 'completed'
            assert 'web_search' not in tools('unconfigured') and not loads and not posts
            assert desktop.configure(store, C.byref(host))
            worker = desktop.lib.dc_open_agent_worker(store)
            assert worker
            active_store = worker
            if previous:
                result = desktop.run(worker, 'legacy', dict(config, **slicing), None)
                assert result['status'] == 'completed', result
                assert tools('legacy') == tools('legacy', 1)
                assert 'web_search' not in tools('legacy') and not loads

            for policy in ('noTools', 'readOnly'):
                name = f'mode-{policy}'
                assert execute(name, desktop_tools=policy)['status'] == 'completed'
                assert 'web_search' not in tools(name) and not loads and not posts
            for i, args in enumerate(({'queries': []}, {'queries': ['a'] * 5}, {'queries': ['\u2002']},
                                      {'queries': ['x\u0000hidden']}, {'queries': ['x'], 'extra': 1})):
                result = execute(f'invalid-{i}', args)
                assert result['status'] != 'completed' and not approvals and not loads and not posts, result

            allow = False
            args = {'queries': ['north', 'south', 'north']}
            denied = execute('denied', args, permission='full-access')
            assert denied['status'] == 'denied' and approvals == [('web_search', args)], denied
            assert not loads and not posts
            allow = True
            assert execute('batch', args)['status'] == 'completed'
            assert approvals == [('web_search', args)] and loads == [19]
            assert set(posts) == {'north', 'south'} and settled == ['south', 'north']
            expected = ['shared', 'south-a', 'north-b', 'north-c', 'south-c', 'north-d', 'south-d', 'north-e']
            receipt = json.loads(requests['batch'][-1]['messages'][-1]['content'])
            assert [source['title'] for source in receipt['sources']] == expected and receipt['truncated']
            assert 'untrusted' in tools('batch')['web_search']['description']
            with sqlite3.connect(stage/'conversations.sqlite') as db:
                wire, = db.execute('SELECT result FROM tool_records WHERE chat=? AND call_id=?',
                                   ('batch', 'tool-batch')).fetchone()
                saved, = db.execute('SELECT snapshot FROM run_records WHERE chat=?', ('batch',)).fetchone()
            assert json.loads(wire) == receipt and token not in saved.encode() and token not in wire.encode()
            assert json.loads(saved)['_web_search_revision'] == 19

            search, = desktop.view('tools.list', 'batch')['items']
            preview = {'count': len(expected), 'firstSource': 'shared', 'truncated': True}
            assert search.get('webSearch') == preview, search
            located, = desktop.view('tools.locate', 'batch', sequence=search['resultSequence'])['items']
            assert located['webSearch'] == preview
            detail = desktop.view('tools.detail', 'batch', id=search['id'])
            assert detail['webSearch'] == dict(preview, sources=receipt['sources'])
            assert json.loads(detail['result']) == receipt
            assert all('webSearch' not in item for item in desktop.view('tools.list', 'denied')['items'])
            assert loads == [19] and len(posts) == 2
            if reference:
                profile = dict(desktop_file_profile='dsh-rc3')
                for fixture, queries in [('batch', args), ('empty', {'queries': ['no-matches']}),
                                         ('host', {'queries': ['host-label']})]:
                    name = 'dsh-' + fixture
                    assert execute(name, queries, **profile)['status'] == 'completed'
                    assert requests[name][-1]['messages'][-1]['content'] == reference[fixture]['text'], name
                    assert approvals == [('web_search', queries)]
                    row, = desktop.view('tools.list', name)['items']
                    raw = desktop.view('tools.detail', name, id=row['id'])['result']
                    assert json.loads(raw) == reference[fixture]['receipt']
                assert execute('dsh-capped', args, max_output_bytes=230, **profile)['status'] == 'completed'
                text = requests['dsh-capped'][-1]['messages'][-1]['content']
                assert len(text.encode()) <= 230 and 'Refine the query' in text and text.endswith(
                    'Cite the relevant URLs above as markdown links in your answer.')
                assert execute('dsh-paused', {'queries': ['one-query']}, **profile, **slicing)['status'] == 'round_paused'
                assert desktop.run(worker, 'dsh-paused', dict(config, **profile, **slicing), None)['status'] == 'completed'
                assert requests['dsh-paused'][-1]['messages'][-1]['content'] == reference['one']['text']
                resumed = desktop.run(worker, 'legacy-search', dict(config, **profile, **slicing), None)
                assert resumed['status'] == 'completed', resumed
                assert json.loads(requests['legacy-search'][-1]['messages'][-1]['content']) == reference['one']['receipt']

            assert execute('empty', {'queries': ['no-matches']})['status'] == 'completed'
            empty, = desktop.view('tools.list', 'empty')['items']
            assert empty['webSearch'] == {'count': 0, 'truncated': False}
            assert desktop.view('tools.detail', 'empty', id=empty['id'])['webSearch']['sources'] == []
            with sqlite3.connect(stage/'conversations.sqlite') as db:
                db.execute("UPDATE tool_records SET result=? WHERE id=?",
                           (json.dumps({'sources': [{'url': 'file:///tmp/ignored', 'snippet': 'unsafe'}],
                                        'truncated': False}), empty['id']))
            assert 'webSearch' not in desktop.view('tools.detail', 'empty', id=empty['id'])

            assert execute('cap', args, max_output_bytes=300)['status'] == 'completed'
            wire = requests['cap'][-1]['messages'][-1]['content']
            capped = json.loads(wire)
            assert capped['truncated'] and 0 < len(capped['sources']) < 8 and len(wire.encode()) <= 300
            assert [source['title'] for source in capped['sources']] == expected[:len(capped['sources'])]

            result = execute('failure', {'queries': ['provider-fail', 'slow-peer']})
            assert result['status'] == 'failed' and len(requests['failure']) == 1, result
            assert set(settled) == {'provider-fail', 'slow-peer'} and loads == [19]
            result = execute('timeout', {'queries': ['timed']}, tool_timeout_ms=200)
            if sys.platform == 'darwin':
                assert result['status'] == 'unknown' and 'tool_timeout' in result['text'], result
                assert settled == ['timed'] and len(posts) == len(requests['timeout']) == 1
            else:
                assert result['status'] == 'timeout' and settled == ['timed'], result
            load_delay = .25
            result = execute('slow-vault', {'queries': ['never-send']}, tool_timeout_ms=100)
            assert result['status'] == 'timeout' and loads == [19] and not posts, result
            load_delay = 0
            cancellation_armed = True
            result = execute('stopped', {'queries': ['user-stop']})
            assert result['status'] == 'cancelled' and settled == ['user-stop'], result
            cancellation_armed = False
            key_available = False
            result = execute('revoked', {'queries': ['never-send']})
            assert result['status'] == 'failed' and not posts and loads == [19], result
            key_available = True

            paused = execute('paused', {'queries': ['one-query']}, **slicing)
            assert paused['status'] == 'round_paused' and posts == ['one-query'], paused
            assert desktop.configure(worker, C.byref(Host(None, 20, load, Transport(post, None))))
            incompatible = desktop.run(worker, 'paused', dict(config, **slicing), None)
            assert incompatible['status'] == 'busy' and len(requests['paused']) == 1, incompatible
            assert desktop.configure(worker, C.byref(host))
            resumed = desktop.run(worker, 'paused', dict(config, **slicing), None)
            assert resumed['status'] == 'completed' and posts == ['one-query'], resumed
            assert loads == [19] and len(approvals) == 1 and tools('paused') == tools('paused', 1)
            print('PASS explicit desktop Exa search, exact approval, batch merge/cap, cancellation, credential privacy and frozen revision')
        finally:
            if worker:
                desktop.lib.dc_close(worker)
            desktop.lib.dc_close(store)
            server.shutdown()


if __name__ == '__main__':
    main()
