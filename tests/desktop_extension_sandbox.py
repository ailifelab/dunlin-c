"""Exercise installed sandboxed packages through the real desktop lifetime."""
from contextlib import closing
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
import time

from desktop_fixture_sqlite import isolated_sqlite

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Cancel)]


for n, a, r in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_extensions_call', [P, S, P], P),
]:
    fn = getattr(lib, n)
    fn.argtypes, fn.restype = a, r

plugin = '''
import os
from pathlib import Path
import socket
import subprocess
import time

def activate(api, config):
    generation = os.urandom(16).hex()
    home = Path(os.environ['HOME'])
    activations = home / 'activations'
    if config.get('sandboxed'):
        count = int(activations.read_text()) if activations.exists() else 0
        activations.write_text(str(count + 1))

    def read(path):
        try:
            return path.read_text()
        except (FileNotFoundError, PermissionError):
            return None

    def probe(args):
        package_file = Path(__file__).with_name('allowed.txt')
        if args.get('writeScratch'):
            (home / 'fixture-scratch').write_text('owned by left')
        limits = {}
        if args.get('checkLimits'):
            for name, operation in (
                ('packageWrite', lambda: package_file.write_text('unsafe')),
                ('socket', lambda: socket.socket(socket.AF_INET, socket.SOCK_STREAM).close()),
                ('spawn', lambda: subprocess.run(['/bin/true'], check=True)),
            ):
                try:
                    operation()
                except PermissionError:
                    limits[name] = True
                else:
                    limits[name] = False
        return {'generation': generation, 'pid': os.getpid(), 'home': str(home),
                'uid': os.geteuid(), 'package': package_file.read_text(),
                'seen': read(Path(args['path'])), 'limits': limits,
                'scratch': read(home / 'fixture-scratch'),
                'activations': read(activations) if config.get('sandboxed') else None}
    def slow(args):
        (home / 'cancel-started').write_text('owned invocation')
        time.sleep(25)
        (home / 'cancel-ended').write_text('unexpected long effect')
        return {'finished': True}
    api.register_command('probe', probe)
    api.register_command('slow', slow)
    api.contribute('owned-command', {'kind':'command','title':'Owned command','command':'probe'})
'''


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


def no(raw, code):
    assert not raw['ok'] and raw['error'] == code, raw


