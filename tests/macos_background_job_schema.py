"""Inspect native C desktop job capabilities with a loopback model and no Guest."""
from contextlib import closing
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from desktop_fixture_sqlite import isolated_sqlite


def main():
    assert sys.platform == 'darwin'
    lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
    pointer, text = C.c_void_p, C.c_char_p
    event = C.CFUNCTYPE(None, pointer, text, text)
    approve = C.CFUNCTYPE(C.c_int, pointer, text, text)
    cancel = C.CFUNCTYPE(C.c_int, pointer)

    class Hooks(C.Structure):
        _fields_ = [('user', pointer), ('event', event), ('approve', approve),
                    ('cancelled', cancel)]

    for name, args, result in (
        ('dc_open', [text], pointer),
        ('dc_close', [pointer], None),
        ('dc_free', [pointer], None),
        ('dc_add_chat', [pointer, text, text, text], C.c_int),
        ('dc_run', [pointer, text, text, text, C.POINTER(Hooks)], pointer),
    ):
        func = getattr(lib, name)
        func.argtypes, func.restype = args, result

    proposal = None
    schemas, receipts, text_receipts, receipt_branches, events, approval_requests = [], [], [], [], [], []
    branch_counts = dict(json=0, text=0)
    synchronous = set()
    job_id = 'a' * 64

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            schemas.append({tool['function']['name'] for tool in request.get('tools', [])})
            # 同步工具不能要求模型去派发本平台并未提供的后台命令。
            for tool in request.get('tools', []):
                fn = tool['function']
                if fn['name'] in ('shell', 'exec'):
                    assert 'job_start' not in str(fn)
                    synchronous.add(fn['name'])
                if fn['name'] == 'shell':
                    assert 'synchronous' in fn['description'] and 'never a job_id' in fn['description']
            last = request['messages'][-1]
            if last['role'] == 'tool':
                content = last['content']
                assert isinstance(content, str), last
                media = last.get('content_type', '').split(';', 1)[0].strip().lower()
                if media == 'application/json' or content.lstrip().startswith('{'):
                    receipt = json.loads(content)
                    assert isinstance(receipt, dict), receipt
                    receipts.append(receipt)
                    receipt_branches.append('json')
                    branch_counts['json'] += 1
                else:
                    # An unavailable tool is an asserted textual observation,
                    # not a broken JSON response or a model transport failure.
                    assert content.startswith('Tool not executed.'), content
                    assert 'Continue without this tool.' in content, content
                    text_receipts.append(content)
                    receipt_branches.append('text')
                    branch_counts['text'] += 1
                message = dict(role='assistant', content='Observed the existing job.')
            else:
                name, args = proposal
                message = dict(role='assistant', tool_calls=[
                    dict(id='job-fixture', type='function',
                         function=dict(name=name, arguments=json.dumps(args)))])
            body = json.dumps(dict(choices=[dict(message=message,
                finish_reason='tool_calls' if 'tool_calls' in message else 'stop')])).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    @event
    def observe(_, name, payload):
        events.append(name)

    @approve
    def deny(_, name, arguments):
        approval_requests.append(name)
        return 0

    hooks = Hooks(None, observe, deny, cancel())
    with ThreadingHTTPServer(('127.0.0.1', 0), Model) as server, TemporaryDirectory() as tmp:
        server_thread = Thread(target=server.serve_forever)
        server_thread.start()
        state, workspace = Path(tmp).resolve() / 'state', Path(tmp).resolve() / 'project'
        state.mkdir(mode=0o700)
        workspace.mkdir()
        store = lib.dc_open(os.fsencode(state))
        try:
            assert store
            assert lib.dc_add_chat(store, b'jobs', b'Jobs', os.fsencode(workspace))
            assert lib.dc_add_chat(store, b'stale', b'Stale request', os.fsencode(workspace))
            database = state / 'conversations.sqlite'
            with closing(isolated_sqlite.connect(database)) as db:
                db.execute('INSERT INTO process_jobs(scope,id,state,exit_code,next_byte,output) '
                           'VALUES(?,?,2,0,3,?)', ('jobs', job_id, b'end'))
                db.commit()
            config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',
                          protocol='chat', model='fixture', stream=False, max_rounds=4)

            def run(name, args, policy='ask', chat=b'jobs'):
                nonlocal proposal
                proposal = name, args
                schemas.clear()
                receipts.clear()
                text_receipts.clear()
                receipt_branches.clear()
                events.clear()
                approval_requests.clear()
                cfg = json.dumps(dict(config, desktop_tools=policy)).encode()
                result = lib.dc_run(store, chat, cfg, name.encode(), C.byref(hooks))
                assert result
                try:
                    return json.loads(C.string_at(result))
                finally:
                    lib.dc_free(result)

            inspection = {'job_list', 'job_status', 'job_output'}
            result = run('job_list', {})
            assert schemas, result
            assert all('job_start' not in schema for schema in schemas), schemas[0]
            assert all(inspection | {'job_cancel'} <= schema for schema in schemas), schemas
            assert 'shell' in synchronous
            assert result['status'] == 'completed' and receipts[0]['jobs'][0]['job_id'] == job_id
            assert receipt_branches == ['json'] and not text_receipts

            result = run('job_status', dict(job_id=job_id))
            assert result['status'] == 'completed' and receipts[0]['state'] == 'completed', result
            assert receipt_branches == ['json'] and not text_receipts
            result = run('job_output', dict(job_id=job_id), policy='readOnly')
            assert result['status'] == 'completed' and receipts[0]['output'] == 'end', result
            assert receipt_branches == ['json'] and not text_receipts
            assert all(inspection <= schema and not {'job_start', 'job_cancel'} & schema
                       for schema in schemas), schemas

            result = run('job_start', dict(command='printf blocked > unexpected.txt'), chat=b'stale')
            assert schemas and all('job_start' not in schema for schema in schemas), schemas
            # The old terminal-denied expectation conflated unavailable-tool
            # errors with permission rejection. Current errors are observations
            # the model may use to finish; no execution or approval is allowed.
            assert result['status'] == 'completed' and b'tool.pre_execute' not in events, result
            assert receipt_branches == ['text'] and len(text_receipts) == 1 and not receipts
            assert not approval_requests, approval_requests
            with closing(isolated_sqlite.connect(database)) as db:
                assert db.execute('SELECT scope,id FROM process_jobs').fetchall() == [('jobs', job_id)]
            assert not list(workspace.iterdir())
            assert branch_counts == dict(json=3, text=1), branch_counts
            print('PASS: JSON receipts=3, textual error receipts=1; no Guest job_start advertised, existing jobs inspectable, stale start unexecuted and observed')
        finally:
            if store:
                lib.dc_close(store)
            server.shutdown()
            server_thread.join()


if __name__ == '__main__':
    main()
