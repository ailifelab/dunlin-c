"""Actual signed multi-page catalog refresh over an owned TLS peer."""
import base64
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import ssl
import sys
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlparse

from desktop_catalog_native_fixture import native_catalog
from desktop_fixture_sqlite import isolated_sqlite
from fixture_ed25519 import Signer

sdk_path, certificate, private_key = sys.argv[1:4]
os.environ['SSL_CERT_FILE'] = str(Path(certificate).resolve())
sdk = C.CDLL(str(Path(sdk_path).resolve()))
P, S = C.c_void_p, C.c_char_p
Cancelled = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Cancelled)]


for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
    ('dc_catalog_call', [P, S, C.POINTER(Hooks)], P),
    ('dc_workspace_request', [P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(',', ':')).encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


signer = Signer(hashlib.sha256(b'dunlin owned signed page fixtures').digest())
issued = int(time.time()) - 1


def package(package_id):
    manifest = dict(packageId=package_id, kind='skill', version='1.0.0', platforms=['macos', 'linux'],
                    architectures=['arm64', 'x86_64'], dependencies=[], capabilities=[],
                    engines={'dunlin': 'desktop@1'})
    skill = b'---\nname: Owned\nversion: 1.0.0\n---\nObserve the fixture.\n'
    archive = encode(dict(protocol='dunlin.files', major=1, manifest=manifest, manifestJSON=encode(manifest).decode(),
                          files=[dict(path='SKILL.md', data=base64.b64encode(skill).decode(), digest=sha(skill))]))
    version = {key: value for key, value in manifest.items() if key not in ('packageId', 'kind')}
    version.update(digest=sha(archive), manifestDigest=sha(encode(manifest)),
                   artifactSource=dict(type='https_immutable_archive', format='dunlin.files.v1',
                                       url='https://fixture.invalid/archive.json'))
    entry = dict(packageId=package_id, kind='skill', displayName=package_id, publisher='fixture',
                 license='MIT', versions=[version])
    return entry, archive.decode()


def envelope(revision, entries, *, cursor=None, next_page=None, withdrawals=(), **changes):
    page = dict(protocol='dunlin.catalog', major=1, catalogId='owned-paged', title='Owned catalog',
                publisher='fixture', keyId='fixture-signing-key', revision=revision,
                issuedAt=issued, expiresAt=issued + 3600, entries=entries,
                withdrawals=list(withdrawals), nextPage=next_page)
    if cursor is not None:
        page['cursor'] = cursor
    page.update(changes)
    raw = encode(page)
    return encode(dict(algorithm='Ed25519', payload=base64.b64encode(raw).decode(),
                       signature=signer.sign(raw)))


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        url = urlparse(self.path)
        query = parse_qs(url.query, keep_blank_values=True)
        cursor = query.get('cursor', [''])[0]
        conditional = self.headers.get('If-None-Match')
        self.server.requests.append((url.path, query, conditional))
        assert self.headers.get('Authorization') is None
        assert url.path == '/v1/index' and query.pop('channel') == ['stable']
        assert query in ({}, {'cursor': [cursor]})
        if not cursor and self.server.conditional and conditional == self.server.etag:
            status, body = 304, b''
        else:
            answer = self.server.pages.get(cursor)
            if answer is None:
                self.connection.shutdown(2)
                self.close_connection = True
                return
            status, body = 200, answer
        self.send_response(status)
        self.send_header('Content-Length', str(len(body)))
        if not cursor:
            self.send_header('ETag', self.server.etag)
        self.end_headers()
        if body:
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError, ssl.SSLEOFError):
                if len(body) < 4 * 1024 * 1024:
                    raise
        if cursor == 'page_B':
            next_pages = next(self.server.page_sequence, None)
            if next_pages is not None:
                self.server.pages, self.server.etag = next_pages


def native_gtk_controls(controls):
    controls.open_sources()
    controls.click('同步')
    controls.find('beta')
    controls.click('同步')
    controls.find('目录分页信息不一致，已保留上次验签的目录。')
    controls.find('alpha')
    controls.find('beta')
    print('PASS native GTK settings sync renders both signed pages and retains them after a later-page fault')