with tempfile.TemporaryDirectory(prefix='dunlin-sandbox-lifecycle-') as temporary:
    root = Path(temporary).resolve()
    private = root/'private'
    private.mkdir(mode=0o700)
    other = root/'outside.txt'
    other.write_text('verified outside data')
    store = lib.dc_open(os.fsencode(private))
    assert store
    assets = str(Path(sys.argv[2]).resolve())

    def request(op, hooks=None, **fields):
        return take(lib.dc_extensions_call(store, json.dumps(dict(op=op, **fields)).encode(), hooks))

    def good(op, **fields):
        value = request(op, **fields)
        assert value['ok'], value
        return value['data']

    def create(package, grade):
        folder = root/package
        folder.mkdir()
        manifest = dict(protocol='dunlin.extension', major=1, kind='plugin', packageId=package,
                        displayName=package, version='1.0.0', engines={'host': 'python', 'dunlin': 'desktop@1'},
                        entry='main.py', dependencies=[], capabilities=[], requires=['dunlin.contributions@1'])
        if grade:
            manifest['permissionModel'] = grade
        (folder/'dunlin.json').write_text(json.dumps(manifest))
        (folder/'main.py').write_text(plugin.replace(
            "config.get('sandboxed')", str(grade == 'sandboxed')))
        (folder/'allowed.txt').write_text('approved')
        return str(folder)

    def import_package(package, grade):
        row = next(row for row in good('extensions.import', path=create(package, grade))
                   if row['package'] == package)
        return {k: row[k] for k in ('source', 'package', 'version')}

    def enabled(ref, value=True):
        return good('extensions.bind', enabled=value, acceptHostPermissions=value, **ref)

    def probe(ref, path=other, **arguments):
        return good('extensions.command', command='probe',
                    arguments={'path': str(path), **arguments}, **ref)['data']

    try:
        good('extensions.assets', path=assets)
        assert good('python.configure', executable=sys.executable) == {}
        guest = sys.platform == 'darwin'
        available = guest or '--available' in sys.argv[3:]
        absent = '--expect-no-guest' in sys.argv[3:]
        if absent:
            assert guest and '--available' not in sys.argv[3:]
        if not available or absent:
            isolated = import_package('isolated', 'sandboxed')
            if absent:
                no(request('extensions.bind', enabled=True, **isolated),
                   'host_permission_confirmation_required')
            no(request('extensions.bind', enabled=True, acceptHostPermissions=True, **isolated),
               'worker_os_sandbox_unavailable')
            assert not any(row['active'] for row in good('extensions.list'))
            if absent:
                assert not good('extensions.contributions')
            print('PASS desktop cannot admit an explicitly sandboxed package on this platform')
            sys.exit(0)

        no(request('extensions.import', path=create('unknown', 'test-undefined')), 'invalid_extension_permission_model')
        left = import_package('left', 'sandboxed')
        right = import_package('right', 'sandboxed')
        trusted = import_package('trusted', None)
        no(request('extensions.bind', enabled=True, **left), 'host_permission_confirmation_required')
        for ref in (left, right, trusted):
            enabled(ref)
        states = {r['package']: r for r in good('extensions.list')}
        assert all(isolated['active'] for isolated in states.values()), states
        first = probe(left, writeScratch=True, checkLimits=guest)
        second = probe(right, checkLimits=guest)
        third = probe(trusted)
        assert first['seen'] is None and second['seen'] is None and third['seen'] == 'verified outside data'
        assert all(row['package'] == 'approved' for row in (first, second, third))
        assert first['scratch'] == 'owned by left' and second['scratch'] is None
        assert len({row['generation'] for row in (first, second, third)}) == 3
        left_home, right_home = Path(first['home']), Path(second['home'])
        assert len(good('extensions.contributions')) == 3
        assert first['activations'] == second['activations'] == '1'
        if guest:
            for row in (first, second):
                assert row['uid'] == 65534, row
                assert row['limits'] == dict(packageWrite=True, socket=True, spawn=True), row
        else:
            assert len({row['pid'] for row in (first, second, third)}) == 3
            assert left_home.parent == right_home.parent and left_home != right_home
            assert probe(left, right_home/'activations')['seen'] is None
            assert (left_home/'activations').read_text() == '1'
            assert (right_home/'activations').read_text() == '1'

        enabled(left, False)
        no(request('extensions.command', command='probe', arguments={'path': str(other)}, **left), 'extension_not_active')
        assert probe(right)['generation'] == second['generation']
        enabled(left)
        left_restart = probe(left)
        assert left_restart['generation'] != first['generation']
        assert left_restart['activations'] == ('1' if guest else '2')
        assert left_restart['scratch'] == (None if guest else 'owned by left')
        if guest:
            # The guest scratch is private. A cancelled response with unknown
            # effect confirms that the transport had already sent the request.
            deadline = time.monotonic() + 1.0
            cancel = Cancel(lambda _: int(time.monotonic() >= deadline))
        else:
            assert (left_home/'activations').read_text() == '2'
            cancel = Cancel(lambda _: int((left_home/'cancel-started').exists()))
        hooks = Hooks(None, None, None, cancel)
        interrupted = request('extensions.command', C.byref(hooks), command='slow', arguments={}, **left)
        no(interrupted, 'extension_effect_unknown')
        if guest:
            assert interrupted['data']['error'] == 'cancelled', interrupted
        else:
            assert (left_home/'cancel-started').is_file() and not (left_home/'cancel-ended').exists()
        assert probe(right)['generation'] == second['generation']
        assert probe(trusted)['generation'] == third['generation']
        with closing(isolated_sqlite.connect(private/'conversations.sqlite')) as db:
            assert db.execute("SELECT status FROM extension_calls WHERE method='slow'").fetchall() == [('unknown',)]
            assert db.execute("SELECT enabled FROM extension_bindings WHERE package='left'").fetchone() == (0,)

        # Store shutdown and explicit restore grant a new process only to the
        # still enabled versions. The unknown call does not replay.
        lib.dc_close(store)
        store = lib.dc_open(os.fsencode(private))
        assert store
        good('extensions.assets', path=assets)
        restore = good('extensions.restore')
        assert restore['restored'] == 2 and not restore['failed'], restore
        no(request('extensions.command', command='probe', arguments={'path': str(other)}, **left), 'extension_not_active')
        restored_right = probe(right)
        assert restored_right['generation'] != second['generation']
        assert restored_right['activations'] == ('1' if guest else '2')
        assert restored_right['seen'] is None and probe(trusted)['seen'] == 'verified outside data'
        if not guest:
            assert (left_home/'activations').read_text() == '2'
            assert not (left_home/'cancel-ended').exists()
            assert (right_home/'activations').read_text() == '2'
        stopped = good('extensions.quiesce')
        assert stopped['closed'] == 2, stopped
        assert good('extensions.restore')['restored'] == 2
        assert probe(right)['activations'] == ('1' if guest else '3')
        if not guest:
            assert (right_home/'activations').read_text() == '3'
        with closing(isolated_sqlite.connect(private/'conversations.sqlite')) as db:
            assert db.execute("SELECT status FROM extension_calls WHERE method='slow'").fetchall() == [('unknown',)]
        good('extensions.uninstall', source=right['source'], package=right['package'])
        assert all(x['package'] != 'right' for x in good('extensions.list'))
    finally:
        if store:
            lib.dc_close(store)
print('PASS installed packages use dedicated OS policy, independent cancel and durable restart without replay')
