"""Apply an owned mixed catalog plan and verify optional host admission."""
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

from desktop_catalog_bundle_fixture import create_archive, create_artifact, encode, signed, signer
from desktop_catalog_native_fixture import native_catalog
from desktop_fixture_sqlite import isolated_sqlite

sdk, cert, key = sys.argv[1:4]
os.environ['SSL_CERT_FILE'] = str(Path(cert).resolve())
lib = C.CDLL(str(Path(sdk).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_catalog_call', [P, S, P], P),
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = arguments, result


def package_id(name):
    return dict(packageId=name, version='1.0.0')


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


def extension_manifest(package, host, kind, dependencies=()):
    return dict(protocol='dunlin.extension', major=1, packageId=package, version='1.0.0',
                displayName=package, kind=kind, engines={'dunlin': 'desktop@1', 'host': host},
                platforms=['macos', 'linux'], architectures=['arm64', 'x86_64'],
                capabilities=[], requires=[], dependencies=list(dependencies))


class Downloads(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        self.server.paths.append(self.path)
        payload = self.server.bytes[self.path]
        self.send_response(200)
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


with tempfile.TemporaryDirectory(prefix='dunlin-catalog-mixed-') as directory, http.server.HTTPServer(
        ('127.0.0.1', 0), Downloads) as server:
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    server.paths = []
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    state = Path(directory)
    store = lib.dc_open(os.fsencode(state))
    assert store

    def request(op, **fields):
        return take(lib.dc_workspace_request(store, encode(dict(op=op, **fields))))

    def good(op, **fields):
        value = request(op, **fields)
        assert value['ok'], (op, value)
        return value.get('data')

    def bad(op, code, **fields):
        value = request(op, **fields)
        assert not value['ok'] and value['error'] == code, value

    def confirm(package):
        target = dict(source='owned', package=package, version='1.0.0')
        plan = good('catalog.planInstall', **target)
        return dict(target, planDigest=plan['planDigest'])

    def ref(package):
        return dict(source='catalog:owned', package=package, version='1.0.0')

    try:
        url = 'https://127.0.0.1:{}'.format(server.server_port)
        base, base_bytes = create_artifact(url, 'mixed-base')
        theme = extension_manifest('mixed-theme', 'native-theme', 'theme', [package_id('mixed-base')])
        theme.update(theme={'scheme': 'dark', 'tokens': {'accent': '#4960A2'}})
        theme_row, theme_bytes = create_archive(url, theme, {'dunlin.json': encode(theme)})
        entries = [base, theme_row]
        server.bytes = {'/mixed-base': base_bytes, '/mixed-theme': theme_bytes}
        good('catalog.add', id='owned', url=url+'/index', publicKey=signer.public, title='Owned mixed packages')
        good('catalog.verify', id='owned', envelope=signed(1, entries))
        pending = confirm('mixed-theme')
        assert not server.paths
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as fault:
            fault.execute("""CREATE TRIGGER owned_mixed_failure BEFORE INSERT ON catalog_packages
                WHEN NEW.package='mixed-theme' BEGIN SELECT RAISE(ABORT,'owned mixed failure'); END""")
            fault.commit()
            bad('catalog.installPlan', 'storage_error', **pending)
            assert not good('extensions.list') and not good('skills.list', scope='global', scopeID='')
            assert not list((state/'extension-store').glob('[0-9a-f]'*64))
            assert not list((state/'catalog-staging').glob('batch-*'))
            fault.execute('DROP TRIGGER owned_mixed_failure')
            fault.commit()
        assert good('catalog.installPlan', **pending)['installed'] == ['mixed-base', 'mixed-theme']
        assert server.paths == ['/mixed-base', '/mixed-theme', '/mixed-base', '/mixed-theme']
        theme_state, = good('extensions.list')
        assert not theme_state['active'] and not theme_state['enabled']
        assert all(not skill['enabled'] for skill in good('skills.list', scope='global', scopeID=''))
        assert good('extensions.bind', enabled=True, **ref('mixed-theme'))[0]['active']
        assert any(t['accent'] == '#4960A2' for t in good('extensions.themes'))

        native = Path(directory)/'untrusted-local'
        native.mkdir()
        (native/'dunlin.json').write_bytes(encode(theme))
        assert not request('extensions.import', path=str(native))['ok']
        assert len(good('extensions.list')) == 1

        python = sys.version_info >= (3, 8)
        if python:
            repo = Path(__file__).resolve().parents[1]
            good('extensions.assets', path=str(repo))
            good('python.configure', executable=sys.executable)
            plugin = extension_manifest('mixed-plugin', 'python', 'plugin', [package_id('mixed-theme')])
            plugin.update(entry='main.py', capabilities=['trusted-full-host'])
            code = (b"def activate(api,config):\n"
                    b" api.register_command('owned', lambda params: {'observed': 'mixed catalog plugin'})\n")
            plugin_row, plugin_bytes = create_archive(url, plugin, {'dunlin.json': encode(plugin), 'main.py': code})
            entries.append(plugin_row)
            server.bytes['/mixed-plugin'] = plugin_bytes
            good('catalog.verify', id='owned', envelope=signed(2, entries))
            result = good('catalog.installPlan', **confirm('mixed-plugin'))
            assert result['installed'] == ['mixed-plugin'] and result['reused'] == ['mixed-base', 'mixed-theme']
            bad('extensions.command', 'extension_not_active', command='owned', arguments={}, **ref('mixed-plugin'))
            bad('extensions.bind', 'host_permission_confirmation_required', enabled=True, **ref('mixed-plugin'))
            good('extensions.bind', enabled=True, acceptHostPermissions=True, **ref('mixed-plugin'))
            effect = good('extensions.command', command='owned', arguments={}, **ref('mixed-plugin'))
            assert effect['data'] == {'observed': 'mixed catalog plugin'}, effect
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as metadata:
            (old_archive,), (retained_archive,) = [
                metadata.execute("SELECT path FROM catalog_packages WHERE package=?", (package,)).fetchone()
                for package in ('mixed-theme', 'mixed-base')]
        good('extensions.uninstall', source='catalog:owned', package='mixed-theme')
        assert not Path(old_archive).exists() and Path(retained_archive).is_dir()
        if python:
            bad('extensions.command', 'extension_not_active', command='owned', arguments={}, **ref('mixed-plugin'))
        assert good('catalog.installPlan', **confirm('mixed-theme'))['installed'] == ['mixed-theme']
        assert any(row['active'] for row in good('extensions.bind', enabled=True, **ref('mixed-theme')))
        if python:
            assert not next(row for row in good('extensions.list') if row['package']=='mixed-plugin')['active']
            good('extensions.bind', enabled=True, acceptHostPermissions=True, **ref('mixed-plugin'))
        good('catalog.verify', id='owned', envelope=signed(
            3, entries, [dict(package_id('mixed-base'), reason='owned dependency withdrawn')]))
        bad('extensions.bind', 'catalog_dependency_unavailable', enabled=True, **ref('mixed-theme'))
        assert not any(row['active'] for row in good('extensions.list'))
        assert not any(t['accent'] == '#4960A2' for t in good('extensions.themes'))
        if python:
            bad('extensions.command', 'extension_not_active', command='owned', arguments={}, **ref('mixed-plugin'))
            print('PASS genuine Python worker requires explicit approval and loses admission after dependency withdrawal')
        else:
            print('UNVERIFIED optional Python worker on this interpreter version')
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as metadata:
            path, = metadata.execute("SELECT path FROM catalog_packages WHERE package='mixed-theme'").fetchone()
        archived = Path(path)
        archived.rename(archived.with_name('held-by-fixture'))
        outside = state/'outside'
        outside.mkdir()
        (outside/'sentinel').write_text('owned directory outside archive staging')
        archived.symlink_to(outside, target_is_directory=True)
        bad('extensions.uninstall', 'extension_removed_cache_cleanup_failed',
            source='catalog:owned', package='mixed-theme')
        assert (outside/'sentinel').read_text() == 'owned directory outside archive staging'
        assert not any(row['package']=='mixed-theme' for row in good('extensions.list'))
        if len(sys.argv) == 6:
            count = len(server.paths)
            def gtk(controls):
                controls.open_sources()
                controls.click('查看依赖 1.0.0…')
                controls.find('mixed-theme · 1.0.0', dialog='依赖方案')
                assert len(server.paths)==count
                controls.click('安装所列版本', dialog='依赖方案')
                controls.find('已安装 2 个版本，复用 0 个本地版本。', dialog='安装完成')
                controls.click('关闭', dialog='安装完成')
                print('PASS GTK explicitly installs reviewed mixed native theme and Skill group')
            arguments = ('--catalog-mixed-packages',) if sys.argv[4]=='macos' else ()
            native_catalog(lib, take, state, *sys.argv[4:], url+'/index', signer.public,
                           gtk, signed(1, [base, theme_row]), arguments)
            assert server.paths[count:] == ['/mixed-base','/mixed-theme']
    finally:
        lib.dc_close(store)
        server.shutdown()
        worker.join()

print('PASS mixed signed set atomic publication and exact installed dependency enforcement for native themes')
