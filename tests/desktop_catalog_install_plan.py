"""Approved signed package sets exercise real TLS download and atomic publication."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_catalog_native_fixture import native_catalog
from desktop_catalog_bundle_fixture import create_artifact, encode, signed, signer

library, certificate, key = sys.argv[1:4]
os.environ['SSL_CERT_FILE'] = str(Path(certificate).resolve())
sdk = C.CDLL(str(Path(library).resolve()))
P, S = C.c_void_p, C.c_char_p
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Cancel)]


for name, arguments, restype in (
    ('dc_open', [S], P), ('dc_open_agent_worker', [P], P), ('dc_close', [P], None),
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
    ('dc_catalog_call', [P, S, C.POINTER(Hooks)], P), ('dc_workspace_request', [P, S], P), ('dc_free', [P], None),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = arguments, restype


def call(store, op, hooks=None, **fields):
    wire = encode(dict(op=op, **fields))
    raw = (sdk.dc_workspace_request(store, wire) if op.startswith('skills.')
           else sdk.dc_catalog_call(store, wire, hooks))
    return take(raw)


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


class ArchivePeer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        server = self.server
        server.requests.append(self.path)
        body = server.archives[self.path]
        if server.on_request:
            server.on_request(self.path)
        if body is None:
            self.connection.shutdown(2)
            self.close_connection = True
            return
        try:
            if self.path == '/root' and server.range_mode:
                return self.range_response(body)
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ssl.SSLEOFError):
            if not server.expect_disconnect:
                raise

    def range_response(self, body):
        server = self.server
        mode = server.range_mode
        requested = self.headers.get('Range')
        validator = self.headers.get('If-Range')
        server.range_requests.append((requested, validator))
        etag = '"owned-archive"'
        start = int(requested[len('bytes='):-1]) if requested else 0
        partial = bool(requested) and mode != 'full'
        if partial and mode in ('unsatisfiable', 'temporary-unavailable'):
            self.send_response(416 if mode == 'unsatisfiable' else 503)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        self.send_response(206 if partial else 200)
        if mode != 'no-validator':
            self.send_header('ETag', ('W/'+etag if mode == 'weak-validator' else
                                      '"replaced"' if partial and mode == 'wrong-validator' else etag))
        if partial:
            stated_start = start + (1 if mode == 'wrong-offset' else 0)
            stated_total = len(body) + (1 if mode == 'wrong-total' else 0)
            content_range = 'bytes {}-{}/{}'.format(stated_start, len(body)-1, stated_total)
            self.send_header('Content-Range', content_range)
            if mode == 'duplicate-etag':
                self.send_header('eTAG', etag)
            if mode == 'encoded-range':
                self.send_header('Content-Encoding', 'gzip')
            if mode == 'duplicate-encoding':
                self.send_header('Content-Encoding', 'identity')
                self.send_header('content-encoding', 'identity')
            if mode == 'duplicate-range':
                self.send_header('Content-Range', content_range)
        else:
            start = 0
        self.send_header('Content-Length', str(len(body)-start))
        self.end_headers()
        if mode in ('drop', 'weak-validator', 'no-validator', 'drop-again', 'hold'):
            self.wfile.write(body[start:start + 97])
            self.wfile.flush()
            if mode == 'hold':
                server.first_chunk_sent.set()
                assert server.send_more.wait(15)
                self.wfile.write(body[start + 97:start + 194])
                self.wfile.flush()
                server.prefix_sent.set()
                assert server.release_prefix.wait(15)
            else:
                self.connection.shutdown(2)
            self.close_connection = True
        else:
            self.wfile.write((bytes([body[start] ^ 1]) + body[start+1:])
                             if partial and mode == 'altered' else body[start:])


def seed_range_state(state, entries, url):
    state.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(state))
    assert store
    try:
        assert call(store, 'catalog.add', id='owned', url=url+'/index', publicKey=signer.public,
                    title='Range fixture')['ok']
        assert call(store, 'catalog.verify', id='owned', envelope=signed(1, entries))['ok']
        return store, call(store, 'catalog.planInstall', **root_request)['data']['planDigest']
    except BaseException:
        sdk.dc_close(store)
        raise


def verify_ranges(peer, workspace, entries, url):
    for mode, initial, expected in (
        ('resume', 'drop', [('bytes=97-', '"owned-archive"')]),
        ('drop-again', 'drop', [('bytes=97-', '"owned-archive"'), ('bytes=194-', '"owned-archive"')]),
        ('full', 'drop', [('bytes=97-', '"owned-archive"')]),
        ('wrong-offset', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('wrong-total', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('duplicate-range', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('duplicate-etag', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('encoded-range', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('duplicate-encoding', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('wrong-validator', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('unsatisfiable', 'drop', [('bytes=97-', '"owned-archive"'), (None, None)]),
        ('temporary-unavailable', 'drop', [('bytes=97-', '"owned-archive"'), ('bytes=97-', '"owned-archive"')]),
        ('resume', 'weak-validator', [(None, None)]),
        ('resume', 'no-validator', [(None, None)]),
        ('cancelled', 'drop', []),
        ('new-review', 'drop', [(None, None)]),
        ('altered', 'drop', [('bytes=97-', '"owned-archive"')]),
    ):
        state = workspace/(mode+'-'+initial)
        store, plan = seed_range_state(state, entries, url)
        try:
            peer.range_mode, peer.range_requests = initial, []
            failed = call(store, 'catalog.installPlan', planDigest=plan, **root_request)
            assert failed['error'] == 'package_download_failed', failed
            assert peer.range_requests == [(None, None)]
            assert not call(store, 'skills.list', scope='global', scopeID='')['data']
        finally:
            sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(state))
        assert store
        try:
            peer.range_mode, peer.range_requests = mode, []
            original_plan, hooks = plan, None
            if mode == 'new-review':
                assert call(store, 'catalog.verify', id='owned', envelope=signed(2, entries))['ok']
                rejected = call(store, 'catalog.installPlan', planDigest=plan, **root_request)
                assert rejected['error'] == 'catalog_plan_changed' and not peer.range_requests, rejected
                plan = call(store, 'catalog.planInstall', **root_request)['data']['planDigest']
                assert plan != original_plan
            if mode == 'cancelled':
                cancel = Cancel(lambda _: 1)
                hooks = C.byref(Hooks(None, None, None, cancel))
            result = call(store, 'catalog.installPlan', planDigest=plan, hooks=hooks, **root_request)
            if mode in ('drop-again', 'temporary-unavailable'):
                assert result['error'] == 'package_download_failed', result
                assert not call(store, 'skills.list', scope='global', scopeID='')['data']
                peer.range_mode = 'resume'
                result = call(store, 'catalog.installPlan', planDigest=plan, **root_request)
            assert peer.range_requests == expected, (mode, initial, peer.range_requests)
            if mode in ('altered', 'cancelled'):
                assert result['error'] == ('cancelled' if mode == 'cancelled' else 'package_digest_mismatch'), result
                assert not call(store, 'skills.list', scope='global', scopeID='')['data']
            else:
                assert result['ok'] and result['data']['installed'] == ['base', 'root'], result
                assert all(not item['enabled'] for item in call(store, 'skills.list', scope='global', scopeID='')['data'])
            assert not list((state/'catalog-downloads').glob(original_plan+'-*'))
            assert not list((state/'catalog-downloads').glob(plan+'-*'))
        finally:
            sdk.dc_close(store)
    print('PASS exact HTTPS ranges, repeated recovery, full response fallback and final digest rejection')


def verify_killed_downloads(peer, workspace, entries, url, root_data):
    validator = '"owned-archive"'
    for previous in (0, 97):
        state = workspace/'killed-{}'.format(previous)
        store, plan = seed_range_state(state, entries, url)
        try:
            if previous:
                peer.range_mode, peer.range_requests = 'drop', []
                failed = call(store, 'catalog.installPlan', planDigest=plan, **root_request)
                assert failed['error'] == 'package_download_failed', failed
        finally:
            sdk.dc_close(store)
        peer.range_mode, peer.range_requests = 'hold', []
        peer.first_chunk_sent, peer.send_more = threading.Event(), threading.Event()
        peer.prefix_sent, peer.release_prefix = threading.Event(), threading.Event()
        peer.expect_disconnect = True
        child = subprocess.Popen([sys.executable, '-B', __file__, library, certificate, key,
                                  '--crash-child', str(state), plan])
        def saved_prefix(offset):
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                if any(part.read_bytes().endswith(root_data[:offset])
                       for part in (state/'catalog-downloads').glob(plan+'-*.part')):
                    return True
                time.sleep(0.02)
            return False

        offset = previous + 194
        try:
            assert peer.first_chunk_sent.wait(8) and child.poll() is None
            first_saved = saved_prefix(previous+97)
            peer.send_more.set()
            assert peer.prefix_sent.wait(8) and child.poll() is None
            saved = saved_prefix(offset)
            child.kill()
            assert child.wait(timeout=5) == -9
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)
            peer.send_more.set()
            peer.release_prefix.set()
            peer.expect_disconnect = False
        assert peer.range_requests == ([('bytes=97-', validator)] if previous else [(None, None)])
        peer.range_mode, peer.range_requests = 'resume', []
        store = sdk.dc_open(os.fsencode(state))
        assert store
        try:
            assert not peer.range_requests and not call(store, 'skills.list', scope='global', scopeID='')['data']
            before = len(peer.requests)
            result = call(store, 'catalog.installPlan', planDigest=plan, **root_request)
            assert result['ok'] and result['data']['installed'] == ['base', 'root'], result
            assert first_saved and saved and peer.range_requests == [('bytes={}-'.format(offset), validator)], peer.range_requests
            assert peer.requests[before:] == ['/root']
            assert not list((state/'catalog-downloads').glob(plan+'-*'))
        finally:
            sdk.dc_close(store)
    print('PASS SIGKILL while reading a fresh and a resumed HTTPS body, with exact cold resume offsets')


root_request = dict(source='owned', package='root', version='1.0.0')


if sys.argv[4:5] == ['--crash-child']:
    state, digest = sys.argv[5:7]
    owner = sdk.dc_open(os.fsencode(state))
    assert owner
    try:
        raise AssertionError(call(owner, 'catalog.installPlan', planDigest=digest, **root_request))
    finally:
        sdk.dc_close(owner)


with tempfile.TemporaryDirectory(prefix='dunlin-catalog-install-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), ArchivePeer) as peer:
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)
    peer.socket = context.wrap_socket(peer.socket, server_side=True)
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    workspace = Path(directory)
    db = sdk.dc_open(os.fsencode(workspace))
    other = None
    assert db
    peer.requests, peer.on_request, peer.expect_disconnect, peer.range_mode = [], None, False, None

    def good(op, **fields):
        response = call(db, op, **fields)
        assert response['ok'], (op, response)
        return response.get('data')

    def installed(*names):
        rows = good('skills.list', scope='global', scopeID='')
        assert sorted(item['package'] for item in rows) == sorted(names), rows
        assert all(not item['enabled'] for item in rows), rows

    def rejected(plan_digest, error, hooks=None, expected=('base', 'root')):
        before = len(peer.requests)
        result = call(db, 'catalog.installPlan', planDigest=plan_digest, hooks=hooks, **root_request)
        assert not result['ok'] and result['error'] == error, result
        assert peer.requests[before:] == ['/'+name for name in expected], peer.requests[before:]
        installed('stable')
        assert not list((workspace/'catalog-staging').glob('batch-*'))
        assert sorted(item.name for item in (workspace/'skill-blobs').iterdir()) == kept_blobs

    try:
        url = 'https://127.0.0.1:{}'.format(peer.server_port)
        base, base_data = create_artifact(url, 'base')
        root, root_data = create_artifact(url, 'root', [dict(packageId='base', version='1.0.0')])
        stable, stable_data = create_artifact(url, 'stable')
        entries = [base, root, stable]
        peer.archives = {'/base': base_data, '/root': root_data, '/stable': stable_data}
        good('catalog.add', id='owned', url=url+'/index', publicKey=signer.public, title='Owned pinned bundle')
        good('catalog.verify', id='owned', envelope=signed(1, entries))
        good('catalog.install', source='owned', package='stable', version='1.0.0', archive=stable_data.decode())
        kept_blobs = sorted(item.name for item in (workspace/'skill-blobs').iterdir())
        plan = good('catalog.planInstall', **root_request)
        plan_digest = plan['planDigest']
        assert not peer.requests
        rejected('0'*64, 'catalog_plan_changed', expected=())

        peer.archives['/root'] = None
        rejected(plan_digest, 'package_download_failed')
        before = len(peer.requests)
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(workspace))
        assert db
        assert len(peer.requests) == before
        rejected(plan_digest, 'package_download_failed', expected=('root',))

        checkpoint = workspace/'catalog-downloads'
        always_cancel = Cancel(lambda _: 1)
        rejected(plan_digest, 'cancelled', hooks=C.byref(Hooks(None, None, None, always_cancel)), expected=())
        assert not list(checkpoint.glob(plan_digest+'-*'))
        rejected(plan_digest, 'package_download_failed')
        cache, = checkpoint.glob(plan_digest+'-*')
        cache.write_bytes(b'corrupted cached archive')
        rejected(plan_digest, 'package_download_failed')
        peer.archives['/root'] = b'tampered archive'
        rejected(plan_digest, 'package_digest_mismatch', expected=('root',))
        assert not list(checkpoint.glob(plan_digest+'-*'))

        peer.archives['/root'] = None
        rejected(plan_digest, 'package_download_failed')
        previous_digest = plan_digest
        good('catalog.verify', id='owned', envelope=signed(2, entries))
        plan_digest = good('catalog.planInstall', **root_request)['planDigest']
        assert plan_digest != previous_digest
        rejected(previous_digest, 'catalog_plan_changed', expected=())
        rejected(plan_digest, 'package_download_failed')
        assert not list(checkpoint.glob(previous_digest+'-*'))
        rejected(plan_digest, 'cancelled', hooks=C.byref(Hooks(None, None, None, always_cancel)), expected=())
        peer.archives['/root'] = root_data

        before = len(peer.requests)

        @Cancel
        def cancelled(_):
            return int(len(peer.requests)>before)

        rejected(plan_digest, 'cancelled', hooks=C.byref(Hooks(None, None, None, cancelled)), expected=('base',))
        with closing(isolated_sqlite.connect(workspace/'conversations.sqlite')) as fault:
            fault.execute("""CREATE TRIGGER owned_bundle_failure BEFORE INSERT ON catalog_packages
                 WHEN NEW.package='root' BEGIN SELECT RAISE(ABORT,'owned commit failure'); END""")
            fault.commit()
            rejected(plan_digest, 'storage_error')
            fault.execute('DROP TRIGGER owned_bundle_failure')
            fault.commit()

        other = sdk.dc_open_agent_worker(db)
        assert other
        peer.archives['/root'] = None
        rejected(plan_digest, 'package_download_failed')
        peer.archives['/root'] = root_data

        def change_after_download(path):
            if path == '/root':
                result = call(other, 'catalog.verify', id='owned', envelope=signed(3, entries))
                assert result['ok'], result

        peer.on_request = change_after_download
        rejected(plan_digest, 'catalog_plan_changed', expected=('root',))
        assert not list(checkpoint.glob(plan_digest+'-*'))
        peer.on_request = None
        sdk.dc_close(other)
        other = None
        next_digest = good('catalog.planInstall', **root_request)['planDigest']
        assert next_digest != plan_digest
        rejected(plan_digest, 'catalog_plan_changed', expected=())
        plan_digest = next_digest

        held, release = threading.Event(), threading.Event()

        def hold_later_archive(path):
            if path == '/root':
                held.set()
                assert release.wait(15)

        peer.on_request, peer.expect_disconnect = hold_later_archive, True
        sdk.dc_close(db)
        db = None
        child = subprocess.Popen([sys.executable, '-B', __file__, library, certificate, key,
                                  '--crash-child', str(workspace), plan_digest])
        try:
            assert held.wait(15) and child.poll() is None
            assert list((workspace/'catalog-staging').glob('batch-*/package-*/SKILL.md'))
            assert list(checkpoint.glob(plan_digest+'-*'))
            child.kill()
            assert child.wait(timeout=5) == -9
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)
            release.set()
            peer.on_request = None
        db = sdk.dc_open(os.fsencode(workspace))
        assert db
        installed('stable')
        assert not list((workspace/'catalog-staging').glob('batch-*'))
        before = len(peer.requests)
        success = good('catalog.installPlan', planDigest=plan_digest, **root_request)
        assert success['installed'] == ['base', 'root'] and success['reused'] == []
        assert peer.requests[before:] == ['/root']
        assert not list(checkpoint.glob(plan_digest+'-*'))
        installed('base', 'root', 'stable')
        before = len(peer.requests)
        retry = good('catalog.installPlan', planDigest=plan_digest, **root_request)
        assert not retry['installed'] and retry['reused'] == ['base', 'root']
        assert len(peer.requests) == before

        abandoned = workspace/'catalog-staging'/'batch-dead00'/'package-orphan'
        abandoned.mkdir(parents=True)
        (abandoned.parent/'.dunlin-catalog-batch').write_text('dunlin.catalog.batch.v1\n')
        (abandoned/'owned').write_text('interrupted stage')
        untouched = workspace/'catalog-staging'/'batch-other1'
        untouched.mkdir()
        (untouched/'unowned').write_text('not installer-owned')
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(workspace))
        assert db
        installed('base', 'root', 'stable')
        assert not abandoned.parent.exists()
        assert (untouched/'unowned').read_text() == 'not installer-owned'
        committed = list((workspace/'catalog-staging').glob('batch-*/package-*/SKILL.md'))
        assert len(committed) == 2 and any('Review owned root' in item.read_text() for item in committed)
        assert good('catalog.installPlan', planDigest=plan_digest, **root_request)['reused'] == ['base', 'root']
        assert len(peer.requests) == before
        if len(sys.argv) == 6:
            def gtk(controls):
                controls.open_sources()
                controls.click('查看依赖 1.0.0…')
                controls.find('root · 1.0.0', dialog='依赖方案')
                assert len(peer.requests) == before
                controls.click('安装所列版本', dialog='依赖方案')
                controls.find('已安装 2 个版本，复用 0 个本地版本。', dialog='安装完成')
                controls.click('关闭', dialog='安装完成')
                print('PASS GTK chooses exact preview and explicitly installs without activation')

            args = ('--catalog-install-plan',) if sys.argv[4] == 'macos' else ()
            native_catalog(sdk, take, workspace, *sys.argv[4:], url+'/index', signer.public,
                           gtk, signed(3, entries), args)
            assert peer.requests[before:] == ['/base', '/root']
        verify_ranges(peer, workspace, entries, url)
        verify_killed_downloads(peer, workspace, entries, url, root_data)
    finally:
        if other:
            sdk.dc_close(other)
        if db:
            sdk.dc_close(db)
        peer.shutdown()
        worker.join()

print('PASS approved TLS archive set, verified download recovery, full registry rollback, idempotent disabled install and owned staging recovery')
