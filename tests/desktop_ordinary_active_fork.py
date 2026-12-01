"""Exercise a user-requested ordinary branch during an actual model request."""
import ctypes
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading


def encode(value):
    return json.dumps(value).encode()


lib = ctypes.CDLL(str(Path(sys.argv[1]).resolve()))
pointer, string = ctypes.c_void_p, ctypes.c_char_p
for name, args, result in (
    ('dc_open', [string], pointer),
    ('dc_close', [pointer], None),
    ('dc_free', [pointer], None),
    ('dc_add_chat', [pointer, string, string, string], ctypes.c_int),
    ('dc_run_message_with_secret', [pointer, string, string, string, pointer, string, string,
                                    ctypes.POINTER(ctypes.c_int)], pointer),
    ('dc_attachment_stage', [pointer, string, string, string, string, ctypes.c_int,
                             pointer, ctypes.c_size_t], pointer),
    ('dc_agent_execute', [pointer, string, string, string, pointer], pointer),
    ('dc_agent_mail_request', [pointer, string], pointer),
    ('dc_workspace_request', [pointer, string], pointer),
    ('dc_messages', [pointer, string], pointer),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def unwrap(raw):
    assert raw
    try:
        return json.loads(ctypes.string_at(raw))
    finally:
        lib.dc_free(raw)


held, release = threading.Event(), threading.Event()
history_marker = 'Visible committed history'
active_marker = 'Unshared live prompt'
wire = []


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        wire.append(request)
        if request['model'] == 'fixture-a' and active_marker in json.dumps(request):
            held.set()
            if not release.wait(35):
                self.send_error(503)
                return
        message = {'role': 'assistant', 'content': 'Fixture answer for '+request['model']}
        body = encode({'choices': [{'index': 0, 'message': message, 'finish_reason': 'stop'}]})
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix='dunlin-active-ordinary-') as tmp:
    root = Path(tmp)
    state, workspace = root/'state', root/'workspace'
    state.mkdir(mode=0o700)
    workspace.mkdir(mode=0o700)
    with ThreadingHTTPServer(('127.0.0.1', 0), Peer) as peer:
        http = threading.Thread(target=peer.serve_forever, daemon=True)
        http.start()
        db = lib.dc_open(os.fsencode(state))
        assert db

        def request(op, *, concurrent=False, **fields):
            caller = lib.dc_agent_mail_request if concurrent else lib.dc_workspace_request
            return unwrap(caller(db, encode(dict(op=op, **fields))))

        def accepted(op, **fields):
            response = request(op, **fields)
            assert response['ok'], response
            return response['data']

        def turn(text, attachment, chat=b'source'):
            return unwrap(lib.dc_run_message_with_secret(db, chat, encode(source_config),
                                                          text.encode(), None, b'', attachment, None))

        def stage(body):
            result = unwrap(lib.dc_attachment_stage(db, b'source', None, b'context.txt', b'file',
                                                     2, body, len(body)))
            assert result['ok'], result
            return result['data']['id'].encode()

        def source_state():
            uri = (state/'conversations.sqlite').as_uri()+'?mode=ro'
            with closing(sqlite3.connect(uri, uri=True)) as conn:
                return conn.execute('SELECT state FROM chats WHERE id=\'source\'').fetchone()[0]

        def profile(name):
            return dict(id=name, name=name, model='fixture-'+name, protocolName='chat',
                        endpoint=f'http://127.0.0.1:{peer.server_port}/v1',
                        maxOutput=256, authentication='none')

        worker = None
        try:
            rev = accepted('config.save', revision=0, models=[profile('a'), profile('b')], providers=[])['revision']
            source_config = accepted('config.model', id='a', revision=rev)
            child_config = accepted('config.model', id='b', revision=rev)
            for cfg in (source_config, child_config):
                cfg.update(stream=False, desktop_tools='noTools')
            assert lib.dc_add_chat(db, b'source', b'Source', os.fsencode(workspace))
            assert turn(history_marker, stage(b'COMMITTED_ATTACHMENT'))['status'] == 'completed'
            committed = unwrap(lib.dc_messages(db, b'source'))
            attachment = stage(b'PRIVATE_LIVE_ATTACHMENT')
            args = dict(id='live-branch', project='', forkChat='source', model='b',
                        task='User selected branch task', revision=rev)
            results = []
            worker = threading.Thread(target=lambda: results.append(turn(active_marker, attachment)))
            worker.start()
            assert held.wait(12), 'source request did not reach the local model'
            before = source_state()
            assert active_marker in before
            result = request('agents.forkActive', concurrent=True, **args)
            assert result['ok'], result
            [job] = result['data']
            assert (job['id'], job['forkSource'], job['project'], job['state'], job['policy']) == (
                'live-branch', 'source', '', 'queued', 'noTools')
            for changes in (dict(), dict(id='bad-scope', project='project'), dict(id='bad-source', forkChat='missing'),
                            dict(id='bad-rev', revision=rev-1), dict(id='bad-parent', parent='live-branch'),
                            dict(id='bad-chat', chat='source')):
                assert not request('agents.forkActive', concurrent=True, **dict(args, **changes))['ok'], changes
            assert not request('agents.create', concurrent=True, **dict(args, id='wrong-operation'))['ok']
            assert source_state() == before
            assert len(wire) == 2 and not results
            release.set()
            worker.join(15)
            assert not worker.is_alive()
            assert [r['status'] for r in results] == ['completed'], results
            assert not request('agents.forkActive', concurrent=True, **dict(args, id='idle'))['ok']
            assert not request('agents.forkActive', **dict(args, id='serial'))['ok']
            rows = unwrap(lib.dc_messages(db, b'agent-live-branch'))
            assert [(r['role'], r['content']) for r in rows] == [(r['role'], r['content']) for r in committed]
            assert rows[0]['attachment'] == committed[0]['attachment']
            answer = unwrap(lib.dc_agent_execute(db, b'live-branch', encode(child_config), b'', None))
            assert answer['status'] == 'completed', answer
            outgoing = wire[-1]
            assert outgoing['model'] == 'fixture-b' and not outgoing.get('tools')
            raw = json.dumps(outgoing)
            assert history_marker in raw and args['task'] in raw
            assert active_marker not in raw and 'PRIVATE_LIVE_ATTACHMENT' not in raw
            assert len(wire) == 3

            project = root/'project'
            project.mkdir()
            accepted('projects.create', id='fixture-project', name='Fixture project',
                     path=str(project), model='a', policy='ask', instructions='', context=[])
            assert lib.dc_add_chat(db, b'project-source', b'Project source', os.fsencode(project))
            held.clear()
            release.clear()
            worker = threading.Thread(target=lambda: results.append(turn(
                active_marker, None, b'project-source')))
            worker.start()
            assert held.wait(12), 'project request did not reach the local model'
            wrong_scope = request('agents.forkActive', concurrent=True,
                                  **dict(args, id='wrong-scope', forkChat='project-source'))
            assert wrong_scope.get('error') == 'agent_fork_scope_invalid', wrong_scope
            release.set()
            worker.join(15)
            assert not worker.is_alive()
            assert [r['status'] for r in results] == ['completed', 'completed'], results
        finally:
            release.set()
            if worker is not None:
                worker.join()
            lib.dc_close(db)
            peer.shutdown()
            http.join()
print('PASS live ordinary committed prefix, same-store concurrency, attachments, queued selected model, no tools and no automatic execution')
