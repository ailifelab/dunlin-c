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
    schemas, receipts, events, approval_requests = [], [], [], []
    job_id = 'a' * 64

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            schemas.append({tool['function']['name'] for tool in request.get('tools', [])})
            last = request['messages'][-1]
            if last['role'] == 'tool':
                receipts.append(json.loads(last['content']))
                message = dict(role='assistant', content='Observed the existing job.')
            else:
                name, args = proposal
                message = dict(role='assistant', tool_calls=[
                    dict(id='job-fixture', type='function',
                         function=dict(name=name, arguments=json.dumps(args)))])
            body = json.dumps(dict(choices=[dict(message=message,
                finish_reason='tool_calls' if 'tool_calls' in message else 'stop')])).encode()
            self.send_response(200)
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
            assert result['status'] == 'completed' and receipts[0]['jobs'][0]['job_id'] == job_id

            result = run('job_status', dict(job_id=job_id))
            assert result['status'] == 'completed' and receipts[0]['state'] == 'completed', result
            result = run('job_output', dict(job_id=job_id), policy='readOnly')
            assert result['status'] == 'completed' and receipts[0]['output'] == 'end', result
            assert all(inspection <= schema and not {'job_start', 'job_cancel'} & schema
                       for schema in schemas), schemas

            result = run('job_start', dict(command='printf blocked > unexpected.txt'), chat=b'stale')
            assert schemas and all('job_start' not in schema for schema in schemas), schemas
            assert result['status'] == 'denied' and b'tool.pre_execute' not in events, result
            assert not approval_requests, approval_requests
            with closing(isolated_sqlite.connect(database)) as db:
                assert db.execute('SELECT scope,id FROM process_jobs').fetchall() == [('jobs', job_id)]
            assert not list(workspace.iterdir())
            print('PASS: no Guest job_start advertised, existing jobs inspectable, stale start denied')
        finally:
            if store:
                lib.dc_close(store)
            server.shutdown()
            server_thread.join()


if __name__ == '__main__':
    main()
