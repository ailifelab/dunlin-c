"""Run native project grep admission and one correction through a local model peer."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading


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
            self.server.counts[case] += 1
            count = self.server.counts[case]
            if count == 1:
                assert messages[-1]['role'] == 'user'
                pattern = '[[:' if case == 'repeat' else '(?i)['
            elif count == 2:
                feedback = messages[-1]
                assert feedback['role'] == 'tool' and feedback['tool_call_id'] == 'grep-1', feedback
                assert feedback['content'].startswith(
                    'Invalid arguments. invalid POSIX extended regular expression.'), feedback
                pattern = '[a-' if case == 'repeat' else r'(?i)TICKET \d'
            else:
                assert case == 'repair' and count == 3, (case, count)
                output = messages[-1]
                assert output['role'] == 'tool' and output['tool_call_id'] == 'grep-2', output
                matches = json.loads(output['content'])['matches']
                assert matches == [dict(path='notes.txt', lineNumber=1, line='ticket 7')], matches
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


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_run', [P, S, S, S, P], P),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancel', Cancel)]


with tempfile.TemporaryDirectory(prefix='dunlin-grep-repair-') as directory, \
        http.server.HTTPServer(('127.0.0.1', 0), Peer) as server:
    server.counts = dict(repair=0, repeat=0)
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

    @Approve
    def approval(_, name, args):
        approvals.append((name, args))
        return 0

    hooks = Hooks(None, Event(), approval, Cancel())
    try:
        config = wire(dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port),
                           model='owned-grep-fixture', protocol='chat', stream=False, desktop_tools='ask'))
        for name, status, count in (('repair', 'completed', 3), ('repeat', 'failed', 2)):
            case = name.encode()
            assert sdk.dc_add_chat(store, case, case, os.fsencode(work))
            output = sdk.dc_run(store, case, config, case, C.byref(hooks))
            assert output
            try:
                reply = json.loads(C.string_at(output))
            finally:
                sdk.dc_free(output)
            assert not server.errors, server.errors
            assert (reply['status'], server.counts[name]) == (status, count), (name, reply, server.counts)
        assert not approvals and target.read_bytes() == b'ticket 7\n'
    finally:
        sdk.dc_close(store)
        server.shutdown()
        worker.join()
print('PASS grep syntax correction executes once, repeated malformed expression stops, and neither call requests write approval')
