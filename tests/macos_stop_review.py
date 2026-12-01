"""Drive native review and streamed cancellation with an owned local model."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

sdk, executable, scratch = sys.argv[1:]
lib = C.CDLL(sdk)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_identity_open', [S], P),
    ('dc_identity_request', [P, S], P),
    ('dc_identity_close', [P], None),
    ('dc_open', [S], P),
    ('dc_close', [P], None),
    ('dc_workspace_request', [P, S], P),
    ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_read_view', [S, S], P),
    ('dc_free', [P], None),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result


def response(raw):
    assert raw
    try:
        payload = json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)
    assert payload['ok'], payload
    return payload.get('data')


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        try:
            prompt = request['messages'][-1]['content']
            self.server.prompts.append(prompt)
            if prompt == 'fixture resume stream' and self.server.prompts.count(prompt) == 1:
                assert request['stream']
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.end_headers()
                self.event(dict(role='assistant', content='TEMPORARY_DISCONNECT_TEXT'), None)
                return
            if prompt == 'fixture hold stream':
                assert request['stream']
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.end_headers()
                self.event(dict(role='assistant', content='TEMPORARY_STOP_TEXT'), None)
                self.server.release.wait(25)
                return
            if prompt == 'fixture hold review':
                arguments = dict(path='forbidden-side-effect.txt', text='owned test', expected_sha256='new')
                message = dict(role='assistant', content=None, tool_calls=[
                    dict(id='owned-write', type='function',
                         function=dict(name='write_file', arguments=json.dumps(arguments)))])
                finish = 'tool_calls'
            else:
                replies = {'fixture baseline': 'KEPT_BEFORE_STOP', 'fixture after stop': 'KEPT_AFTER_STOP',
                           'fixture resume stream': 'COMPLETED_AFTER_RESUME'}
                assert 'TEMPORARY_STOP_TEXT' not in json.dumps(request)
                assert all(m.get('content') != 'fixture hold stream' for m in request['messages']), 'cancelled user prompt leaked into the next model request'
                assert 'TEMPORARY_DISCONNECT_TEXT' not in json.dumps(request)
                message = dict(role='assistant', content=replies[prompt])
                finish = 'stop'
            if request.get('stream'):
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.end_headers()
                for index, call in enumerate(message.get('tool_calls', [])):
                    call['index'] = index
                self.event(message, finish)
                self.wfile.write(b'data: [DONE]\n\n')
            else:
                body = json.dumps(dict(choices=[dict(message=message, finish_reason=finish)])).encode()
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as error:
            self.server.errors.append(repr(error))

    def event(self, delta, reason):
        row = dict(choices=[dict(index=0, delta=delta, finish_reason=reason)])
        self.wfile.write(b'data: ' + json.dumps(row).encode() + b'\n\n')
        self.wfile.flush()


with tempfile.TemporaryDirectory(prefix='dunlin-stop-review-', dir=scratch) as folder, \
        http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as peer:
    root = Path(folder)
    home, data, work = (root / name for name in ('home', 'data', 'work'))
    for directory in (home, data, work):
        directory.mkdir(mode=0o700)
    catalog = lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        identities = response(lib.dc_identity_request(catalog, b'{"op":"list"}'))
        identity = os.fsencode(next(row['directory'] for row in identities if row['selected']))
    finally:
        lib.dc_identity_close(catalog)
    store = lib.dc_open(identity)
    assert store

    def request(**fields):
        return response(lib.dc_workspace_request(store, json.dumps(fields).encode()))

    try:
        model = dict(id='owned-model', name='Owned Stop fixture', endpoint=f'http://127.0.0.1:{peer.server_port}/v1',
                     model='fixture', protocolName='chat', maxOutput=256, authentication='none')
        request(op='config.save', revision=0, providers=[], models=[model])
        request(op='projects.create', id='owned-project', name='Owned Stop', path=str(work),
                model='owned-model', policy='ask', instructions='', context=[])
        assert lib.dc_add_chat(store, b'owned-chat', b'Owned Stop chat', os.fsencode(work))
        request(op='chats.update', id='owned-chat', field='model', value='owned-model')
    finally:
        lib.dc_close(store)

    peer.prompts, peer.errors, peer.release = [], [], threading.Event()
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    try:
        subprocess.run([executable, '--data-dir', str(data)],
                       env=dict(os.environ, HOME=str(home), TMPDIR=folder), check=True, timeout=65)
        rows = response(lib.dc_read_view(identity, b'{"op":"chat.messages","chat":"owned-chat"}'))
        contents = [row.get('content', '') for row in rows]
        assert 'KEPT_BEFORE_STOP' in contents and 'KEPT_AFTER_STOP' in contents, rows
        assert 'TEMPORARY_STOP_TEXT' not in json.dumps(rows), rows
        assert contents.count('COMPLETED_AFTER_RESUME') == 1
        assert contents.count('fixture resume stream') == 1
        assert 'TEMPORARY_DISCONNECT_TEXT' not in json.dumps(rows), rows
        outcomes = response(lib.dc_read_view(identity, b'{"op":"chat.outcomes","chat":"owned-chat"}'))
        assert [outcome['status'] for outcome in outcomes][:2] == [2, 2], outcomes  # AH_CANCELLED
        assert peer.prompts == ['fixture baseline', 'fixture hold review', 'fixture hold stream', 'fixture after stop', 'fixture resume stream', 'fixture resume stream']
        assert not peer.errors, peer.errors
        print('PASS fresh read keeps committed replies and omits stopped temporary text')
    finally:
        peer.release.set()
        peer.shutdown()
        assert not (work / 'forbidden-side-effect.txt').exists()
