"""隔离宿主验证缺少指定 Node 时不可用，传入真实系统 Node 后能执行插件。"""
import ctypes as C
from pathlib import Path
import shutil
import sys
import tempfile
from desktop_compatibility_engine import SDK, Fixture, P, S, Hooks

sdk = SDK(sys.argv[1])
sdk.lib.dc_extensions_call.argtypes = [P, S, C.POINTER(Hooks)]
sdk.lib.dc_extensions_call.restype = P
node = Path(shutil.which('node')).resolve(strict=True)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve()
    state = root/'state'
    state.mkdir(mode=0o700)
    f = Fixture(sdk, root, state, Path(sys.argv[2]).resolve(), node)
    try:
        failure = f.bad('compat.enable', node=str(root/'missing'/'node'))
        assert not f.status()['healthy']
        print('PASS missing Node rejected', failure)
        info = f.good('compat.enable', node=str(node))
        assert info['healthy'] and info['node']==str(node), info
        f.initial = info
        f.install(root)
        f.call_plugin('system-node')
        print('PASS system Node', node, info['baseline'], 'plugin command')
    finally:
        f.close()
