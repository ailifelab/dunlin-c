"""Compaction cache follows immutable package and configuration plus the live instance."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import signal
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_catalog_bundle_fixture import create_archive, create_artifact, encode, signed, signer

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_extensions_call', [P, S, P], P), ('dc_workspace_request', [P, S], P),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.server.requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        payload = b'{"choices":[{"index":0,"message":{"role":"assistant","content":"ok"},"finish_reason":"stop"}]}'
        self.send_response(200)
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

class Archives(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        payload = self.server.payloads[self.path]
        self.send_response(200)
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


plugin_code = '''
import os
def activate(api, config):
    label = config.get('label', 'initial')
    api.register_command('compress_context', lambda args: {'summary': 'fixture output ' + label})
    api.register_command('proc', lambda args: {'pid': os.getpid()})
'''


with tempfile.TemporaryDirectory(prefix='dunlin-context-pin-') as tmp, \
     http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as model:
    model.requests = []
    threading.Thread(target=model.serve_forever, daemon=True).start()
    root = Path(tmp)
    state, plugin, work = root/'state', root/'plugin', root/'work'
    for folder in (state, plugin, work):
        folder.mkdir(mode=0o700)
    manifest = dict(protocol='dunlin.extension', major=1, kind='plugin',
                    packageId='owned-pin-strategy', displayName='fixture strategy',
                    version='1.0.0', contextStrategy='extractive-v1',
                    engines={'host': 'python', 'dunlin': 'desktop@1'}, entry='strategy.py',
                    requires=[], capabilities=['trusted-full-host'], dependencies=[])
    (plugin/'dunlin.json').write_text(json.dumps(manifest))
    (plugin/'strategy.py').write_text(plugin_code)
    store = sdk.dc_open(os.fsencode(state))
    assert store

    def ext(op, **fields):
        response = take(sdk.dc_extensions_call(store, json.dumps(dict(op=op, **fields)).encode(), None))
        assert response['ok'], response
        return response['data']

    def core(op, **fields):
        response = take(sdk.dc_workspace_request(store, json.dumps(dict(op=op, **fields)).encode()))
        assert response['ok'], response
        return response['data']

    try:
        ext('extensions.assets', path=str(Path(sys.argv[2]).resolve()))
        ext('python.configure', executable=sys.executable)
        row = ext('extensions.import', path=str(plugin))[0]
        strategy = {k: row[k] for k in ('source', 'package', 'version')}

        def activate():
            ext('extensions.bind', enabled=True, acceptHostPermissions=True, **strategy)

        activate()
        policy = dict(modelLimit=4096, deploymentLimit=0, selectedLimit=4096, outputLimit=256,
                      requestedOutput=128, reserve=128, strategy='external', external=strategy,
                      automatic=True, threshold=.25, retainTurns=2, summaryOutput=128)
        settings = dict(base_url='http://127.0.0.1:{}/v1'.format(model.server_port), model='pin',
                        protocol='chat', stream=False, desktop_tools='noTools', max_tokens=128,
                        desktop_context=policy)

        def run(chat, text):
            return take(sdk.dc_run(store, chat.encode(), json.dumps(settings).encode(), text.encode(), None))

        for chat in ('first', 'second', 'short', 'catalog'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))

        def fill(chat, label):
            for i in range(7):
                response = run(chat, f'round-{i} ' + ('earlier words ' * 100))
                assert response['status'] == 'completed', response
                if any(label in msg.get('content', '') for msg in model.requests[-1]['messages']):
                    break
            else:
                raise AssertionError('external summary was not sent')
            record = core('context.records', chat=chat)[0]
            assert record['status'] == 'committed', record
            return record

        earlier = fill('first', 'fixture output initial')
        ext('extensions.bind', enabled=False, **strategy)
        configuration = ext('extensions.config.get', **strategy)
        ext('extensions.config.save', config={'label': 'changed'}, expectedHash=configuration['hash'], **strategy)
        activate()
        later = fill('second', 'fixture output changed')
        observed = []
        if earlier['strategy'] == later['strategy']:
            observed.append('cache identity ignored changed configuration of the same pin')
        process = ext('extensions.command', command='proc', arguments={}, **strategy)['data']['pid']
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as db:
            assert db.execute('SELECT enabled FROM extension_bindings WHERE package=?',
                              (strategy['package'],)).fetchone() == (1,)
            os.kill(process, signal.SIGKILL)
            # Observe process exit without consuming the adapter's child status.
            for _ in range(100):
                probe = subprocess.run(['ps', '-p', str(process), '-o', 'stat='],
                                       stdout=subprocess.PIPE, check=False)
                if probe.returncode or probe.stdout.lstrip().startswith(b'Z'):
                    break
                time.sleep(.01)
            else:
                raise AssertionError('owned child did not exit')
            assert db.execute('SELECT enabled FROM extension_bindings WHERE package=?',
                              (strategy['package'],)).fetchone() == (1,)
        before = len(model.requests)
        small = run('short', 'below the compaction threshold')
        heavy = run('second', 'continue with a prior derived view ' + ('earlier words ' * 100))
        if small['status'] == 'completed' or heavy['status'] == 'completed' or len(model.requests) != before:
            observed.append('a dead worker with a persisted enabled binding admitted a model request')
        assert not observed, observed
        policy.pop('external')
        policy['strategy'] = 'recent'
        assert run('short', 'built-in strategy works independently')['status'] == 'completed'

        if len(sys.argv) == 5:
            cert, key = sys.argv[3:]
            os.environ['SSL_CERT_FILE'] = str(Path(cert).resolve())
            ext('python.configure', executable=sys.executable)
            with http.server.HTTPServer(('127.0.0.1', 0), Archives) as server:
                tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                tls.load_cert_chain(cert, key)
                server.socket = tls.wrap_socket(server.socket, server_side=True)
                url = 'https://127.0.0.1:{}'.format(server.server_port)
                support, support_bytes = create_artifact(url, 'fixture-support')
                catalog_manifest = dict(manifest, packageId='catalog-strategy',
                                        platforms=['macos', 'linux'], architectures=['arm64', 'x86_64'],
                                        dependencies=[dict(packageId='fixture-support', version='1.0.0')])
                archived, strategy_bytes = create_archive(url, catalog_manifest,
                    {'dunlin.json': encode(catalog_manifest), 'strategy.py': plugin_code.encode()})
                server.payloads = {'/fixture-support': support_bytes, '/catalog-strategy': strategy_bytes}
                threading.Thread(target=server.serve_forever, daemon=True).start()
                try:
                    core('catalog.add', id='owned', url=url+'/index', publicKey=signer.public,
                         title='Owned strategy test')
                    core('catalog.verify', id='owned', envelope=signed(1, [support, archived]))
                    plan_target = dict(source='owned', package='catalog-strategy', version='1.0.0')
                    plan = core('catalog.planInstall', **plan_target)
                    core('catalog.installPlan', planDigest=plan['planDigest'], **plan_target)
                    catalog = dict(plan_target, source='catalog:owned')
                    ext('extensions.bind', enabled=True, acceptHostPermissions=True, **catalog)
                    policy.update(strategy='external', external=catalog)
                    fill('catalog', 'fixture output initial')
                    before = len(model.requests)
                    core('catalog.verify', id='owned', envelope=signed(2, [support, archived],
                        [dict(packageId='fixture-support', version='1.0.0', reason='owned fixture withdrawal')]))
                    status = run('catalog', 'derived cache after dependency withdrawal')
                    assert status['status'] != 'completed' and len(model.requests) == before, status
                finally:
                    server.shutdown()
            print('PASS exact signed strategy dependency withdrawal blocks cached context before model dispatch')
    finally:
        sdk.dc_close(store)
        model.shutdown()
print('PASS live strategy lease, exact configuration cache identity, dead worker exclusion and built-in continuation')
