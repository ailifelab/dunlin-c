"""User-selected private drafts, immutable review, and real scoped Skill use."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, restype in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_delete_chat', [P, S], C.c_int), ('dc_messages', [P, S], P),
    ('dc_run', [P, S, S, S, P], P),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, restype


def encode(data):
    return json.dumps(data, ensure_ascii=False).encode()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


requests = []


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        body = encode(dict(choices=[dict(index=0, finish_reason='stop', message=dict(
            role='assistant', content='PRIVATE_SOURCE_ANSWER'))]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix='dunlin-skill-draft-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), Peer) as peer:
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    root = Path(directory)
    state, work = root/'state', root/'work'
    state.mkdir(mode=0o700)
    work.mkdir()
    db = lib.dc_open(os.fsencode(state))
    assert db

    def request(op, **fields):
        return take(lib.dc_workspace_request(db, encode(dict(op=op, **fields))))

    def accepted(op, **fields):
        value = request(op, **fields)
        assert value['ok'], (op, value)
        return value.get('data')

    config = encode(dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                         model='owned', protocol='chat', stream=False, desktop_tools='noTools'))

    def run(chat, prompt):
        result = take(lib.dc_run(db, chat.encode(), config, prompt.encode(), None))
        assert result['status'] == 'completed', result

    def source(chat):
        rows = take(lib.dc_messages(db, chat.encode()))
        return dict(chat=chat, sequence=rows[-1]['sequence'], sourceHash=rows[-1]['sourceHash'])

    def registry():
        return accepted('skills.list', scope='global', scopeID='')

    try:
        for chat in ('origin', 'revoked', 'other', 'empty'):
            assert lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
        run('origin', 'PRIVATE_SOURCE_PROMPT')
        run('revoked', 'PRIVATE_REVOKED_PROMPT')
        origin = source('origin')
        draft = accepted('skills.drafts.create', **origin)
        assert draft['revision'] == 1 and draft['source']['chat'] == 'origin'
        assert (draft['source']['start'], draft['source']['end']) == (0, 1)
        assert 'PRIVATE_SOURCE' not in json.dumps(draft)
        assert draft == accepted('skills.drafts.create', **origin)
        assert not registry()
        assert not request('skills.drafts.create', **dict(origin, sourceHash='00'*32))['ok']
        assert not request('skills.drafts.create', **dict(origin, sequence=0))['ok']
        assert not request('skills.drafts.create', **dict(origin, chat='empty'))['ok']
        assert not request('skills.drafts.approve', id=draft['id'], revision=1)['ok']

        fields = dict(title='Verified troubleshooting', applicability='For repeatable device checks',
                      steps=['Compare the known observation', 'Document the local result'],
                      checks=['Run an isolated verification'], redactions=['Omit local account labels'])
        edited = accepted('skills.drafts.update', id=draft['id'], revision=1, **fields)
        assert edited['revision'] == 2
        with closing(isolated_sqlite.connect(str(state/'conversations.sqlite'))) as private:
            saved_source, saved_content = private.execute(
                'SELECT source, content FROM skill_drafts WHERE id=?', (draft['id'],)).fetchone()
        assert 'PRIVATE_SOURCE' not in saved_source + saved_content
        assert json.loads(saved_content)['redactions'] == fields['redactions']
        assert not request('skills.drafts.update', id=draft['id'], revision=1, **fields)['ok']
        assert not request('skills.drafts.approve', id=draft['id'], revision=1)['ok']
        revoked = accepted('skills.drafts.create', **source('revoked'))
        revoked = accepted('skills.drafts.update', id=revoked['id'], revision=1, **fields)
        assert lib.dc_delete_chat(db, b'revoked')
        assert not request('skills.drafts.approve', id=revoked['id'], revision=2)['ok']
        run('origin', 'Later independent turn')
        assert accepted('skills.drafts.create', **origin) == edited

        lib.dc_close(db)
        db = lib.dc_open(os.fsencode(state))
        assert db and accepted('skills.drafts.get', id=draft['id']) == edited
        with closing(isolated_sqlite.connect(str(state/'conversations.sqlite'))) as fault:
            fault.execute("""CREATE TRIGGER owned_review_failure BEFORE UPDATE OF version ON skill_drafts
                             BEGIN SELECT RAISE(ABORT, 'Owned approval rollback fixture'); END""")
            fault.commit()
            failure = request('skills.drafts.approve', id=draft['id'], revision=2)
            assert failure.get('error') == 'storage_error', failure
            assert not registry()
            assert accepted('skills.drafts.get', id=draft['id']) == edited
            fault.execute('DROP TRIGGER owned_review_failure')
            fault.commit()
        installed = accepted('skills.drafts.approve', id=draft['id'], revision=2)
        assert installed == accepted('skills.drafts.approve', id=draft['id'], revision=2)
        [skill] = registry()
        assert not skill['enabled'] and len(skill['versions']) == 1
        assert 'PRIVATE_SOURCE' not in json.dumps(skill)
        assert fields['redactions'][0] not in json.dumps(skill)
        assert not request('skills.drafts.update', id=draft['id'], revision=2, **fields)['ok']
        run('other', 'Before explicit binding')
        assert not any('Compare the known observation' in m.get('content','') for m in requests[-1]['messages'])
        accepted('skills.bind', scope='chat', scopeID='other', mode='enable',
                 **{key:installed[key] for key in ('source','package','version')})
        run('other', 'After explicit binding')
        assert any('Compare the known observation' in m.get('content','') for m in requests[-1]['messages'])
        assert not any('PRIVATE_SOURCE_PROMPT' in m.get('content','') for m in requests[-1]['messages'])
    finally:
        lib.dc_close(db)
        peer.shutdown()
        worker.join()

print('PASS private completed-source draft, exact review, revoke, rollback, immutable disabled save and next-turn binding')