with tempfile.TemporaryDirectory(prefix='dunlin-catalog-pages-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), Peer) as peer:
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(certificate, private_key)
    peer.socket = tls.wrap_socket(peer.socket, server_side=True)
    peer.requests, peer.conditional, peer.etag = [], False, '"r1"'
    peer.page_sequence = iter(())
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    db = sdk.dc_open(os.fsencode(directory))
    assert db

    def request(op, hooks=None, **fields):
        wire = encode(dict(op=op, **fields))
        return take(sdk.dc_workspace_request(db, wire) if op.startswith('skills.') else sdk.dc_catalog_call(db, wire, hooks))

    def good(op, **fields):
        result = request(op, **fields)
        assert result['ok'], (op, result)
        return result.get('data')

    def unchanged():
        row, = good('catalog.list')
        assert row['revision'] == 2
        assert [entry['packageId'] for entry in row['entries']] == ['alpha', 'beta']
        assert row['entries'][0]['versions'][0]['reason'] == 'version_withdrawn'
        skill, = good('skills.list', scope='global', scopeID='')
        assert not skill['enabled'] and skill['blocked']

    def failed(pages, error, hooks=None):
        peer.pages, peer.etag = pages, '"rejected"'
        reply = request('catalog.refresh', hooks=hooks, id='owned')
        assert not reply['ok'] and reply['error'] == error, reply
        unchanged()

    try:
        url = 'https://127.0.0.1:{}/v1/index?channel=stable'.format(peer.server_port)
        good('catalog.add', id='owned', title='Owned', url=url, publicKey=signer.public)
        alpha, archive = package('alpha')
        beta, _ = package('beta')
        peer.pages = {'': envelope(1, [alpha])}
        assert good('catalog.refresh', id='owned')[0]['revision'] == 1
        good('catalog.install', source='owned', package='alpha', version='1.0.0', archive=archive)
        good('skills.bind', source='catalog:owned', package='alpha', version='1.0.0',
             scope='global', scopeID='', mode='enable')
        assert good('skills.list', scope='global', scopeID='')[0]['enabled']
        withdrawal = dict(packageId='alpha', version='1.0.0', reason='owned fixture')
        root = envelope(2, [alpha], next_page='page_B')
        end = envelope(2, [beta], cursor='page_B', withdrawals=[withdrawal])
        pages = {'': root, 'page_B': end}
        peer.pages, peer.etag = pages, '"r2"'
        reply = request('catalog.verify', id='owned', envelope=root.decode())
        assert not reply['ok'], reply
        good('catalog.refresh', id='owned')
        assert peer.requests[-2:] == [
            ('/v1/index', {}, '"r1"'), ('/v1/index', {'cursor': ['page_B']}, None)]
        unchanged()
        good('catalog.refresh', id='owned')
        unchanged()
        peer.conditional = True
        before = len(peer.requests)
        good('catalog.refresh', id='owned')
        assert len(peer.requests) == before + 1 and peer.requests[-1][2] == '"r2"'
        peer.conditional = False

        next_root = envelope(3, [alpha], next_page='page_B')
        failed({'': next_root}, 'catalog_download_failed')
        failed({'': next_root, 'page_B': envelope(4, [], cursor='page_B')}, 'catalog_page_mismatch')
        failed({'': next_root, 'page_B': envelope(3, [], cursor='other')}, 'catalog_page_mismatch')
        failed({'': next_root, 'page_B': envelope(3, [], cursor='page_B', keyId='other')}, 'catalog_page_mismatch')
        failed({'': next_root, 'page_B': envelope(3, [], cursor='page_B', next_page='page_B')}, 'catalog_cursor_cycle')
        failed({'': next_root, 'page_B': envelope(3, [alpha], cursor='page_B')}, 'invalid_or_expired_catalog')
        failed({'': envelope(3, [], next_page='https://example.invalid/page')}, 'invalid_or_expired_catalog')
        signed = json.loads(end)
        signed['signature'] = '00' * 64
        failed({'': next_root, 'page_B': encode(signed)}, 'invalid_signature_or_envelope')
        failed({'': root, 'page_B': envelope(2, [package('changed')[0]], cursor='page_B')}, 'catalog_revision_rollback_or_conflict')
        failed({'': envelope(1, [])}, 'catalog_revision_rollback_or_conflict')
        failed({'': envelope(2**64 - 1, [])}, 'invalid_or_expired_catalog')
        failed({'': next_root, 'page_B': b' ' * (4 * 1024 * 1024)}, 'catalog_download_failed')
        gamma, _ = package('gamma')
        with closing(isolated_sqlite.connect(Path(directory)/'conversations.sqlite')) as fault:
            fault.execute("""CREATE TRIGGER owned_catalog_rollback BEFORE INSERT ON catalog_versions
                WHEN NEW.package='gamma' BEGIN SELECT RAISE(ABORT,'owned forced failure'); END""")
            fault.commit()
            failed({'': next_root, 'page_B': envelope(3, [gamma], cursor='page_B')}, 'storage_error')
            fault.execute('DROP TRIGGER owned_catalog_rollback')
            fault.commit()
        path = {'': envelope(3, [], next_page='page_1')}
        for idx in range(1, 16):
            path['page_' + str(idx)] = envelope(
                3, [], cursor='page_' + str(idx), next_page='page_' + str(idx + 1))
        failed(path, 'catalog_page_limit')

        @Cancelled
        def cancel(_):
            return 1

        before = len(peer.requests)
        failed({'': next_root}, 'cancelled', hooks=C.byref(Hooks(None, None, None, cancel)))
        assert len(peer.requests) == before

        @Cancelled
        def cancel_after_root(_):
            return int(len(peer.requests) > before)

        failed({'': next_root, 'page_B': end}, 'cancelled',
               hooks=C.byref(Hooks(None, None, None, cancel_after_root)))
        assert len(peer.requests) == before + 1 and 'cursor' not in peer.requests[-1][1]
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(directory))
        assert db
        peer.conditional, peer.etag = True, '"r2"'
        assert good('catalog.refresh', id='owned')[0]['error'] == ''
        assert peer.requests[-1][2] == '"r2"'
        unchanged()
        with closing(isolated_sqlite.connect(Path(directory)/'conversations.sqlite')) as clock_fixture:
            raw, = clock_fixture.execute("SELECT payload FROM catalog_sources WHERE id='owned'").fetchone()
            expired = json.loads(raw)
            expired.update(issuedAt=issued - 3600, expiresAt=issued)
            clock_fixture.execute("UPDATE catalog_sources SET payload=? WHERE id='owned'", (encode(expired).decode(),))
            clock_fixture.commit()
        reply = request('catalog.refresh', id='owned')
        assert not reply['ok'] and reply['error'] == 'cached_catalog_expired', reply
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(directory))
        assert db
        expired_source, = good('catalog.list')
        assert expired_source['error'] == 'cached_catalog_expired', expired_source['error']
        assert expired_source['revision'] == 2
        assert [entry['packageId'] for entry in expired_source['entries']] == ['alpha', 'beta']
        assert expired_source['entries'][1]['versions'][0]['reason'] == 'catalog_expired'
        recovery = {'': next_root, 'page_B': envelope(3, [beta, gamma], cursor='page_B', withdrawals=[withdrawal])}
        peer.pages, peer.etag = recovery, '"r3"'
        recovered, = good('catalog.refresh', id='owned')
        assert recovered['revision'] == 3 and recovered['error'] == ''
        assert [entry['packageId'] for entry in recovered['entries']] == ['alpha', 'beta', 'gamma']
        assert recovered['entries'][0]['versions'][0]['reason'] == 'version_withdrawn'
        assert recovered['entries'][1]['versions'][0]['installable']
        print('PASS expired 304 diagnosis survives reopen; a fresh signed revision clears it', flush=True)
        if len(sys.argv) == 6:
            backend, executable = sys.argv[4:]
            bad_pages = {'': next_root, 'page_B': envelope(4, [], cursor='page_B')}
            peer.pages, peer.conditional, peer.etag = pages, False, '"native-r2"'
            peer.page_sequence = iter([(bad_pages, '"native-fault"')])
            arguments = ()
            prepare = None
            if backend == 'macos':
                peer.pages = {'': root, 'page_B': envelope(2, [beta], cursor='page_B')}
                peer.page_sequence = iter([(bad_pages, '"native-fault"'), (recovery, '"native-r3"')])
                arguments = ('--catalog-pagination-recovery',)

                def prepare(store):
                    index = take(sdk.dc_catalog_call(store, encode(dict(op='catalog.config')), None))
                    assert index['ok'], index
                    config_path = Path(index['data']['path'])
                    config = json.loads(config_path.read_text())
                    config['sources'].append(dict(id='secondary', title='Second configured source',
                                                  url=url.replace('/v1/index', '/v1/secondary'),
                                                  publicKey=signer.public, enabled=True))
                    config_path.write_bytes(encode(config))

            before = len(peer.requests)
            native_catalog(sdk, take, Path(directory), backend, executable, url, signer.public,
                           native_gtk_controls, arguments=arguments, prepare=prepare)
            expected = [({}, None), ({'cursor': ['page_B']}, None),
                        ({}, '"native-r2"'), ({'cursor': ['page_B']}, None)]
            if backend == 'macos':
                expected += [({}, '"native-r2"'), ({'cursor': ['page_B']}, None)]
            assert [(query, conditional) for _, query, conditional in peer.requests[before:]] == expected
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        worker.join()

print('PASS paired HTTPS cursor chain, immutable revision, ETag, withdrawals, negative page cases and durable fallback')
