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
    job_id = 'a' * 64

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            schemas.append({tool['function']['name'] for tool in request.get('tools', [])})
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
                    assert content, content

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

            observations=[]
            for tool,args in [('exec',dict(executable='docker',argv=['ps'])),('shell',dict(command='docker ps')),('exec',dict(executable='/usr/local/bin/docker',argv=['ps']))]:
                result=run(tool,args)
                observations.append(dict(tool=tool,arguments=args,result=result,raw_receipts=receipts+text_receipts,approval_requests=list(approval_requests)))
            assert 'absolute path' in observations[0]['raw_receipts'][0]
            for observation in observations[1:]:
                assert 'direct Docker CLI' in observation['raw_receipts'][0], observation
                assert 'signed host broker' in observation['raw_receipts'][0], observation
                for hint in ('docker_compose_down', 'capabilities', 'host_exec', 'dunlin-project', 'rm/rmi', 'docker.version', '[compose,-f,ABS_PATH,stop,SERVICE]'):
                    assert hint in observation['raw_receipts'][0], observation
                assert not observation['approval_requests'], observation
            print(json.dumps(dict(observations=observations,limits='Actual C desktop sessions with deterministic loopback tool proposals. Not a real-model or native manual approval test.'),ensure_ascii=False,indent=2))

        finally:
            if store:
                lib.dc_close(store)
            server.shutdown()
            server_thread.join()


if __name__ == '__main__':
    main()
