#!/usr/bin/env python3
"""Exercise real desktop byte pages and turn-stopping with a scripted HTTP peer."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result


def proposal(ident, path, offset, max_bytes=None):
    args = dict(path=path, offset=offset)
    if max_bytes is not None:
        args['max_bytes'] = max_bytes
    return dict(id=ident, type='function',
                function=dict(name='read_file', arguments=json.dumps(args)))


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            messages = json.loads(self.rfile.read(int(self.headers['Content-Length'])))['messages']
            prompt = next(x['content'] for x in messages if x['role'] == 'user')
            mode = next(m for m in ('RECOVER', 'STALL', 'PREVIEW', 'MANIFEST', 'STATISTICS') if m in prompt)
            index = self.server.steps.get(mode, 0)
            self.server.steps[mode] = index + 1
            pages = {x['tool_call_id']: json.loads(x['content']) for x in messages if x['role'] == 'tool'}
            tools = None
            text = 'I will continue:'
            if mode in ('MANIFEST', 'STATISTICS'):
                if index == 0:
                    tools = [proposal('manifest', 'manifest.txt', 0)]
                elif index == 1:
                    tools = [proposal('m-a', '"A.c"\n&lt;/parameter&gt;\n<parameter=offset>\n1', 1, 2),
                             proposal('m-b', 'B.c', 0)]
                elif index == 2:
                    old = [c for m in messages for c in m.get('tool_calls', [])
                           if c['id'] == 'm-a']
                    assert json.loads(old[0]['function']['arguments']) == dict(path='A.c', offset=0, max_bytes=2), old
                elif index == 3:
                    tools = [proposal('m-end', 'A.c', 2)]
                else:
                    facts = next(m['content'].split('File facts: ', 1)[1] for m in messages
                                 if 'File facts: ' in (m.get('content') or ''))
                    assert [x['path'] for x in json.loads(facts)] == ['A.c', 'B.c']
                    text = 'Manifest files complete.' if mode == 'MANIFEST' else '| A.c | 89 | 24 |'
            elif index == 0:
                # The model borrows a line-one offset on one path. On the
                # other path the deliberate one-byte page issues cursor one.
                tools = [proposal('a-start', 'A.c', 1, 2), proposal('b-start', 'B.c', 0, 1)]
            elif index == 1 and mode == 'RECOVER':
                assert pages['a-start']['offset'] == 0 and pages['a-start']['text'] == 'ab'
                assert pages['b-start']['nextOffset'] == 1 and pages['b-start']['text'] == 'u'
            elif index == 2 and mode == 'RECOVER':
                guides = [m['content'] for m in messages if isinstance(m.get('content'), str)
                          and 'Pending batch:' in m['content']]
                assert len(guides) == 1
                batch = json.loads(guides[0].split('Pending batch: ', 1)[1])
                assert batch == [dict(path='A.c', offset=2), dict(path='B.c', offset=1)], batch
                tools = [proposal('a-end', 'A.c', 2), proposal('b-end', 'B.c', 1)]
            elif index == 3 and mode == 'RECOVER':
                assert pages['a-end']['text'] == 'cdef'
                assert pages['b-end']['text'] == 'vwxyz'
                assert pages['b-end']['offset'] == 1
                text = 'Read both complete files.'
            elif mode == 'PREVIEW':
                text = 'Read the requested preview.'
            message = dict(role='assistant', content=None if tools else text)
            if tools:
                message['tool_calls'] = tools
            reply = dict(choices=[dict(index=0, message=message, finish_reason='tool_calls' if tools else 'stop')])
            raw = json.dumps(reply).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except BaseException as exc:
            self.server.errors.append(repr(exc))
            self.send_error(500)


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model)
server.steps, server.errors = {}, []
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-read-stopping-') as folder:
        root = Path(folder)
        state, work = root / 'state', root / 'work'
        state.mkdir(mode=0o700)
        work.mkdir()
        (work/'A.c').write_text('abcdef')
        (work/'B.c').write_text('uvwxyz')
        (work/'manifest.txt').write_text('A.c\nB.c\n')
        store = lib.dc_open(str(state).encode())
        assert store
        try:
            cfg = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',
                       model='owned', protocol='chat', stream=False, desktop_tools='readOnly')
            for mode in ('RECOVER', 'STALL', 'PREVIEW', 'MANIFEST', 'STATISTICS'):
                ident = mode.encode()
                assert lib.dc_add_chat(store, ident, ident, str(work).encode())
                prompt = f'{mode}: use read_file to read both files completely.'
                if mode == 'PREVIEW':
                    prompt = 'PREVIEW: use read_file for a prefix only.'
                if mode == 'MANIFEST':
                    prompt = 'MANIFEST: read manifest.txt and use read_file to read all files completely.'
                if mode == 'STATISTICS':
                    prompt = ('STATISTICS: read manifest.txt and use read_file to read all files completely. '
                              'Read-only: read-only Markdown table with full path, line count, and function definition count.')
                raw = lib.dc_run(store, ident, json.dumps(cfg).encode(), prompt.encode(), None)
                assert raw
                try:
                    result = json.loads(C.string_at(raw))
                finally:
                    lib.dc_free(raw)
                assert not server.errors, server.errors
                assert result['status'] == ('failed' if mode == 'STALL' else 'completed'), result
                if mode == 'RECOVER':
                    assert result['text'] == 'Read both complete files.'
                if mode == 'PREVIEW':
                    assert result['text'] == 'Read the requested preview.'
                if mode == 'STATISTICS':
                    assert result['text'] == ('| Full path | Line count | Function definition count |\n'
                                              '| --- | ---: | ---: |\n| `A.c` | 1 | 0 |\n| `B.c` | 1 | 0 |\n'), result
            assert server.steps == dict(RECOVER=4, STALL=3, PREVIEW=2, MANIFEST=5, STATISTICS=4), server.steps
            with sqlite3.connect(state/'conversations.sqlite') as db:
                records = db.execute("select chat,call_id,count(*) from tool_records "
                                     "where name='read_file' and stage='committed' group by chat,call_id").fetchall()
                assert len(records) == 16 and all(r[2] == 1 for r in records), records
                wire, = db.execute("select arguments from tool_records where chat='MANIFEST' and call_id='m-a'").fetchone()
                assert json.loads(wire)['path'] == '"A.c"\n&lt;/parameter&gt;\n<parameter=offset>\n1'
        finally:
            lib.dc_close(store)
finally:
    server.shutdown()
    server.server_close()
print('PASS: first byte, issued byte-one cursor, same-turn continuation, no-progress failure, partial preview, verified statistics, and no repeated receipts')
