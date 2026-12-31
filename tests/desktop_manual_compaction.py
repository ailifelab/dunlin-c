#!/usr/bin/env python3
"""DSH compactNow/manual compaction + summary-error hook regression on isolated C fixture."""
import ctypes as C, json, threading, http.server, socketserver, tempfile, pathlib, sqlite3, sys, shutil, os

sdk = pathlib.Path(sys.argv[1]).resolve()
lib = C.CDLL(str(sdk)); P = C.c_void_p; S = C.c_char_p
for n, a, r in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P), ('dc_messages', [P, S], P),
    ('json_tokener_parse', [S], P), ('dc_compactor_open', [P, S, P, C.c_int, P, S, C.c_size_t], P),
    ('dc_compactor_compact_now', [P, P, P, P, S, C.POINTER(C.c_char_p), S, C.c_size_t], C.c_int),
    ('dc_compactor_summary_error_hook', [P, P, P], None),
]:
    f = getattr(lib, n); f.argtypes = a; f.restype = r

class ModelConfig(C.Structure):
    _fields_ = [('base_url', S), ('model', S), ('key_env', S), ('timeout_ms', C.c_long),
                ('stream', C.c_int), ('max_response_bytes', C.c_size_t), ('http', P)]
class ProtocolOptions(C.Structure):
    _fields_ = [('protocol', C.c_int), ('max_tokens', C.c_uint), ('has_temperature', C.c_int),
                ('temperature', C.c_double), ('required_tool', S), ('reasoning_effort', C.c_int),
                ('reasoning_supported', C.c_uint), ('show_reasoning', C.c_int), ('user', P),
                ('reasoning', P), ('metrics', P), ('http', P), ('anthropic_version', S),
                ('chat_metadata_complete', C.c_int)]
class ModelEvents(C.Structure):
    _fields_ = [('user', P), ('cancelled', P), ('delta', P)]
class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', C.CFUNCTYPE(None, P, S, S)), ('approve', P), ('cancelled', P)]

events = []
@C.CFUNCTYPE(None, P, S, S)
def on_event(_, name, body):
    events.append(((name or b'').decode(), (body or b'').decode()))
hooks = Hooks(None, on_event, None, None)
requests = []
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers['Content-Length']))); requests.append(req)
        last = req['messages'][-1]['content']
        if isinstance(last, str) and last.startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
            if getattr(self.server, 'fail_summary_once', False):
                self.server.fail_summary_once = False
                self.send_error(503); return
            answer = json.dumps({'facts': [{'label': 'CODE', 'value': 'CODE=ORCHID-731'}]}) if any('CODE=ORCHID-731' in str(m.get('content')) for m in req['messages']) else 'summary text'
        else:
            answer = 'answer'
        body = json.dumps({'choices': [{'index': 0, 'message': {'role': 'assistant', 'content': answer}, 'finish_reason': 'stop'}]}).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json'); self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)

class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
server = Server(('127.0.0.1', 0), Model); threading.Thread(target=server.serve_forever, daemon=True).start()

def val(p):
    assert p
    try: return json.loads(C.string_at(p))
    finally: lib.dc_free(p)

with tempfile.TemporaryDirectory(prefix='dunlin-manual-compact-') as tmp:
    root = pathlib.Path(tmp); state = root/'state'; state.mkdir(mode=0o700); work = root/'work'; work.mkdir()
    db = lib.dc_open(str(state).encode()); assert db
    assert lib.dc_add_chat(db, b'manual', b'manual', str(work).encode())
    cfg = {'base_url': f'http://127.0.0.1:{server.server_port}/v1', 'model': 'fixture', 'protocol': 'chat',
           'stream': False, 'max_tokens': 128, 'desktop_tools': 'noTools',
           'desktop_context': dict(modelLimit=65536, deploymentLimit=0, selectedLimit=65536,
               outputLimit=512, requestedOutput=128, reserve=128, strategy='semantic', automatic=False,
               threshold=.8, retainTurns=2, summaryOutput=128)}
    long_turn1 = 'Turn 1: CODE=ORCHID-731. never delete /srv/orchid. ' + ' filler' * 500 + ' ZYXWV_MIDDLE_MARKER'
    long_turn2 = 'Turn 2: CODED=123. keep order. ' + ' more' * 400
    for text in (long_turn1, long_turn2):
        out = val(lib.dc_run(db, b'manual', json.dumps(cfg).encode(), text.encode(), None))
        assert out['status'] == 'completed', out
    settings = json.dumps(cfg['desktop_context']).encode()
    j = lib.json_tokener_parse(settings); assert j
    err = C.create_string_buffer(256)
    comp = lib.dc_compactor_open(db, b'manual', j, 0, C.byref(hooks), err, 256); assert comp, err.value
    hook_calls = []
    @C.CFUNCTYPE(C.c_int, P, S)
    def summary_hook(_, payload):
        hook_calls.append(json.loads(C.string_at(payload)))
        return 1
    lib.dc_compactor_summary_error_hook(comp, C.cast(summary_hook, P), None)
    model = ModelConfig(cfg['base_url'].encode(), b'fixture', None, 20000, 0, 0, None)
    opts = ProtocolOptions(); opts.protocol = 0; opts.max_tokens = 128; ev = ModelEvents()
    result = C.c_char_p(); error = C.create_string_buffer(256)
    server.fail_summary_once = True
    before_summaries = len(requests)
    rc = lib.dc_compactor_compact_now(comp, C.byref(model), C.byref(opts), C.byref(ev), b'cmd-1', C.byref(result), error, 256)
    assert rc == 0, (rc, error.value)
    data = json.loads(result.value.decode())
    assert data['compactionId'] and data['recordId'] >= 1 and data['sourceCount'] == 2, data
    assert data['summary'] and data['afterBytes'] < data['beforeBytes'], data
    assert hook_calls and hook_calls[0].get('status'), hook_calls
    assert len(requests) - before_summaries >= 2, 'summary error hook did not cause retry'
    names = [n for n, _ in events if n.startswith('compaction/')]
    assert names == ['compaction/start', 'compaction/summary-error', 'compaction/summary', 'compaction/end'], names
    con = sqlite3.connect(state/'conversations.sqlite')
    assert con.execute('select count(*) from compaction_records where chat=? and status="committed"', ('manual',)).fetchone()[0] == 1
    assert con.execute('select count(*) from manual_compactions where chat=?', ('manual',)).fetchone()[0] == 1
    con.close()
    canonical_before = val(lib.dc_messages(db, b'manual'))
    out = val(lib.dc_run(db, b'manual', json.dumps(cfg).encode(), b'Turn 3: after manual', None))
    assert out['status'] == 'completed', out
    texts = [str(m.get('content') or '') for m in requests[-1]['messages']]
    assert any('Earlier conversation checkpoint' in t for t in texts), texts[:3]
    assert long_turn1 not in '\n'.join(texts), 'manual checkpoint did not replace the old full turn'
    canonical_after = val(lib.dc_messages(db, b'manual'))
    assert canonical_after[:len(canonical_before)] == canonical_before, 'manual compaction mutated canonical history'
    print('PASS DSH manual compaction lifecycle, summary-error hook retry, persisted projection and canonical preservation')
