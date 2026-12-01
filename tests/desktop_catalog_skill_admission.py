"""Actual model requests respect exact, visible and unrevoked Skill dependencies."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import ssl
import sys
import tempfile
import threading

from desktop_catalog_bundle_fixture import create_artifact, encode, signed, signer
from desktop_catalog_native_fixture import native_catalog
from desktop_fixture_sqlite import isolated_sqlite

library, certificate, key = sys.argv[1:4]
os.environ['SSL_CERT_FILE'] = str(Path(certificate).resolve())
lib = C.CDLL(str(Path(library).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, restype in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_run', [P, S, S, S, P], P),
    ('dc_catalog_call', [P, S, P], P), ('dc_identity_open', [S], P),
    ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, restype


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, body):
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.respond(self.server.archives[self.path])

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.observed.append(request)
        last = request['messages'][-1]
        if last['role'] == 'user' and last['content'].startswith('freeze '):
            assert any(tool['function']['name'] == 'read_skill_resource' for tool in request['tools'])
            message = dict(role='assistant', content=None, tool_calls=[dict(
                id='owned-skill-read', type='function', function=dict(name='read_skill_resource',
                  arguments=json.dumps(dict(source='catalog:owned', package='root', path='SKILL.md'))))])
            finish = 'tool_calls'
        else:
            message, finish = dict(role='assistant', content='Owned model answer.'), 'stop'
        response = dict(choices=[dict(index=0, finish_reason=finish, message=message)])
        self.respond(encode(response))


with tempfile.TemporaryDirectory(prefix='dunlin-skill-admission-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), Peer) as peer, http.server.HTTPServer(('127.0.0.1', 0), Peer) as model:
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)
    peer.socket = context.wrap_socket(peer.socket, server_side=True)
    workers = [threading.Thread(target=server.serve_forever, daemon=True) for server in (peer, model)]
    for worker in workers:
        worker.start()
    model.observed = []
    workspace = Path(directory)
    work, state = workspace/'work', workspace/'state'
    work.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    db = lib.dc_open(os.fsencode(state))
    assert db
    url = 'https://127.0.0.1:{}'.format(peer.server_port)
    config = encode(dict(base_url='http://127.0.0.1:{}/v1'.format(model.server_port), model='owned', protocol='chat',
                         stream=False, desktop_tools='noTools'))
    frozen_config = encode(dict(json.loads(config), desktop_tools='ask', max_rounds=1, desktop_native_round_budget=True))

    def good(op, **fields):
        reply = take(lib.dc_workspace_request(db, encode(dict(op=op, **fields))))
        assert reply['ok'], (op, reply)
        return reply.get('data')

    def bind(package, mode, version='1.0.0', chat=None):
        good('skills.bind', source='catalog:owned', package=package, mode=mode, version=version,
             scope='chat' if chat else 'global', scopeID=chat or '')

    def active(chat, *visible):
        total = len(model.observed)
        response = take(lib.dc_run(db, chat.encode(), config, ('fixture: ' + ','.join(visible)).encode(), None))
        assert response['status'] == 'completed' and len(model.observed) == total + 1, response
        text = json.dumps(model.observed[-1]['messages'], ensure_ascii=False)
        markers = ('base 1.0.0', 'base 2.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')
        actual = {name for name in markers if 'Review owned ' + name + '.' in text}
        assert actual == set(visible), (chat, visible, actual)

    def skill(package, chat=None):
        rows = good('skills.list', scope='chat' if chat else 'global', scopeID=chat or '')
        return next(row for row in rows if row['package'] == package)

    try:
        for name in ('primary', 'other', 'project-chat', 'frozen-ok', 'frozen-bad', 'frozen-withdrawn'):
            assert lib.dc_add_chat(db, name.encode(), name.encode(), os.fsencode(work))
        project_root = workspace/'project'
        project_root.mkdir()
        good('projects.create', id='owned-project', name='Owned project', path=str(project_root),
             instructions='', model='', policy='ask', context=[])
        good('chats.update', id='project-chat', field='project', value='owned-project')
        base, archive_base = create_artifact(url, 'base')
        base2, archive_base2 = create_artifact(url, 'base', version='2.0.0', leaf='base-v2')
        base['versions'].extend(base2['versions'])
        mid, archive_mid = create_artifact(url, 'mid', [dict(packageId='base', version='1.0.0')])
        root, archive_root = create_artifact(url, 'root', [dict(packageId='mid', version='1.0.0')])
        independent, archive_independent = create_artifact(url, 'independent')
        entries = [base, mid, root, independent]
        peer.archives = {'/base': archive_base, '/base-v2': archive_base2, '/mid': archive_mid,
                         '/root': archive_root, '/independent': archive_independent}
        good('catalog.add', id='owned', url=url+'/index', publicKey=signer.public, title='Owned scope fixture')
        good('catalog.verify', id='owned', envelope=signed(1, entries))
        target = dict(source='owned', package='root', version='1.0.0')
        plan = good('catalog.planInstall', **target)
        good('catalog.installPlan', planDigest=plan['planDigest'], **target)
        good('catalog.install', source='owned', package='base', version='2.0.0', archive=archive_base2.decode())
        good('catalog.install', source='owned', package='independent', version='1.0.0', archive=archive_independent.decode())
        bind('independent', 'enable')
        bind('root', 'enable')
        active('primary', 'independent 1.0.0')
        pending = skill('root')
        assert not pending['enabled'] and pending['scopeMode'] == 'enable'
        assert pending['dependencyIssue'] == dict(package='mid', version='1.0.0')

        bind('mid', 'enable')
        active('primary', 'independent 1.0.0')
        assert skill('root')['dependencyIssue'] == dict(package='base', version='1.0.0')
        good('skills.bind', source='catalog:owned', package='base', version='1.0.0',
             mode='enable', scope='project', scopeID='owned-project')
        active('project-chat', 'base 1.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')

        bind('base', 'enable', chat='primary')
        active('primary', 'base 1.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')
        active('other', 'independent 1.0.0')
        bind('base', 'enable', version='2.0.0')
        active('other', 'base 2.0.0', 'independent 1.0.0')
        active('primary', 'base 1.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')

        bind('base', 'inherit', chat='primary')
        active('primary', 'base 2.0.0', 'independent 1.0.0')
        bind('base', 'enable')
        active('primary', 'base 1.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')
        bind('base', 'disable', chat='primary')
        active('primary', 'independent 1.0.0')
        active('other', 'base 1.0.0', 'mid 1.0.0', 'root 1.0.0', 'independent 1.0.0')
        bind('base', 'inherit', chat='primary')

        for chat in ('frozen-ok', 'frozen-bad', 'frozen-withdrawn'):
            paused = take(lib.dc_run(db, chat.encode(), frozen_config, ('freeze '+chat).encode(), None))
            assert paused['status'] == 'round_paused', paused
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as snapshot:
            run_id, raw = snapshot.execute("SELECT id,snapshot FROM run_records WHERE chat='frozen-bad'").fetchone()
            bad = json.loads(raw)
            assert {row['package'] for row in bad['_frozen_skills']} == {'base', 'mid', 'root', 'independent'}
            bad['_frozen_skills'] = [row for row in bad['_frozen_skills'] if row['package'] != 'base']
            snapshot.execute("UPDATE run_records SET snapshot=? WHERE id=?", (json.dumps(bad), run_id))
            snapshot.commit()
        count = len(model.observed)
        refused = take(lib.dc_run(db, b'frozen-bad', frozen_config, None, None))
        assert refused['status'] == 'failed' and 'Skills' in refused['text'] and len(model.observed)==count, refused
        bind('base', 'enable', version='2.0.0')
        continued = take(lib.dc_run(db, b'frozen-ok', frozen_config, None, None))
        assert continued['status'] == 'completed' and len(model.observed)==count+1, continued
        assert any(row['role']=='tool' and 'Review owned root' in row['content'] for row in model.observed[-1]['messages'])
        bind('base', 'enable')
        good('catalog.verify', id='owned', envelope=signed(
            2, entries, [dict(packageId='base', version='1.0.0', reason='owned withdrawal')]))
        count = len(model.observed)
        refused = take(lib.dc_run(db, b'frozen-withdrawn', frozen_config, None, None))
        assert refused['status'] == 'failed' and 'Skills' in refused['text'] and len(model.observed)==count, refused
        active('other', 'independent 1.0.0')
        assert skill('root')['scopeMode'] == 'enable' and not skill('root')['enabled']
        if len(sys.argv) == 6:
            def prepare(store):
                def request(op, **fields):
                    result = take(lib.dc_workspace_request(store, encode(dict(op=op, **fields))))
                    assert result['ok'], result
                    return result['data'] if 'data' in result else None
                plan = request('catalog.planInstall', **target)
                request('catalog.installPlan', planDigest=plan['planDigest'], **target)
                for package in ('root', 'mid'):
                    request('skills.bind', source='catalog:owned', package=package, version='1.0.0',
                            mode='enable', scope='global', scopeID='')

            def gtk(controls):
                controls.click('设置…')
                controls.click('Skills')
                controls.find('root')
                controls.find('1.0.0 · 未满足依赖 base 1.0.0')
                print('PASS GTK Skills settings display exact pending dependency')

            arguments = ('--catalog-skill-admission',) if sys.argv[4] == 'macos' else ()
            requests = len(model.observed)
            native_catalog(lib, take, workspace, *sys.argv[4:], url+'/index', signer.public,
                           gtk, signed(1, entries), arguments, prepare)
            assert len(model.observed) == requests
    finally:
        lib.dc_close(db)
        peer.shutdown()
        model.shutdown()
        for worker in workers:
            worker.join()

print('PASS exact scoped Skill closure, real model projection, frozen continuation and no request after invalidation')
