"""Click the sandbox confirmation in an owned GTK runtime and observe package activation."""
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
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_extensions_call', [P, S, P], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        result = json.loads(C.string_at(raw))
        assert result['ok'], result
        return result.get('data')
    finally:
        sdk.dc_free(raw)

assets, app = (Path(argument).resolve() for argument in sys.argv[2:4])
with tempfile.TemporaryDirectory(prefix='dunlin-gtk-sandbox-') as directory:
    root = Path(directory)
    data, home, package = root/'data', root/'home', root/'package'
    for folder in (data, home, package):
        folder.mkdir(mode=0o700)
    id_store = sdk.dc_identity_open(os.fsencode(data))
    assert id_store
    try:
        selected, = (row for row in take(sdk.dc_identity_request(id_store, b'{"op":"list"}')) if row['selected'])
    finally:
        sdk.dc_identity_close(id_store)
    store = sdk.dc_open(os.fsencode(selected['directory']))
    assert store
    try:
        def ext(op, **fields):
            return take(sdk.dc_extensions_call(store, json.dumps(dict(op=op, **fields)).encode(), None))

        ext('extensions.assets', path=str(assets))
        ext('python.configure', executable=sys.executable)
        manifest = dict(protocol='dunlin.extension', major=1, kind='plugin',
                        packageId='gtk-sandbox-owned', displayName='Owned GTK sandbox',
                        version='1.0.0', permissionModel='sandboxed',
                        engines={'host':'python','dunlin':'desktop@1'}, entry='main.py',
                        capabilities=[], requires=[], dependencies=[])
        (package/'dunlin.json').write_text(json.dumps(manifest))
        (package/'main.py').write_text(
            "import os\nfrom pathlib import Path\ndef activate(api,cfg):\n"
            " Path(os.environ['HOME']).joinpath('gtk-activated').write_text('owned activation')\n")
        row, = ext('extensions.import', path=str(package))
        assert not row['enabled']
    finally:
        sdk.dc_close(store)

    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(root/'config'),
               XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
               GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    marker = Path(selected['directory'])/'PythonSandbox'/row['runtimeID']/'gtk-activated'
    report = Path(sys.argv[4]).resolve()
    with report.open('wb') as log:
        process = subprocess.Popen([str(app),'--data-dir',str(data)], env=env, stdout=log, stderr=log)
        controls = GtkCatalogControls(process)
        try:
            controls.click('设置…')
            controls.click('插件')
            controls.find('1.0.0 · 已停用 · 系统沙箱')
            controls.click('启用')
            dialog = "在系统沙箱中启用插件？"
            controls.find("插件在独立的系统沙箱中读取自身安装包，并写入专用数据目录。系统限制它读取其他文件、联网或启动子进程。", dialog=dialog)
            controls.click("取消", dialog=dialog)
            controls.find('1.0.0 · 已停用 · 系统沙箱')
            assert not marker.exists()
            controls.click('启用')
            controls.click("启用", dialog=dialog)
            controls.find('1.0.0 · 已启用 · 系统沙箱')
            assert marker.read_text() == 'owned activation'
        except Exception:
            print(subprocess.check_output(['xwininfo','-root','-tree'],text=True),flush=True)
            raise
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=10)
print('PASS real GTK sandbox-labelled row and owned modal cancel/approval; package activates only after approval')
