#!/usr/bin/env python3
"""Real C admission/storage with a scripted model, not live-model acceptance."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading
from desktop_fixture_sqlite import isolated_sqlite as sqlite3

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
        ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_delete_chat', [P, S], C.c_int),
        ('dc_run', [P, S, S, S, P], P), ('dc_workspace_request', [P, S], P)]:
    fn = getattr(lib, name); fn.argtypes, fn.restype = args, result
EV, AP, CA = C.CFUNCTYPE(None, P, S, S), C.CFUNCTYPE(C.c_int, P, S, S), C.CFUNCTYPE(C.c_int, P)
class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', EV), ('approve', AP), ('cancelled', CA)]
approvals, requests = [], []
@EV
def event(*args): pass
@AP
def approve(_, name, args):
    # Fixed owned fixture only. No live model commands are approved here.
    assert name == b'write_file'
    value = json.loads(args)
    assert value['path'] == 'owned.txt' and value['text'] in ['saved', 'must-not-write']
    approvals.append(value)
    return 1
@CA
def cancelled(_): return 0
hooks = Hooks(None, event, approve, cancelled)
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        requests.append(request)
        last = request['messages'][-1]
        if last['role'] == 'user':
            msg = dict(role='assistant', content=None, tool_calls=[dict(id='call', type='function',
                function=dict(name='write_file', arguments=json.dumps(dict(path='owned.txt', text=last['content']))))])
            finish = 'tool_calls'
        else: msg, finish = dict(role='assistant', content='finished'), 'stop'
        body = json.dumps(dict(choices=[dict(index=0, message=msg, finish_reason=finish)])).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json'); self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model)
threading.Thread(target=server.serve_forever, daemon=True).start()
def take(ptr):
    assert ptr
    try: return json.loads(C.string_at(ptr))
    finally: lib.dc_free(ptr)
try:
    with tempfile.TemporaryDirectory(prefix='origin-admission-', dir=sys.argv[2]) as tmp:
        root = Path(tmp).resolve(); state = root / 'state'; state.mkdir(mode=0o700); work = root / 'work'; work.mkdir()
        store = lib.dc_open(str(state).encode()); assert store
        cfg = json.dumps(dict(base_url='http://127.0.0.1:%d/v1' % server.server_port,
                              model='fixture', protocol='chat', stream=False)).encode()
        def run(chat, text): return take(lib.dc_run(store, chat.encode(), cfg, text.encode(), C.byref(hooks)))
        assert lib.dc_add_chat(store, b'good', b'good', str(work).encode())
        first_result = run('good', 'saved'); print('Actual first result:', first_result, flush=True)
        assert first_result['status'] == 'completed', first_result
        assert (work / 'owned.txt').read_text() == 'saved'
        db = sqlite3.connect(state / 'conversations.sqlite')
        rows = db.execute('SELECT record,kind,source,package,version,capability FROM tool_record_origins').fetchall()
        assert len(rows) == 1 and rows[0][1:] == ('host', 'host', '', '', 'write_file'), rows
        rid = rows[0][0]
        stored_schema = json.loads(db.execute('SELECT schema FROM tool_record_schemas WHERE record=?', (rid,)).fetchone()[0])
        wire = next(x for x in requests[0]['tools'] if x['function']['name'] == 'write_file')
        assert stored_schema == wire and 'origin' not in wire
        old_approvals, old_requests = len(approvals), len(requests)
        db.execute("CREATE TRIGGER deny_origin BEFORE INSERT ON tool_record_origins "
                   "BEGIN SELECT RAISE(ABORT,'owned origin storage failure'); END")
        db.commit()
        assert lib.dc_add_chat(store, b'fault', b'fault', str(work).encode())
        result = run('fault', 'must-not-write')
        assert result['status'] == 'failed', result
        assert len(approvals) == old_approvals and len(requests) == old_requests + 1
        assert (work / 'owned.txt').read_text() == 'saved'
        assert db.execute('SELECT count(*) FROM tool_record_origins').fetchone()[0] == 1
        assert db.execute('SELECT count(*) FROM tool_record_schemas').fetchone()[0] == 1
        db.execute('DROP TRIGGER deny_origin'); db.commit()
        assert lib.dc_delete_chat(store, b'good')
        assert db.execute('SELECT count(*) FROM tool_record_origins').fetchone()[0] == 0
        db.close(); lib.dc_close(store)
        print('PASS actual schema-admission origin, unchanged wire schema, atomic origin/schema storage '
              'failure before approval/effect and exact chat deletion cleanup; scripted model only')
finally:
    server.shutdown(); server.server_close()
