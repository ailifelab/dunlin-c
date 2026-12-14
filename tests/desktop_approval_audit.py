#!/usr/bin/env python3
"""Real shared C grant decisions/effects with a deterministic loopback proposal.

The fixture explicitly approves its own write, never a live model command.
This tests audit persistence and fail-closed storage, not native UI authority.
"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
from threading import Thread
from desktop_fixture_sqlite import isolated_sqlite as sqlite3

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in [('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
                          ('dc_workspace_request', [P, S], P), ('dc_read_view', [S, S], P),
                          ('dc_add_chat', [P, S, S, S], I), ('dc_delete_chat', [P, S], I),
                          ('dc_run', [P, S, S, S, P], P), ('dc_set_approval_audit_provider', [P, P], I)]:
    fn = getattr(lib, name); fn.argtypes, fn.restype = args, result
EV = C.CFUNCTYPE(None, P, S, S)
AP = C.CFUNCTYPE(I, P, S, S)
CA = C.CFUNCTYPE(I, P)
TA = C.CFUNCTYPE(I, P, S, S, C.POINTER(P))
class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', EV), ('approve', AP), ('cancelled', CA)]
class Provider(C.Structure):
    _fields_ = [('user', P), ('take', TA)]
malloc = C.CDLL(None).malloc; malloc.argtypes = [C.c_size_t]; malloc.restype = P
mode, pending, allow = 'manual', None, True
observations = []
source = dict(via='manual', firstApprovedAt=1796601600000, approvedBy='owned-identity')
@EV
def event(*_): pass
@CA
def cancelled(*_): return 0
@AP
def approve(_, tool, args):
    global pending
    pending = (tool, args)
    return int(allow)
@TA
def take(_, tool, args, output):
    global pending
    output[0] = None
    if pending != (tool, args): return 0
    pending = None
    if mode == 'callback-failure': return 0
    if mode == 'no-source': return 1
    metadata = dict(source, via=mode) if mode in ['manual', 'turn_class'] else dict(source, via='invented')
    raw = json.dumps(metadata).encode() + b'\0'
    ptr = malloc(len(raw)); assert ptr
    C.memmove(ptr, raw, len(raw)); output[0] = ptr
    return 1
hooks, provider = Hooks(None, event, approve, cancelled), Provider(None, take)
def decode(raw):
    assert raw
    try: return json.loads(C.string_at(raw))
    finally: lib.dc_free(raw)
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_): pass
    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if payload['messages'][-1]['role'] == 'user':
            args = dict(path='receipt.txt', text=payload['messages'][-1]['content'])
            message = dict(role='assistant', content=None, tool_calls=[dict(id='owned', type='function', function=dict(name='write_file', arguments=json.dumps(args)))])
            finish = 'tool_calls'
        else: message, finish = dict(role='assistant', content='settled'), 'stop'
        raw = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason=finish)])).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json'); self.send_header('Content-Length', str(len(raw))); self.end_headers(); self.wfile.write(raw)

with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as server:
    Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory(prefix='approval-audit-', dir=sys.argv[2]) as tmp:
            root = Path(tmp).resolve(); state = root/'state'; state.mkdir(mode=0o700)
            work = root/'work'; work.mkdir()
            store = lib.dc_open(os.fsencode(state)); assert store
            config = json.dumps(dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', model='owned', protocol='chat', stream=False)).encode()
            def request(op, **fields):
                reply = decode(lib.dc_workspace_request(store, json.dumps(dict(op=op, **fields)).encode()))
                assert reply['ok'], reply
                return reply.get('data')
            def run(chat, text, expected):
                assert lib.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
                result = decode(lib.dc_run(store, chat.encode(), config, text.encode(), C.byref(hooks)))
                assert result['status'] == expected, result
                row, = request('grants.list', chat=chat)
                observations.append(dict(chat=chat, result=result, grant=row))
                return row
            assert lib.dc_set_approval_audit_provider(store, C.byref(provider))
            manual = run('manual', 'FIRST', 'completed')
            assert manual['allowed'] and manual['audit'] == source
            mode = 'turn_class'
            hit = run('class', 'SECOND', 'completed')
            assert hit['allowed'] and hit['audit'] == dict(source, via='turn_class')
            assert (work/'receipt.txt').read_text() == 'SECOND'
            sql = sqlite3.connect(state/'conversations.sqlite')
            sql.execute("CREATE TRIGGER owned_fail_audit BEFORE INSERT ON grant_decision_audit BEGIN SELECT RAISE(ABORT,'owned audit fault'); END"); sql.commit()
            failed = run('storage', 'MUST_NOT_WRITE', 'denied')
            assert not failed['allowed'] and 'audit' not in failed and (work/'receipt.txt').read_text() == 'SECOND'
            sql.execute('DROP TRIGGER owned_fail_audit'); sql.commit()
            for mode in ['malformed', 'callback-failure']:
                failed = run(mode, 'MUST_NOT_WRITE', 'denied')
                assert not failed['allowed'] and 'audit' not in failed and (work/'receipt.txt').read_text() == 'SECOND'
            mode, allow = 'no-source', False
            denied = run('deny', 'MUST_NOT_WRITE', 'denied')
            assert not denied['allowed'] and 'audit' not in denied
            allow = True
            plain = run('legacy', 'PLAIN', 'completed')
            assert plain['allowed'] and 'audit' not in plain
            assert lib.dc_set_approval_audit_provider(store, None)
            assert lib.dc_delete_chat(store, b'manual')
            assert sql.execute('SELECT COUNT(*) FROM grant_decision_audit WHERE grant_id=?', (manual['id'],)).fetchone() == (0,)
            assert sql.execute('SELECT COUNT(*) FROM grant_decision_audit').fetchone() == (1,)
            sql.close(); lib.dc_close(store)
            store = lib.dc_open(os.fsencode(state)); assert store
            assert request('grants.list', chat='class')[0]['audit'] == hit['audit']
            lib.dc_close(store)
            # A legacy read-only view must not create the audit schema or claim a source.
            sql = sqlite3.connect(state/'conversations.sqlite'); sql.execute('DROP TRIGGER grant_audit_delete'); sql.execute('DROP TABLE grant_decision_audit'); sql.commit()
            legacy = decode(lib.dc_read_view(os.fsencode(state), b'{"op":"grants.list","chat":"class"}'))
            assert legacy['ok'] and 'audit' not in legacy['data'][0]
            assert not sql.execute("SELECT 1 FROM sqlite_master WHERE name='grant_decision_audit'").fetchone()
            sql.close()
        print(json.dumps(dict(pass_=True, observations=observations, scope='shared C actual effects and atomic audit, no native UI/model acceptance'), indent=2))
    finally: server.shutdown()
