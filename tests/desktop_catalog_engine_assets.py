"""Signed catalog acquisition of an actual Cordis bundle over private HTTPS."""
import argparse
import base64
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from desktop_compatibility_engine import C, Cancel, Event, Fixture, Hooks, SDK, P, S, digest, stage_assets, wire
from desktop_catalog_native_fixture import GtkCatalogControls
from fixture_ed25519 import Signer


def verify_gtk(f, root, base, executable, expected, withdraw, target_version='0.2.1-rc.3'):
    f.close()
    home = root / 'home'
    home.mkdir(mode=0o700)
    environment = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(root / 'config'),
                       XDG_CACHE_HOME=str(root / 'cache'), XDG_DATA_HOME=str(root / 'local'),
                       NO_AT_BRIDGE='0', GDK_BACKEND='x11', GTK_MODULES='gail:atk-bridge')
    log = root / 'gtk.log'
    try:
        with log.open('wb') as output:
            process = subprocess.Popen([str(executable), '--data-dir', str(base)], env=environment,
                                       stdout=output, stderr=output)
            try:
                controls = GtkCatalogControls(process)
                controls.open_sources()
                controls.click('下载并验证 1.0.0')
                dialog = '审核兼容引擎切换'
                controls.click('审核切换 1.0.0…')
                controls.find(expected, dialog=dialog)
                controls.find('DSH 0.2.1-rc.3 · Cordis 4.0.5 · Node 26.13.0', dialog=dialog)
                controls.find(f'DSH {target_version} · Cordis 4.0.5 · Node 26.13.0', dialog=dialog)
                controls.find('engine-owned · 1.0.0', dialog=dialog)
                controls.click('取消', dialog=dialog)
                controls.click('审核切换 1.0.0…')
                controls.find(expected, dialog=dialog)
                controls.click('确认切换', dialog=dialog)
                controls.find('兼容引擎已切换。')
                withdraw()
                controls.click('同步')
                button = controls.find('下载并验证 1.0.0')
                assert not button.get_state_set().contains(controls.atspi.StateType.SENSITIVE)
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=10)
    except BaseException:
        print(log.read_text(encoding='utf-8', errors='replace')[-5000:])
        raise
    f.open()
    receipt, = f.good('compat.transitions')
    assert receipt['state'] == 'published' and receipt['oldStopped'], receipt
    assert receipt['plan']['target']['assetDigest'] == expected
    assert receipt['plan']['target']['engine'] == target_version
    assert receipt['plan']['target']['path'] == receipt['plan']['current']['path'] == str(f.old)
    assert not f.good('extensions.list')[0]['enabled']
    print('PASS GTK download, exact digest review, cancel, explicit switch, and disabled withdrawn asset')


