"""Exercise production catalog review and HTTPS resume with an owned test source."""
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


library, cert, key, backend, executable = sys.argv[1:]
os.environ['SSL_CERT_FILE'] = str(Path(cert).resolve())
sdk = C.CDLL(str(Path(library).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_catalog_call', [P, S, P], P), ('dc_workspace_request', [P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


class ResumePeer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        peer = self.server
        request = (self.path, self.headers.get('Range'), self.headers.get('If-Range'))
        peer.requests.append(request)
        print('HTTPS', request, flush=True)
        if self.path not in peer.archives:
            self.send_error(404)
            return
        with closing(isolated_sqlite.connect(peer.database)) as db:
            peer.visible.append(db.execute('SELECT package FROM catalog_packages').fetchall())
        body = peer.archives[self.path]
        root = self.path == '/root'
        resume = root and request[1:] == ('bytes=97-', '"native-resume"')
        start = 97 if resume else 0
        self.send_response(206 if resume else 200)
        self.send_header('Content-Length', str(len(body)-start))
        if root:
            self.send_header('ETag', '"native-resume"')
        if resume:
            self.send_header('Content-Range', 'bytes 97-{}/{}'.format(len(body)-1, len(body)))
        self.end_headers()
        if root and sum(path == '/root' for path, *_ in peer.requests) == 1:
            self.wfile.write(body[:97])
            self.wfile.flush()
            self.connection.shutdown(2)
            self.close_connection = True
        else:
            self.wfile.write(body[start:])


with tempfile.TemporaryDirectory(prefix='dunlin-native-resume-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), ResumePeer) as peer:
    workspace = Path(directory)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(cert, key)
    peer.socket = tls.wrap_socket(peer.socket, server_side=True)
    url = 'https://127.0.0.1:{}'.format(peer.server_port)
    base, base_data = create_artifact(url, 'base')
    root, root_data = create_artifact(url, 'root', [dict(packageId='base', version='1.0.0')])
    peer.archives = {'/base': base_data, '/root': root_data}
    peer.requests, peer.visible = [], []
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()

    def prepare(store):
        peer.database, = (workspace/'native-data').rglob('conversations.sqlite')
        review = take(sdk.dc_catalog_call(store, encode(dict(op='catalog.planInstall', source='owned',
                                                             package='root', version='1.0.0')), None))
        assert review['ok'], review
        peer.digest = review['data']['planDigest']
        print('READY', peer.digest, flush=True)

    def gtk(controls):
        controls.open_sources()
        for retry in (False, True):
            controls.click('查看依赖 1.0.0…')
            controls.find('方案摘要 '+peer.digest, dialog='依赖方案')
            assert len(peer.requests) == (2 if retry else 0), peer.requests
            controls.click('安装所列版本', dialog='依赖方案')
            if not retry:
                controls.find('软件包下载未完成。\nroot', dialog='安装失败')
                controls.click('关闭', dialog='安装失败')
        controls.find('已安装 2 个版本，复用 0 个本地版本。', dialog='安装完成')
        controls.click('关闭', dialog='安装完成')
        print('PASS GTK reviewed the unchanged plan and reconfirmed after a visible failure', flush=True)

    try:
        native_catalog(sdk, take, workspace, backend, executable, url+'/index', signer.public, gtk,
                       signed(1, [base, root]), prepare=prepare)
        assert peer.requests == [('/base', None, None), ('/root', None, None),
                                 ('/root', 'bytes=97-', '"native-resume"')], peer.requests
        assert peer.visible == [[], [], []], peer.visible
        store = sdk.dc_open(os.fsencode(peer.database.parent))
        assert store
        try:
            skills = take(sdk.dc_workspace_request(store, b'{"op":"skills.list","scope":"global","scopeID":""}'))
            assert skills['ok'] and {item['package'] for item in skills['data']} == {'base', 'root'}, skills
            assert all(not item['enabled'] for item in skills['data']), skills
        finally:
            sdk.dc_close(store)
        print('PASS native exact resume range, no precommit registration, both Skills installed disabled')
    finally:
        peer.shutdown()
        worker.join()
