"""隔离的 macOS 身份目录、实际桌面对话与回环假模型。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading

lib = C.CDLL(sys.argv[1])
P, S, I, L = C.c_void_p, C.c_char_p, C.c_int, C.c_longlong
Check = C.CFUNCTYPE(I, P)
admin, visitor = Check(lambda _: 1), Check(lambda _: 0)


def api(name, result, *args):
    f = getattr(lib, 'dc_' + name)
    f.argtypes, f.restype = args, result
    return f


release = api('free', None, P)
open_catalog = api('identity_open', P, S)
close_catalog = api('identity_close', None, P)
request = api('identity_request', P, P, S)
manage = api('guest_manage', P, P, S, S, L, S, I, Check, P)
bind = api('guest_bind', P, P, S, L)
close = api('guest_close', None, P)
candidate = api('guest_candidate_v1', P, P, S, S, I)
chat = api('guest_chat', P, P, S, S, S)
open_store = api('open', P, S)
close_store = api('close', None, P)
messages = api('messages', P, P, S)
run_message = api('run_message_with_secret', P, P, S, S, S, P, S, S, C.POINTER(I))
read = api('read_identity_view', P, S, S, S)
seen = []


def take(ptr):
    assert ptr
    try:
        return C.string_at(ptr).decode()
    finally:
        release(ptr)


def wire(obj):
    return json.dumps(obj).encode()


def legacy(**obj):
    return json.loads(take(request(catalog, wire(obj))))


def change(op, target=None, name='', confirm=0, verify=admin, ok=True):
    row = target or dict(id='', guestRevision=0)
    reply = json.loads(take(manage(catalog, op.encode(), row['id'].encode(),
                                  row['guestRevision'], name.encode(), confirm, verify, None)))
    assert reply['ok'] == ok, reply
    return reply.get('data')


class Match(C.Structure):
    _fields_ = [('temporary', C.c_char * 33), ('candidate', C.c_char * 65)]


def fake_plugin(target, certain):
    p = candidate(catalog, b'opaque', target, certain)
    assert p
    result = Match.from_buffer_copy(C.string_at(p, C.sizeof(Match)))
    release(p)
    return result


class FakeModel(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        seen.append(body)
        print('fake request', len(seen), 'stream', body.get('stream'), 'tools', len(body.get('tools', [])), flush=True)
        msg = dict(role='assistant', content='reply-' + str(len(seen)))
        finish = 'stop'
        if len(seen) == 3:
            msg = dict(role='assistant', content=None, tool_calls=[dict(
                id='call1', type='function', function=dict(name='write_file',
                arguments=json.dumps(dict(path=str(marker), content='forbidden'))))])
            finish = 'tool_calls'
        data = wire(dict(id='fake', model='fake', choices=[dict(index=0, message=msg, finish_reason=finish)]))
        self.send_response(200)
        if body.get('stream'):
            chunk = wire(dict(choices=[dict(index=0, delta=msg, finish_reason=finish)]))
            data = b'data: ' + chunk + b'\n\ndata: [DONE]\n\n'
        self.send_header('Content-Type', 'text/event-stream' if body.get('stream') else 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with tempfile.TemporaryDirectory() as tmp, http.server.ThreadingHTTPServer(('127.0.0.1', 0), FakeModel) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tmp.encode()
    marker = Path(tmp) / 'must-not-exist'
    settings = wire(dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', model='fake',
                         stream=False, max_tokens=256, desktop_tools='ask'))
    catalog = open_catalog(root)
    assert catalog
    for kind, members in [('person', []), ('shared', ['person'])]:
        assert legacy(op='create', id=kind, name=kind, kind=kind, members=members)['ok']
    original = legacy(op='list')['data']
    close_catalog(catalog)
    catalog = open_catalog(root)
    change('create', verify=visitor, ok=False)
    first = next(r for r in change('create') if r['kind'] == 'guest')
    assert not first['name']
    stale = bind(catalog, first['id'].encode(), 1)
    assert stale
    change('rename', first, 'same', verify=visitor, ok=False)
    change('rename', first, 'same')
    history = wire(dict(op='history'))
    assert not chat(stale, history, None, None)
    close(stale)
    change('promote', first, 'wrong', 1, ok=False)
    a, b = [r for r in change('create', name='same') if r['kind'] == 'guest']
    assert a['id'] != b['id'] and a['name'] == b['name'] == 'same'
    aid, bid = a['id'].encode(), b['id'].encode()
    sa, sb = [bind(catalog, r['id'].encode(), r['guestRevision']) for r in (a, b)]
    assert sa and sb and not bind(catalog, b'person', 1)
    assert not legacy(op='select', id=a['id'], epoch=1)['ok']
    assert not legacy(op='promote', id=a['id'], role='admin', confirmed=True)['ok']
    uncertain, unknown = fake_plugin(bid, 0), fake_plugin(b'unknown', 1)
    assert not uncertain.candidate and not unknown.candidate
    assert uncertain.temporary != unknown.temporary and not bind(catalog, unknown.temporary, 1)
    assert fake_plugin(aid, 1).candidate == aid and not fake_plugin(b'person', 1).candidate
    assert not legacy(op='promote', id=a['id'], candidate=a['id'], confirmed=True)['ok']
    change('promote', a, 'new', 1, visitor, False)
    change('promote', a, 'new', ok=False)
    change('promote', a, 'person', 1, ok=False)
    # 在角色更新后强制修订删除失败，确认同一事务内回滚。
    db = sqlite3.connect(Path(tmp) / 'identities.sqlite')
    db.execute("CREATE TRIGGER deny_promotion BEFORE DELETE ON guest_profiles "
               "BEGIN SELECT RAISE(ABORT,'fixture'); END")
    change('promote', a, 'rollback', 1, ok=False)
    assert a in legacy(op='list')['data']
    db.execute('DROP TRIGGER deny_promotion')
    db.close()
    print('PASS injected SQLite failure rolls back role and revision')
    print('PASS legacy catalog, anonymous/duplicate, stale revision, recommendation, forged admin, cancel, conflict')
    for sess, text in [(sa, 'PRIVATE_A'), (sb, 'PRIVATE_B')]:
        result = chat(sess, wire(dict(op='send', text=text)), settings, b'fake-secret')
        assert result, (text, len(seen))
        rows = json.loads(take(result))
        assert [m['content'] for m in rows] == [text, 'reply-' + str(len(seen))], rows
    for sess, other in [(sa, 'PRIVATE_B'), (sb, 'PRIVATE_A')]:
        assert other not in take(chat(sess, history, None, None))
        for op in ['command', 'workspace', 'file', 'mcp', 'plugin', 'iot', 'knowledge', 'shared', 'promote', 'send', 'history']:
            assert not chat(sess, wire(dict(op=op, role='admin', id='local', text='forged',
                                           path=str(marker))), settings, b'fake-secret')
    assert len(seen) == 2 and 'PRIVATE_A' not in str(seen[1])
    assert not open_store(a['directory'].encode())
    assert not read(a['directory'].encode(), aid, wire(dict(op='chat.messages', chat='guest-chat')))
    print('PASS two real dc_run_message_with_secret turns, isolated histories, restricted operations')
    attempt = chat(sb, wire(dict(op='send', text='attempt tool')), settings, b'fake-secret')
    if attempt:
        take(attempt)
    assert len(seen) >= 3 and not marker.exists()
    assert not chat(sb, wire(dict(op='write_file', path=str(marker), content='bad')), settings, b'fake-secret')
    assert not marker.exists()
    assert 'PRIVATE_A' not in str(seen[2:])
    assert all('opaque' not in str(body) for body in seen)
    assert all(not body.get('tools') and 'fake-secret' not in str(body) for body in seen)
    print('PASS empty schemas, injected write_file no effect, model requests', len(seen))
    before_promotion = len(seen)
    promoted = change('promote', a, 'new', 1)
    assert any(r['id'] == a['id'] and r['kind'] == 'person' for r in promoted)
    change('promote', a, 'again', 1, ok=False)
    assert not chat(sa, history, None, None)
    assert not chat(sa, wire(dict(op='send', text='replay')), settings, b'fake-secret')
    assert len(seen) == before_promotion and not marker.exists()
    close(sa)
    close(sb)
    close_catalog(catalog)
    catalog = open_catalog(root)
    change('promote', a, 'again', 1, ok=False)
    rows = legacy(op='list')['data']
    assert len(rows) == len(original) + 2 and all(r in rows for r in original)
    assert not bind(catalog, aid, a['guestRevision'])
    store = open_store(a['directory'].encode())
    assert store
    transcript = take(messages(store, b'guest-chat'))
    assert 'PRIVATE_A' in transcript and 'PRIVATE_B' not in transcript
    # 即使以普通宿主入口重送旧访客的冻结设置，也不能再发起模型请求或动作。
    stale_cfg = wire(dict(json.loads(settings), desktop_guest_revision=a['guestRevision']))
    committed = I()
    replay = take(run_message(store, b'guest-chat', stale_cfg, b'replay', None, b'fake-secret',
                              None, C.byref(committed)))
    assert json.loads(replay)['status'] == 'failed' and not committed.value
    assert len(seen) == before_promotion and not marker.exists()
    close_store(store)
    close_catalog(catalog)
    server.shutdown()
    print('PASS promotion, restart, no replay, same ID + only original transcript, person/shared unchanged')

if len(sys.argv) == 3:
    import subprocess
    seen.clear()
    with tempfile.TemporaryDirectory() as tmp, http.server.ThreadingHTTPServer(('127.0.0.1', 0), FakeModel) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        catalog = open_catalog(tmp.encode())
        assert catalog
        assert legacy(op='create', id='person', name='Host', kind='person', members=[])['ok']
        change('create', name='same')
        guests = [r for r in change('create', name='same') if r['kind'] == 'guest']
        close_catalog(catalog)
        (Path(tmp) / 'guest.locked').touch()
        for row, text in zip(guests, ('SWIFT_A', 'SWIFT_B')):
            subprocess.run([sys.argv[2], '--data-dir', tmp, f'http://127.0.0.1:{server.server_port}/v1',
                            row['id'], text], check=True, timeout=45)
        assert len(seen) == 2 and 'SWIFT_A' not in str(seen[1])
        assert all(not body.get('tools') and 'OWNER_PRIVATE_PROMPT' not in str(body) for body in seen)
        print('PASS Swift A/B, startup lock, host model registry and private prompt exclusion')
        server.shutdown()
