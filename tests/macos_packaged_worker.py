"""Cold restore through the actual acceptance app, with no UI automation.

Run with an ad-hoc acceptance app, its verified mac_worker_guest_fixture
library and a new scratch directory under build/. The library seeds only the
private binding. The application must stage the Worker from its own signature.
"""
import ctypes as C
import os
from pathlib import Path
import plistlib
import sqlite3
import subprocess
import sys
import time

from desktop_skill_draft_management import SDK, wire


def bind(sdk, private, assets, package, enabled):
    db = sdk.lib.dc_open(os.fsencode(private))
    assert db
    call = sdk.lib.dc_extensions_call
    call.argtypes = [C.c_void_p, C.c_char_p, C.c_void_p]
    call.restype = C.c_void_p

    def request(op, **fields):
        result = sdk.take(call(db, wire(dict(op=op, **fields)), None))
        assert result['ok'], result.get('error')
        return result.get('data')

    try:
        request('extensions.assets', path=str(assets))
        rows = request('extensions.import', path=str(package)) if enabled else request('extensions.list')
        row = next(x for x in rows if x['package'] == 'sample')
        ref = {key: row[key] for key in ('source', 'package', 'version')}
        request('extensions.bind', enabled=enabled, acceptHostPermissions=enabled, **ref)
        assert next(x for x in request('extensions.list') if x['package'] == 'sample')['active'] == enabled
    finally:
        sdk.lib.dc_close(db)


def check(private, enabled, expected):
    with sqlite3.connect((private / 'conversations.sqlite').as_uri() + '?mode=ro', uri=True) as db:
        flags = db.execute("SELECT version,enabled FROM extension_bindings WHERE package='sample'").fetchall()
        faults = db.execute('SELECT phase,error FROM extension_faults').fetchall()
        calls = db.execute('SELECT method,status FROM extension_calls ORDER BY rowid').fetchall()
    print(flags, faults, calls, flush=True)
    assert flags == [('1.0.0', int(enabled))]
    assert not faults and calls == [(method, 'reported') for method in expected]


def workers(pid):
    rows = subprocess.check_output(['/bin/ps', '-axo', 'pid=,ppid=,comm='], text=True)
    return {int(fields[0]) for row in rows.splitlines()
            if len(fields := row.split(None, 2)) == 3 and int(fields[1]) == pid
            and Path(fields[2]).name == 'dunlin-worker-guest-helper'}


def launch(app, root, private, enabled, expected):
    home = str(root / 'home')
    env = dict(HOME=home, CFFIXED_USER_HOME=home, TMPDIR=str(root / 'tmp'),
               XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, PATH='/usr/bin:/bin:/usr/sbin:/sbin')
    with (root / 'launch.log').open('ab') as log:
        process = subprocess.Popen([app / 'Contents/MacOS/Dunlin Copilot', '--data-dir', root / 'data'],
                                   env=env, stdout=log, stderr=log)
    seen = set()
    try:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            assert process.poll() is None
            seen.update(workers(process.pid))
            time.sleep(.25)
        print('app', process.pid, 'workers', sorted(seen), flush=True)
        if enabled:
            expected.append('plugins.bind')
        check(private, enabled, expected)
        assert len(seen) == int(enabled) and workers(process.pid) == seen
    finally:
        try:
            subprocess.run([root / 'quit', str(process.pid), app], env=env, timeout=8, check=True)
            assert process.wait(timeout=15) == 0
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)
    for child in seen:
        try:
            os.kill(child, 0)
        except ProcessLookupError:
            continue
        raise AssertionError('Worker survived normal app termination')
    if enabled:
        expected.append('plugins.quiesce')
    check(private, enabled, expected)


def main(app, library, root):
    build = Path('build').resolve()
    if not __debug__ or not all(build in path.parents for path in (app, library, root)):
        raise ValueError('Use isolated build paths and Python assertions')
    info = plistlib.loads((app / 'Contents/Info.plist').read_bytes())
    if info['CFBundleIdentifier'] != 'org.dunlin.desktop.acceptance':
        raise ValueError('Only a dedicated acceptance bundle is permitted')
    subprocess.run(['codesign', '--verify', '--deep', '--strict', app], check=True)
    root.mkdir(mode=0o700)
    data, package = root / 'data', root / 'sample'
    for path in (data, package, root / 'home', root / 'tmp'):
        path.mkdir(mode=0o700)
    # Request normal termination, so the app must settle its lifecycle log.
    source = root / 'quit.swift'
    source.write_text('''import AppKit
let args = CommandLine.arguments
guard let pid = pid_t(args[1]), let app = NSRunningApplication(processIdentifier: pid),
      app.bundleIdentifier == "org.dunlin.desktop.acceptance",
      app.bundleURL?.resolvingSymlinksInPath().path == args[2], app.terminate()
else { exit(1) }
''')
    subprocess.run(['swiftc', '-j', '1', '-num-threads', '1', '-module-cache-path', root / 'cache',
                    source, '-o', root / 'quit'], check=True)
    sdk = SDK(library)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        rows = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))['data']
        private = Path(next(row['directory'] for row in rows if row['selected'])).resolve()
        assert private == data or data in private.parents
    finally:
        sdk.lib.dc_identity_close(catalog)
    (package / 'dunlin.json').write_bytes(wire(dict(
        protocol='dunlin.extension', major=1, kind='plugin', packageId='sample', displayName='sample',
        version='1.0.0', engines={'host': 'python', 'dunlin': 'desktop@1'}, entry='main.py',
        dependencies=[], capabilities=[], requires=['dunlin.contributions@1'], permissionModel='sandboxed')))
    (package / 'main.py').write_text("""def activate(api, config):
    api.register_command('probe', lambda arguments: {'ok': True})
    api.contribute('owned-command', {'kind':'command','title':'Owned command','command':'probe'})
""")
    assets = app / 'Contents/Resources/ExtensionAssets'
    bind(sdk, private, assets, package, True)
    expected = ['plugins.bind']
    check(private, True, expected)
    for _ in range(2):
        launch(app, root, private, True, expected)
    # A cold disable has no previous or target Worker and must send no RPC.
    bind(sdk, private, assets, package, False)
    check(private, False, expected)
    launch(app, root, private, False, expected)
    print('PASS packaged Worker cold restore, normal shutdown, disabled startup and no tool calls')


if __name__ == '__main__':
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