def run(root, sdk, assets, node, certificate, key, gtk=None, second_assets=None):
    base = root / 'state'
    base.mkdir(mode=0o700)
    state = base
    if gtk:
        identities = sdk.lib.dc_identity_open(os.fsencode(base))
        assert identities
        try:
            listing = sdk.take(sdk.lib.dc_identity_request(identities, b'{"op":"list"}'))
            assert listing['ok'], listing
            selected, = [item for item in listing['data'] if item['selected']]
            state = Path(selected['directory'])
        finally:
            sdk.lib.dc_identity_close(identities)
    f = Fixture(sdk, root, state, assets, node)
    staged = stage_assets(f, root)
    original = root / 'engine.bin'
    builder = Path(__file__).resolve().parents[1] / 'scripts' / 'package-dsh-engine-assets.py'
    packed = json.loads(subprocess.check_output([sys.executable, str(builder), str(staged), str(original)]))
    assert original.stat().st_size > 12 * 1024 * 1024
    signer = Signer(hashlib.sha256(b'owned engine asset catalog fixture').digest())
    issued = int(time.time()) - 1
    requests = []
    served = {}
    got_archive = threading.Event()

    class Peer(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            requests.append(self.path)
            choice = served.get(self.path)
            if choice is None:
                self.send_error(404)
                return
            try:
                self.send_response(200)
                if isinstance(choice, bytes):
                    self.send_header('Content-Length', str(len(choice)))
                    self.end_headers()
                    self.wfile.write(choice)
                else:
                    self.send_header('Content-Length', str(choice.stat().st_size))
                    self.end_headers()
                    got_archive.set()
                    with choice.open('rb') as src:
                        while True:
                            data = src.read(65536)
                            if not data:
                                break
                            self.wfile.write(data)
            except (OSError, ssl.SSLError):
                # Cancellation can close the transport before the body is sent.
                pass

    class Server(http.server.HTTPServer):
        pass

    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(str(certificate), str(key))
    os.environ['SSL_CERT_FILE'] = str(certificate)
    with Server(('127.0.0.1', 0), Peer) as peer:
        peer.socket = tls.wrap_socket(peer.socket, server_side=True)
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        url = 'https://127.0.0.1:{}'.format(peer.server_address[1])

        def entry(package, sha, path, dsh='0.2.1-rc.3', manifest=None):
            return dict(kind='engine-assets', packageId=package, displayName=package,
                        publisher='Owned', license='MIT',
                        versions=[dict(version='1.0.0', digest=sha, manifestDigest=manifest or packed['manifestDigest'],
                                       artifactSource=dict(type='https_immutable_archive', format=packed['format'],
                                                           url=url + path),
                                       platforms=['macos', 'linux'], architectures=['arm64', 'x86_64'],
                                       dependencies=[], capabilities=[],
                                       engines=dict(dunlin='desktop@1', host='node-dsh', dsh=dsh))])

        def publish(revision, entries, withdrawals=()):
            raw = wire(dict(protocol='dunlin.catalog', major=1, catalogId='owned-engine', title='Owned engine',
                            publisher='Owned', keyId='owned-key', revision=revision, issuedAt=issued,
                            expiresAt=issued + 3600, entries=entries, withdrawals=list(withdrawals)))
            served['/catalog'] = wire(dict(algorithm='Ed25519', payload=base64.b64encode(raw).decode(),
                                            signature=signer.sign(raw)))

        def call(op, hooks=None, **fields):
            return sdk.take(sdk.lib.dc_catalog_call(f.db, wire(dict(op=op, **fields)), hooks))

        def good(op, **fields):
            r = call(op, **fields)
            assert r['ok'], r
            return r['data']

        def download(package, **fields):
            return call('catalog.installEngineAssets', source='owned', package=package, version='1.0.0', **fields)

        def check_error(result, expected):
            assert not result['ok'] and result['error'] == expected, (expected, result)

        def verify_independent_release():
            rc3, rc4 = '0.2.1-rc.3', '0.2.1-rc.4'
            alternate = root / 'second.bin'
            second = json.loads(subprocess.check_output(
                [sys.executable, str(builder), str(second_assets), str(alternate)]))
            selected = second['manifestDigest']
            forged = root / 'forged.bin'
            old_manifest = staged / 'assets.json'
            relabeled = json.loads(old_manifest.read_text())
            relabeled.update(dsh=rc4, commit=json.loads((second_assets / 'assets.json').read_text())['commit'])
            old_manifest.write_bytes(wire(relabeled))
            forged_package = json.loads(subprocess.check_output(
                [sys.executable, str(builder), str(staged), str(forged)]))
            served.update({'/first': original, '/second': alternate, '/forged': forged})
            publish(1, [
                entry('second', second['digest'], '/second', rc4, selected),
                entry('wrong-old-label', second['digest'], '/second', rc3, selected),
                entry('wrong-new-label', packed['digest'], '/first', rc4),
                entry('forged', forged_package['digest'], '/forged', rc4, forged_package['manifestDigest']),
                entry('unknown', second['digest'], '/second', '0.2.1-rc.99', selected),
            ])
            good('catalog.add', id='owned', title='Engine fixture', url=url + '/catalog', publicKey=signer.public)
            snapshot, = good('catalog.refresh', id='owned')
            versions = {row['packageId']: row['versions'][0] for row in snapshot['entries']}
            assert versions['second']['installable'], versions['second']
            assert versions['unknown']['reason'] == 'compatibility_asset_provider_unsupported'
            assert not f.status()['healthy']
            f.prepare()
            f.install(root)
            if gtk:
                publish(2, [entry('second', second['digest'], '/second', rc4, selected)])
                good('catalog.refresh', id='owned')
                retired = dict(packageId='second', version='1.0.0', reason='owned revocation test')
                verify_gtk(f, root, base, gtk, selected,
                           lambda: publish(3, [entry('second', second['digest'], '/second', rc4, selected)], [retired]),
                           target_version=rc4)
                return
            first = dict(f.reference)
            relative_workspace = Path('.dsh/storage/workspace.json')
            legacy_workspace = state / 'Compatibility' / 'dsh' / relative_workspace
            legacy_workspace.parent.parent.mkdir(mode=0o700, exist_ok=True)
            legacy_workspace.parent.mkdir(mode=0o700, exist_ok=True)
            workspace = {'unit': {'name': 'workspace', 'version': 2},
                         'global': dict(initialized=True, defaultWorkspaceId='rc3-only',
                                        workspaceIds=[], archivedSessionIds=[], pinnedSessionIds=[]),
                         'tables': {'workspaces': {}}}
            original_workspace = wire(workspace)
            legacy_workspace.write_bytes(original_workspace)
            legacy_workspace.chmod(0o600)
            check_error(download('unknown'), 'compatibility_asset_provider_unsupported')
            check_error(download('wrong-old-label'), 'engine_asset_integrity_failed')
            check_error(download('wrong-new-label'), 'engine_asset_integrity_failed')
            check_error(download('forged'), 'engine_asset_integrity_failed')
            f.bad('compat.plan', 'compatibility_candidate_identity_unavailable', assetDigest=selected)
            assert download('second')['data']['assetDigest'] == selected
            f.call_plugin('after independent staging')
            assert f.status()['generation'] == f.initial['generation']
            plan = f.good('compat.plan', assetDigest=selected)
            assert plan['current']['engine'] == rc3 and plan['target']['engine'] == rc4, plan
            assert plan['current']['path'] == plan['target']['path'] == str(f.old)
            assert plan['affected'][0]['package'] == first['package']
            result = f.good('compat.switch', assetDigest=selected, review=plan['review'])
            assert rc4 in result['baseline'] and result['healthy']
            f.bad('extensions.bind', 'dsh_version_unsupported', enabled=True, acceptHostPermissions=True, **first)
            release = root / 'rc4-plugin'
            release.mkdir()
            f.install(release, engine=rc4, package='engine-rc4-owned')
            f.call_plugin('while rc.4 is active')
            published, = f.good('compat.transitions')
            selected_workspace = state / 'Compatibility' / 'profiles' / str(published['id']) / relative_workspace
            assert selected_workspace.read_bytes() == original_workspace
            workspace['global']['defaultWorkspaceId'] = 'rc4-only'
            replacement_workspace = wire(workspace)
            selected_workspace.write_bytes(replacement_workspace)
            assert legacy_workspace.read_bytes() == original_workspace
            f.close()
            f.open()
            assert not f.good('extensions.restore')['errors']
            assert rc4 in f.status()['baseline'] and f.status()['healthy']
            f.call_plugin('after rc.4 cold recovery')
            assert selected_workspace.read_bytes() == replacement_workspace
            rollback = f.plan(rollback=published['id'])
            assert rollback['target'] == plan['current'] and rollback['current'] == plan['target']
            result = f.good('compat.switch', **f.switch_args(rollback))
            assert rc3 in result['baseline'] and result['healthy']
            restored, *_ = f.good('compat.transitions')
            restored_workspace = state / 'Compatibility' / 'profiles' / str(restored['id']) / relative_workspace
            assert restored_workspace.read_bytes() == original_workspace
            assert selected_workspace.read_bytes() == replacement_workspace
            f.good('extensions.bind', enabled=True, acceptHostPermissions=True, **first)
            f.reference = first
            f.call_plugin('after exact rc.3 rollback')
            print('PASS independent signed rc.3/rc.4 selection, version gates, workspace migration, cold recovery and rollback')

        try:
            if second_assets:
                verify_independent_release()
                return
            original_meta = entry('engine', packed['digest'], '/artifact')
            wrong_digest = entry('wrong-digest', 'a' * 64, '/artifact')
            extra = root / 'extra.bin'
            # An authenticated archive with bytes beyond the manifest is invalid.
            with original.open('rb') as source, extra.open('wb') as out:
                shutil.copyfileobj(source, out)
                out.write(b'extra')
            malformed = entry('extra', digest(extra), '/extra')
            entries = [original_meta, wrong_digest, malformed]
            served.update({'/artifact': original, '/extra': extra})
            publish(1, entries)
            good('catalog.add', id='owned', title='Engine fixture', url=url + '/catalog', publicKey=signer.public)
            published = good('catalog.refresh', id='owned')
            assert published[0]['entries'][0]['versions'][0]['installable']
            f.prepare()
            f.install(root)
            withdrawal = dict(packageId='engine', version='1.0.0', reason='owned revocation test')
            if gtk:
                publish(2, [original_meta])
                good('catalog.refresh', id='owned')
                verify_gtk(f, root, base, gtk, packed['manifestDigest'],
                           lambda: publish(3, [original_meta], [withdrawal]))
                return
            check_error(download('wrong-digest'), 'engine_asset_digest_mismatch')
            check_error(download('extra'), 'invalid_engine_asset_archive')
            assert not list((state / 'catalog-staging').glob('batch-*'))
            got_archive.clear()

            @Cancel
            def stop(_):
                return got_archive.is_set()

            hooks = Hooks(None, Event(), None, stop)
            check_error(download('engine', hooks=C.byref(hooks)), 'cancelled')
            assert not list((state / 'catalog-staging').glob('batch-*'))
            assert f.status()['generation'] == f.initial['generation']
            f.call_plugin('after failed downloads')

            selection = good('catalog.install', source='owned', package='engine', version='1.0.0')
            expected = packed['manifestDigest']
            assert selection['assetDigest'] == expected
            count = requests.count('/artifact')
            assert download('engine')['data'] == selection and requests.count('/artifact') == count
            plan = f.good('compat.plan', assetDigest=expected)
            assert plan['current']['path'] == plan['target']['path'] and plan['target']['assetDigest'] == expected
            installed = Path(plan['target']['assets'])
            assert digest(installed / 'assets.json') == expected
            good('catalog.remove', id='owned')
            f.bad('compat.switch', 'compatibility_asset_release_unavailable', assetDigest=expected, review=plan['review'])
            f.call_plugin('disabled catalog')
            good('catalog.restore', id='owned')
            f.good('compat.switch', assetDigest=expected, review=plan['review'])
            receipt, = f.good('compat.transitions')
            good('catalog.remove', id='owned')
            f.close()
            f.open()
            assert 'compatibility_asset_release_unavailable' in f.good('extensions.restore')['errors']
            assert not f.status()['healthy']
            good('catalog.restore', id='owned')
            assert not f.good('extensions.restore')['errors'] and f.status()['healthy']
            publish(2, entries, [withdrawal])
            refreshed = good('catalog.refresh', id='owned')
            assert refreshed[0]['entries'][0]['versions'][0]['reason'] == 'version_withdrawn'
            publish(3, entries)
            good('catalog.refresh', id='owned')
            check_error(download('engine'), 'version_withdrawn')
            rollback = f.plan(rollback=receipt['id'])
            assert f.good('compat.switch', **f.switch_args(rollback))['healthy']
            f.bad('compat.plan', 'compatibility_asset_release_unavailable', assetDigest=expected)
            print('PASS signed HTTPS engine bundle:', original.stat().st_size,
                  'bytes; digest/cancel failures, exact staging and rollback, durable withdrawal')
        finally:
            peer.shutdown()
            thread.join()
            f.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('sdk', 'assets', 'node', 'certificate', 'key'):
        parser.add_argument(name, type=Path)
    parser.add_argument('gtk', nargs='?', type=Path)
    parser.add_argument('--second-assets', type=Path)
    args = parser.parse_args()
    sdk = SDK(str(args.sdk))
    sdk.lib.dc_extensions_call.argtypes, sdk.lib.dc_extensions_call.restype = [P, S, C.POINTER(Hooks)], P
    sdk.lib.dc_catalog_call.argtypes, sdk.lib.dc_catalog_call.restype = [P, S, C.POINTER(Hooks)], P
    with tempfile.TemporaryDirectory(prefix='dunlin-engine-catalog-') as directory:
        run(Path(directory), sdk, *(p.resolve() for p in (args.assets, args.node, args.certificate, args.key)),
            gtk=args.gtk.resolve() if args.gtk else None,
            second_assets=args.second_assets.resolve() if args.second_assets else None)
