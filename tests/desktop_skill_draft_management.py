"""Exercise existing-schema migration, private draft lifecycle, and native entry points."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from desktop_catalog_native_fixture import GtkCatalogControls


def wire(value):
    return json.dumps(value, ensure_ascii=False).encode()


class SDK:
    def __init__(self, path):
        self.lib = C.CDLL(str(Path(path).resolve()), mode=C.RTLD_LOCAL)
        p, s = C.c_void_p, C.c_char_p
        for name, args, result in (
            ('dc_identity_open', [s], p), ('dc_identity_close', [p], None),
            ('dc_identity_request', [p,s], p), ('dc_open', [s], p), ('dc_close', [p], None),
            ('dc_free', [p], None), ('dc_workspace_request', [p,s], p),
            ('dc_add_chat', [p,s,s,s], C.c_int), ('dc_delete_chat', [p,s], C.c_int),
            ('dc_messages', [p,s], p), ('dc_run', [p,s,s,s,p], p),
        ):
            fn = getattr(self.lib, name)
            fn.argtypes, fn.restype = args, result

    def take(self, raw):
        assert raw
        try:
            return json.loads(C.string_at(raw))
        finally:
            self.lib.dc_free(raw)

    def request(self, db, op, **fields):
        return self.take(self.lib.dc_workspace_request(db, wire(dict(op=op, **fields))))

    def get(self, db, op, **fields):
        reply = self.request(db, op, **fields)
        assert reply['ok'], (op, reply)
        return reply.get('data')


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers['Content-Length']))
        data = wire(dict(choices=[dict(index=0, finish_reason='stop', message=dict(
            role='assistant', content='PRIVATE_DRAFT_SOURCE'))]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def seed(sdk, db, work):
    with http.server.HTTPServer(('127.0.0.1', 0), Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        config = wire(dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                           model='owned', protocol='chat', stream=False, desktop_tools='noTools'))
        try:
            sources, drafts = {}, {}
            for name, title in (('approved','Owned approved'), ('missing','Owned removed chat'),
                                ('editable','Owned draft to resume')):
                chat = name.encode()
                assert sdk.lib.dc_add_chat(db, chat, chat, os.fsencode(work))
                result = sdk.take(sdk.lib.dc_run(db, chat, config, b'PRIVATE_DRAFT_PROMPT', None))
                assert result['status'] == 'completed', result
                row = sdk.take(sdk.lib.dc_messages(db, chat))[-1]
                source = dict(chat=name, sequence=row['sequence'], sourceHash=row['sourceHash'])
                sources[name] = source
                draft = sdk.get(db, 'skills.drafts.create', **source)
                draft = sdk.get(db, 'skills.drafts.update', id=draft['id'], revision=draft['revision'],
                                title=title, applicability='Owned scope', steps=['Owned step'],
                                checks=['Owned check'], redactions=['Owned redaction'])
                drafts[name] = draft
            reviewed = drafts['approved']
            sdk.get(db, 'skills.drafts.approve', id=reviewed['id'], revision=reviewed['revision'])
            assert sdk.lib.dc_delete_chat(db, b'missing')
            return sources, drafts
        finally:
            peer.shutdown()
            thread.join()


def verify_api(sdk, db, sources, drafts):
    def get(op, **fields):
        return sdk.get(db, op, **fields)

    def reject(op, error, **fields):
        reply = sdk.request(db, op, **fields)
        assert not reply['ok'] and reply['error'] == error, reply

    first = get('skills.drafts.list', limit=1)
    editable = drafts['editable']
    row, = first['items']
    assert row['id'] == editable['id'] and row['title'] == editable['title'], row
    assert row['chatAvailable'] and not row['approved'] and row['revision'] == editable['revision']
    assert 'content' not in row and 'PRIVATE_DRAFT' not in str(row)
    second = get('skills.drafts.list', limit=1, before=first['nextBefore'])
    row, = second['items']
    assert row['id'] == drafts['missing']['id'] and not row['chatAvailable'] and not row['approved'], row
    third = get('skills.drafts.list', limit=1, before=second['nextBefore'])
    row, = third['items']
    assert row['id'] == drafts['approved']['id'] and row['approved'] and row['version']
    assert 'nextBefore' not in third
    assert get('skills.drafts.list', chat='approved')['items'] == [row]
    get('chats.update', id='editable', field='archived', value=True)
    assert not get('skills.drafts.list', chat='editable')['items'][0]['chatAvailable']
    get('chats.update', id='editable', field='archived', value=False)
    assert get('skills.drafts.list', chat='editable')['items'][0]['chatAvailable']
    reject('skills.drafts.list', 'invalid_skill_draft_cursor', before='2')
    reject('skills.drafts.list', 'invalid_skill_draft_cursor', limit=31)
    reject('skills.drafts.discard', 'skill_draft_changed', id=row['id'], revision=row['revision'])
    assert get('skills.drafts.get', id=row['id'])['version'] == row['version']
    assert get('skills.drafts.get', id=editable['id']) == editable
    old = dict(id=editable['id'], revision=editable['revision'])
    reject('skills.drafts.discard', 'skill_draft_changed', id=editable['id'], revision=1)
    assert get('skills.drafts.discard', **old) is True
    reject('skills.drafts.get', 'skill_draft_not_found', id=editable['id'])
    reject('skills.drafts.discard', 'skill_draft_changed', **old)
    assert not get('skills.drafts.list', chat='editable')['items']
    assert get('skills.drafts.list', limit=1, before=first['nextBefore']) == second
    recreated = get('skills.drafts.create', **sources['editable'])
    assert recreated['id'] == old['id'] and recreated['revision'] > old['revision']
    blank = dict(title='', applicability='', steps=[], checks=[], redactions=[])
    assert {key: recreated[key] for key in blank} == blank
    reject('skills.drafts.update', 'skill_draft_changed', **dict(old, **{key: editable[key] for key in blank}))
    reject('skills.drafts.approve', 'skill_draft_changed', **old)
    assert get('skills.drafts.get', id=old['id']) == recreated


def native(state, home, root, log, backend, executable):
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(root/'config'),
               XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
               GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    with log.open('wb') as output:
        process = subprocess.Popen([str(executable), '--data-dir', str(state)], env=env,
                                   stdout=output, stderr=output)
        try:
            if backend == 'macos':
                assert process.wait(timeout=60) == 0
                return
            assert backend == 'gtk'
            controls = GtkCatalogControls(process)
            controls.click('设置…')
            controls.click('Skills')
            controls.click('私有草稿…')
            browser = '私有 Skill 草稿'
            confirmation = '丢弃草稿？'
            controls.find('Owned draft to resume', dialog=browser)
            controls.find('Owned removed chat', dialog=browser)
            controls.find('Owned approved', dialog=browser)
            controls.click('打开', dialog=browser)
            controls.find('名称', dialog='Skill 草稿')
            controls.click('关闭', dialog='Skill 草稿')
            controls.click('丢弃', dialog=browser)
            controls.find('Owned draft to resume', dialog=confirmation)
            controls.click('取消', dialog=confirmation)
            controls.find('Owned draft to resume', dialog=browser)
            controls.click('丢弃', dialog=browser)
            controls.click('丢弃', dialog=confirmation)
            controls.find('Owned approved', dialog=browser)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)


def main():
    sdk = SDK(sys.argv[1])
    mode = sys.argv[2]
    with tempfile.TemporaryDirectory(prefix='dunlin-draft-management-') as tmp:
        root = Path(tmp)
        state, home, work = root/'state', root/'home', root/'work'
        for directory in (state, home, work):
            directory.mkdir(mode=0o700)
        path = state
        if mode in ('macos', 'gtk'):
            identity = sdk.lib.dc_identity_open(os.fsencode(state))
            assert identity
            try:
                reply = sdk.take(sdk.lib.dc_identity_request(identity, b'{"op":"list"}'))
                assert reply['ok'], reply
                selected, = (row for row in reply['data'] if row['selected'])
                path = Path(selected['directory'])
            finally:
                sdk.lib.dc_identity_close(identity)
        old = SDK(sys.argv[3]) if mode == 'migration' else sdk
        db = old.lib.dc_open(os.fsencode(path))
        assert db
        try:
            sources, drafts = seed(old, db, work)
            if mode == 'baseline':
                old.get(db, 'skills.drafts.list')
        finally:
            old.lib.dc_close(db)
        if mode in ('macos', 'gtk'):
            native(state, home, root, Path(sys.argv[4]).resolve(), mode, Path(sys.argv[3]).resolve())
        db = sdk.lib.dc_open(os.fsencode(path))
        assert db
        try:
            if mode in ('macos', 'gtk'):
                page = sdk.get(db, 'skills.drafts.list')
                assert [row['title'] for row in page['items']] == ['Owned removed chat', 'Owned approved']
                assert page['items'][1]['approved'] and page['items'][1]['version']
            else:
                verify_api(sdk, db, sources, drafts)
        finally:
            sdk.lib.dc_close(db)
    print('PASS {} private Skill drafts list, resume, and revision-safe discard'.format(mode))


if __name__ == '__main__':
    main()
