"""Owned extension transition fixture for real GTK and macOS settings hosts."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from desktop_catalog_native_fixture import GtkCatalogControls

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_identity_open', [S], P), ('dc_identity_close', [P], None),
    ('dc_identity_request', [P, S], P), ('dc_open', [S], P), ('dc_close', [P], None),
    ('dc_free', [P], None), ('dc_extensions_call', [P, S, P], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def check(reply):
    assert reply['ok'], reply
    return reply.get('data')


assets, backend, executable = Path(sys.argv[2]).resolve(), sys.argv[3], str(Path(sys.argv[4]).resolve())
with tempfile.TemporaryDirectory(prefix='dunlin-native-extension-switch-') as tmp:
    root = Path(tmp)
    data, home, package = root/'data', root/'home', root/'package'
    for folder in (data,home,package):
        folder.mkdir(mode=0o700)
    identity = sdk.dc_identity_open(os.fsencode(data))
    assert identity
    try:
        row, = (row for row in check(take(sdk.dc_identity_request(identity,b'{"op":"list"}'))) if row['selected'])
    finally:
        sdk.dc_identity_close(identity)
    store = sdk.dc_open(os.fsencode(row['directory']))
    assert store
    marker = root/'effect'
    try:
        def raw(op, **fields):
            return take(sdk.dc_extensions_call(store, json.dumps(dict(op=op,**fields)).encode(),None))

        def ext(op, **fields):
            return check(raw(op, **fields))

        ext('extensions.assets', path=str(assets))
        ext('python.configure', executable=os.environ.get('DUNLIN_TEST_PYTHON', sys.executable))
        for version in ('1.0.0','2.0.0'):
            manifest = dict(protocol='dunlin.extension',major=1,kind='plugin',
                            packageId='switch-native-owned',displayName='Owned native switch',
                            version=version,engines={'host':'python','dunlin':'desktop@1'},
                            entry='main.py',capabilities=[],requires=[],dependencies=[])
            (package/'dunlin.json').write_text(json.dumps(manifest))
            body = ('from pathlib import Path\ndef activate(api, config):\n'
                    ' with Path({!r}).open("a") as f: f.write("owned effect\\n")\n'.format(str(marker))
                    if version=='1.0.0' else
                    'def activate(api, config):\n raise RuntimeError("owned version rejected")\n')
            (package/'main.py').write_text(body)
            installed, = ext('extensions.import', path=str(package))
        ref = {k: installed[k] for k in ('source','package')}
        ext('extensions.bind', enabled=True, acceptHostPermissions=True, version='1.0.0', **ref)
        answer = raw('extensions.bind', enabled=True, acceptHostPermissions=True, version='2.0.0', **ref)
        assert not answer['ok'] and answer['error']=='extension_activation_failed',answer
        history = ext('extensions.switches', **ref)
        assert history[0]['rollbackAvailable'],history
        assert marker.read_text()=='owned effect\n'
    finally:
        sdk.dc_close(store)
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(root/'config'),
               XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
               GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    command = [executable,'--data-dir',str(data)]
    if backend=='macos':
        command += ['--assets',str(assets)]
    log = Path(sys.argv[5]).resolve()
    with log.open('wb') as output:
        process = subprocess.Popen(command,env=env,stdout=output,stderr=output)
        try:
            if backend=='gtk':
                controls = GtkCatalogControls(process)
                controls.click('设置…')
                controls.click('插件')
                controls.click('切换记录')
                history_dialog = '版本切换记录'
                confirm_dialog = '恢复此前版本？'
                controls.find('1.0.0 → 2.0.0 · 失败', dialog=history_dialog)
                controls.click('恢复 1.0.0…', dialog=history_dialog)
                controls.click('取消', dialog=confirm_dialog)
                assert marker.read_text()=='owned effect\n'
                controls.click('切换记录')
                controls.click('恢复 1.0.0…', dialog=history_dialog)
                controls.click('确认恢复', dialog=confirm_dialog)
                controls.find('1.0.0 · 已启用')
                controls.click('切换记录')
                controls.find('恢复此前版本：已确认', dialog=history_dialog)
            else:
                assert backend=='macos' and process.wait(timeout=60)==0
            assert marker.read_text()=='owned effect\n'*2
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
print('PASS actual native {} settings observes exact transition and an explicit single rollback'.format(backend))
