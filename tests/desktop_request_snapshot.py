#!/usr/bin/env python3
"""Before/after actual desktop request, identity and audit boundary comparison.

Owned loopback model and data only; this is not real-model or native UI evidence.
The project inode and loopback port remain identical across the two candidates.
"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sqlite3
import sys
import threading

lib = C.CDLL(sys.argv[1])
stage, mode, target = Path(sys.argv[2]).resolve(), sys.argv[3], Path(sys.argv[4])
assert mode in ('before', 'after') and not target.exists()
state = stage / ('boundary-' + mode)
state.mkdir(mode=0o700)
work = stage / 'project'
work.mkdir(exist_ok=True)
(work / 'source.txt').write_text('Owned request snapshot boundary.\n')
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open', [S], P), ('dc_close', [P], None),
                          ('dc_free', [P], None), ('dc_workspace_request', [P,S], P),
                          ('dc_add_chat', [P,S,S,S], C.c_int), ('dc_messages', [P,S], P),
                          ('dc_run', [P,S,S,S,P], P),
                          ('dc_run_message_with_secret', [P,S,S,S,P,S,S,C.POINTER(C.c_int)], P)]:
    fn = getattr(lib, name); fn.argtypes, fn.restype = args, result

def value(ptr):
    assert ptr
    try: return json.loads(C.string_at(ptr))
    finally: lib.dc_free(ptr)

wire = []
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_POST(self):
        raw = self.rfile.read(int(self.headers['Content-Length']))
        wire.append(raw.decode())
        body = json.dumps(dict(choices=[dict(index=0, message=dict(role='assistant',
            content='Observed fixed request snapshot response.'), finish_reason='stop')])).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)

port_file = stage / 'boundary-port'
port = int(port_file.read_text()) if mode == 'after' else 0
server = http.server.ThreadingHTTPServer(('127.0.0.1', port), Peer)
if mode == 'before': port_file.write_text(str(server.server_port))
threading.Thread(target=server.serve_forever, daemon=True).start()
store = lib.dc_open(str(state).encode()); assert store
sql = sqlite3.connect('file:' + str(state / 'conversations.sqlite') + '?mode=ro', uri=True)
try:
    project = dict(op='projects.create', id='boundary-project', name='Boundary project',
        path=str(work), instructions='Preserve literal request identity and 中文 content.',
        model='', policy='ask', context=[])
    assert value(lib.dc_workspace_request(store, json.dumps(project).encode()))['ok']
    observed = {}
    for name, tools, native, context, messages in [
        ('absent', 'noTools', False, False, None),
        ('explicit', 'readOnly', False, True, None),
        ('explicit-count', 'readOnly', False, True, 64),
        ('native', 'noTools', True, True, None)]:
        assert lib.dc_add_chat(store, name.encode(), name.encode(), str(work).encode())
        cfg = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', model='fixed-fixture',
            protocol='chat', stream=False, max_tokens=128, desktop_tools=tools,
            desktop_profile_id='fixed-profile', desktop_credential_revision=0)
        if name != 'absent': cfg['system_prompt'] = 'Existing setting: 不改写。'
        if messages is not None: cfg['max_messages'] = messages
        if context:
            cfg['desktop_context'] = dict(modelLimit=32768, deploymentLimit=0, selectedLimit=32768,
                outputLimit=512, requestedOutput=128, reserve=128,
                strategy='recent', automatic=True, threshold=.8, retainTurns=1, summaryOutput=128)
        before = len(wire)
        for i in range(2):
            text = f'Boundary {name} input {i}: 中文 / literal JSON remains unchanged.'
            if native:
                accepted = C.c_int()
                result = value(lib.dc_run_message_with_secret(store, name.encode(),
                    json.dumps(cfg).encode(), text.encode(), None, b'', None, C.byref(accepted)))
                assert accepted.value
            else:
                result = value(lib.dc_run(store, name.encode(), json.dumps(cfg).encode(), text.encode(), None))
            assert result == dict(status='completed', text='Observed fixed request snapshot response.'), result
        assert len(wire) == before + 2
        rows = sql.execute('SELECT profile,snapshot,status FROM run_records WHERE chat=? ORDER BY rowid', (name,)).fetchall()
        assert len(rows) == 2 and all(x[2] == 'completed' for x in rows)
        observed[name] = dict(wire=wire[before:], runs=rows,
                             canonical=value(lib.dc_messages(store, name.encode())))
    # The differing owned state directory is transport/storage infrastructure;
    # preserve every other byte, including the already-hashed profile identity.
    def normalize(v):
        if isinstance(v, str):
            return v.replace(str(state), '<OWNED_STATE>').replace(
                str(state).replace('/', '\\/'), '<OWNED_STATE>')
        if isinstance(v, dict): return {k: normalize(x) for k, x in v.items()}
        if isinstance(v, (list, tuple)): return [normalize(x) for x in v]
        return v
    raw = json.dumps(normalize(observed), ensure_ascii=False, indent=2)
    target.write_text(raw + '\n')
    if mode == 'after':
        baseline = json.loads(Path(sys.argv[5]).read_text())
        actual = json.loads(raw)
        assert actual == baseline, 'wire/profile/audit/canonical boundary changed; inspect retained before/after'
    print('PASS 4 configurations / 8 actual C HTTP requests; exact wire, profile identity, audit and canonical boundary' +
          (' matches baseline' if mode == 'after' else ' baseline captured'))
finally:
    sql.close(); lib.dc_close(store); server.shutdown(); server.server_close()
