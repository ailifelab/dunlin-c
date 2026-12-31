#!/usr/bin/env python3
"""Actual Desktop C admission/control/effects with a finite loopback model.

Only exact predeclared fixture writes are approved; no live model or shell
command is approved. This is not native GUI or real-model acceptance.
"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import threading
import traceback

lib = C.CDLL(sys.argv[1])
root = Path(sys.argv[2]).resolve()
root.mkdir(mode=0o700)
(root / 'OWNER').write_text('Exact-grant Desktop C lifecycle fixture; main task owns archival/cleanup.\n')
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_workspace_request', [P, S], P), ('dc_run', [P, S, S, S, P], P),
    ('dc_open_agent_worker', [P], P), ('dc_set_grant_cancellation', [P, P], C.c_int),
    ('dl_grant_cancellation_open', [], P), ('dl_grant_cancellation_close', [P], None),
    ('dl_grant_cancellation_request', [P, C.c_uint64], C.c_int),
    ('dl_grant_cancellation_requested', [P], C.c_int),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result
EV, AP, CA = C.CFUNCTYPE(None, P, S, S), C.CFUNCTYPE(C.c_int, P, S, S), C.CFUNCTYPE(C.c_int, P)
class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', EV), ('approve', AP), ('cancelled', CA)]

data, work = root / 'data', root / 'project'
data.mkdir(mode=0o700); work.mkdir()
store = lib.dc_open(os.fsencode(data)); assert store
current, captured, errors, results, controls = {}, [], [], [], []
def write(name, value):
    (root / name).write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n')
def value(ptr):
    assert ptr
    try: return json.loads(C.string_at(ptr))
    finally: lib.dc_free(ptr)
def sql(query, args=()):
    with sqlite3.connect('file:' + str(data / 'conversations.sqlite') + '?mode=ro', uri=True) as db:
        db.row_factory = sqlite3.Row
        return [dict(row) for row in db.execute(query, args)]
def control():
    p = lib.dl_grant_cancellation_open(); assert p
    controls.append(p)
    return p
def request(p, grant): return lib.dl_grant_cancellation_request(p, grant)

@EV
def event(_, name, payload):
    try:
        name, payload = name.decode(), payload.decode()
        current['events'].append([name, payload])
        if name == 'tool.pre_execute' and current['mode'] == 'cancel-before-effect':
            assert request(current['control'], current['grants'][-1]) == 1
        if name in ('tool.post_execute', 'tool.outcome_unknown') and current.get('control'):
            gid = current['grants'][-1]
            assert request(current['control'], gid) == 0, 'grant remained active at settled event'
            current['retired'].append(gid)
    except BaseException: errors.append(traceback.format_exc())

@AP
def approve(_, name, arguments):
    try:
        name, arguments = name.decode(), json.loads(arguments)
        index = len(current['grants'])
        assert name == 'write_file' and arguments == current['writes'][index]
        rows = sql('SELECT id,status,allowed FROM grant_records WHERE chat=? ORDER BY id DESC LIMIT 1',
                   (current['chat'],))
        assert len(rows) == 1 and rows[0]['status'] == 'awaiting'
        gid = rows[0]['id']; current['grants'].append(gid)
        assert sql('SELECT id FROM tool_records WHERE grant_id=? AND chat=? AND name=?',
                   (gid, current['chat'], name)), 'missing durable pending record association'
        if current.get('control'):
            assert request(current['foreign'], gid) == 0
            for old_control, old_id in current.get('stale', []):
                assert request(old_control, old_id) == 0
                assert not lib.dl_grant_cancellation_requested(current['control'])
            if index:
                assert request(current['control'], current['grants'][0]) == 0
            if current['mode'] == 'cancel-during-review':
                assert request(current['control'], gid) == 1
        return int(current['mode'] != 'deny')
    except BaseException:
        errors.append(traceback.format_exc()); return 0

@CA
def cancelled(_): return 0  # Cancellation must come through the actual injected C control.
hooks = Hooks(None, event, approve, cancelled)

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_): pass
    def do_POST(self):
        try:
            assert not self.headers.get('Authorization')
            raw = self.rfile.read(int(self.headers['Content-Length']))
            request_body = json.loads(raw); captured.append(request_body)
            (root / ('http-%03d.json' % len(captured))).write_bytes(raw)
            last = request_body['messages'][-1]
            if last['role'] == 'user':
                calls = [dict(id='write-' + str(i), type='function',
                    function=dict(name='write_file', arguments=json.dumps(args)))
                    for i, args in enumerate(current['writes'])]
                message = dict(role='assistant', content=None, tool_calls=calls)
                finish = 'tool_calls'
            else:
                if current.get('control'):
                    assert all(request(current['control'], g) == 0 for g in current['grants'])
                message, finish = dict(role='assistant', content='Observed fixture receipts.'), 'stop'
            body = json.dumps(dict(choices=[dict(index=0, message=message, finish_reason=finish)])).encode()
            self.send_response(200); self.send_header('Content-Length', str(len(body)))
            self.end_headers(); self.wfile.write(body)
        except BaseException:
            errors.append(traceback.format_exc()); self.close_connection = True

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Peer)
threading.Thread(target=server.serve_forever, daemon=True).start()
cfg = json.dumps(dict(base_url='http://127.0.0.1:%d/v1' % server.server_port,
    model='owned-grant-control-fixture', protocol='chat', stream=False, desktop_tools='ask',
    timeout_ms=5000, task_timeout_ms=10000, tool_timeout_ms=3000)).encode()
if sys.platform == 'darwin':
    # 本用例逐笔核对 write_file 的授权与撤回，须显式选用声明该工具的兼容档位。
    cfg = json.dumps(dict(json.loads(cfg), desktop_file_profile='dsh-rc3')).encode()
def run(chat, count=1, mode='allow', target=None, token=None, stale=()):
    global current
    assert lib.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
    current = dict(chat=chat, mode=mode, control=token, foreign=foreign, stale=stale,
        writes=[dict(path=chat + '-' + str(i) + '.txt', text=chat + ':' + str(i),
                     expected_sha256='new') for i in range(count)], grants=[], retired=[], events=[])
    writer = target or store
    assert lib.dc_set_grant_cancellation(writer, token)
    start = len(captured)
    outcome = value(lib.dc_run(writer, chat.encode(), cfg, b'Perform only the declared fixture writes.', C.byref(hooks)))
    assert not errors, errors
    record = dict(chat=chat, outcome=outcome, http=len(captured)-start,
        grants=sql('SELECT * FROM grant_records WHERE chat=? ORDER BY id', (chat,)),
        tools=sql('SELECT id,name,arguments,stage,outcome,grant_id FROM tool_records WHERE chat=? ORDER BY id', (chat,)),
        events=current['events'], retired=current['retired'], ids=list(current['grants']))
    results.append(record); write('results.json', results)
    return record
foreign = control()
try:
    a = control(); normal = run('normal', count=2, token=a)
    assert normal['outcome']['status'] == 'completed' and len(normal['ids']) == 2
    assert normal['retired'] == normal['ids'] and normal['http'] == 2
    assert all(row['status'] == 'expired' for row in normal['grants'])
    assert all((work / ('normal-%d.txt' % i)).read_text() == 'normal:%d' % i for i in range(2))
    b = control(); replacement = run('replacement', token=b, stale=[(a, normal['ids'][-1])])
    assert replacement['outcome']['status'] == 'completed' and (work/'replacement-0.txt').exists()
    assert not lib.dl_grant_cancellation_requested(b)
    for mode in ['cancel-during-review', 'cancel-before-effect']:
        c = control(); row = run(mode, mode=mode, token=c)
        assert row['outcome']['status'] == 'cancelled' and row['http'] == 1, row
        assert not (work/(mode+'-0.txt')).exists()
        assert request(c, row['ids'][0]) == 0
    c = control(); row = run('denied', mode='deny', token=c)
    # An explicit host/user refusal is a terminal admission denial. Returned
    # recoverable AH_DENIED observations are a different, unchanged Loop path.
    assert row['outcome']['status'] == 'denied' and row['http'] == 1, row
    assert row['tools'][0]['stage'] == 'denied' and row['tools'][0]['outcome'] == 'denied', row
    assert not (work/'denied-0.txt').exists() and request(c, row['ids'][0]) == 0
    legacy = run('legacy')
    assert legacy['outcome']['status'] == 'completed' and (work/'legacy-0.txt').exists()

    # Child worker keeps its explicit control after host and owner release it.
    c = lib.dl_grant_cancellation_open(); assert c
    assert lib.dc_set_grant_cancellation(store, c)
    worker = lib.dc_open_agent_worker(store); assert worker
    lib.dl_grant_cancellation_close(c)
    assert lib.dc_set_grant_cancellation(store, None)
    try:
        row = run('worker', mode='cancel-during-review', target=worker, token=c)
        assert row['outcome']['status'] == 'cancelled' and not (work/'worker-0.txt').exists()
    finally: lib.dc_close(worker)

    with sqlite3.connect(data/'conversations.sqlite') as db:
        db.execute("CREATE TRIGGER owned_end_fault BEFORE UPDATE OF status ON grant_records "
                   "WHEN NEW.status='expired' BEGIN SELECT RAISE(ABORT,'owned finalization fault'); END")
    recovery = []
    for chat, c in [('finalize-fault', control()), ('legacy-finalize-fault', None)]:
        row = run(chat, token=c)
        assert row['outcome']['status'] == 'unknown' and row['http'] == 1, row
        artifact = work/(chat+'-0.txt')
        assert artifact.read_text() == chat+':0'
        assert request(c, row['ids'][0]) == 0
        before = len(captured)
        retry = value(lib.dc_run(store, chat.encode(), cfg, None, C.byref(hooks)))
        # The effect and result are already committed; SQL grant finalization
        # failed afterwards. The existing cancelled checkpoint is returned on
        # resume, without another HTTP request or execution. NULL-host control
        # verifies the same unchanged recovery behavior in this run.
        assert retry == dict(status='cancelled', text='cancelled') and len(captured) == before, retry
        assert artifact.read_text() == chat+':0'
        recovery.append(dict(chat=chat, initial=row['outcome'], result=retry, additionalHTTP=0,
            artifactSHA256=hashlib.sha256(artifact.read_bytes()).hexdigest()))
    write('unknown-no-replay.json', recovery)
    with sqlite3.connect(data/'conversations.sqlite') as db: db.execute('DROP TRIGGER owned_end_fault')
    write('summary.json', dict(status='pass', cases=len(results), HTTP=len(captured), errors=errors,
        sdk=str(Path(sys.argv[1]).resolve()), sdkSHA256=hashlib.sha256(Path(sys.argv[1]).read_bytes()).hexdigest(),
        testSHA256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        limits='Actual C effects/control and scripted protocol; not native UI or real model acceptance.'))
    print('PASS actual Desktop control admission/retirement, next-call and replacement isolation, inherited ownership, cancellation, denial, NULL host and unknown/no replay')
finally:
    write('errors.json', errors)
    lib.dc_close(store)
    for c in controls: lib.dl_grant_cancellation_close(c)
    server.shutdown(); server.server_close()
