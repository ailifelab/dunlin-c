"""Offline Worker VM check. Caller pins a verified read-only Copilot image."""
import ast
import ctypes as C
import hashlib
import json
from pathlib import Path
import shutil
import sys
import tempfile


def fixture(filename, name):
    tree = ast.parse(Path(__file__).with_name(filename).read_text())
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in node.targets):
            return ast.literal_eval(node.value)
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == 'write_text':
            if isinstance(node.func.value, ast.BinOp) and ast.literal_eval(node.func.value.right) == name:
                return ast.literal_eval(node.args[0])
    raise ValueError(name)


def run(lib, contents, digest, role, root):
    P, S, I = C.c_void_p, C.c_char_p, C.c_int
    for name, args, result in [
        ('dunlin_json_parse', [S, C.c_size_t], P), ('json_object_put', [P], I),
        ('dc_worker_guest_append_package', [I, S, P, P], I),
        ('dunlin_guest_worker_open_helper_role', [S, S, S, I, I, I, P, C.POINTER(S), S], P),
        ('dc_worker_capabilities', [P], P), ('dc_worker_call', [P, S, S, P], P),
        ('dc_worker_close', [P], None), ('dc_free', [P], None),
    ]:
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, result

    def take(ptr):
        assert ptr
        try:
            return json.loads(C.string_at(ptr))
        finally:
            lib.dc_free(ptr)

    assert role in (0, 3) and len(digest) == 20
    package = root / 'package'
    package.mkdir(mode=0o700)
    entry = 'index.ts' if role else 'probe.py'
    if role:
        (package / entry).write_text(fixture('desktop_extension_clients.py', entry))
    else:
        (package / entry).write_text(fixture('desktop_extension_sandbox.py', 'plugin'))
        (package / 'allowed.txt').write_text('approved')
    files = [dict(path=p.name, size=p.stat().st_size, digest=hashlib.sha256(p.read_bytes()).hexdigest())
             for p in sorted(package.iterdir())]
    print('role', role, files)
    raw = json.dumps(files).encode()
    manifest = lib.dunlin_json_parse(raw, len(raw))
    image = root / 'image'
    resources = contents / 'Resources'
    shutil.copyfile(resources / 'worker-guest-base.gz', image)
    try:
        with image.open('r+b') as stream:
            assert lib.dc_worker_guest_append_package(stream.fileno(), bytes(package), manifest, None)
    finally:
        lib.json_object_put(manifest)
    image.chmod(0o400)
    error = S()
    worker = lib.dunlin_guest_worker_open_helper_role(bytes(contents / 'Helpers/dunlin-worker-guest-helper'),
        bytes(resources / 'worker-guest-kernel'), bytes(image), role, 20000 if role else 10000,
        60000, None, C.byref(error), digest)
    assert worker, error.value

    def call(method, **args):
        reply = take(lib.dc_worker_call(worker, method.encode(), json.dumps(args).encode(), None))
        assert reply['ok'], reply
        return reply['data']

    try:
        runtime = take(lib.dc_worker_capabilities(worker))['runtime']
        print(runtime)
        assert runtime['kind'] == ('node-dsh' if role else 'python')
        if role:
            assert runtime['node'] == '26.13.0'
        else:
            assert runtime['permissionModel'] == 'sandboxed' and runtime['resourceChannel'] == 1
        active = call('plugins.activate', id='fixture', root='/opt/dunlin/package', entry=entry, config={})
        assert active['state'] == 'active', active
        if not role:
            data = call('plugins.command', plugin='fixture', command='fixture:probe',
                        arguments=dict(path=str(package / entry), checkLimits=True, writeScratch=True))
            assert data['uid'] == 65534 and data['package'] == 'approved' and data['seen'] is None
            assert data['scratch'] == 'owned by left'
            assert data['limits'] == dict(packageWrite=True, socket=True, spawn=True), data
        assert call('plugins.deactivate', id='fixture')['state'] == 'inactive'
    finally:
        lib.dc_worker_close(worker)
    print('PASS offline guest role', role, 'activation and deactivation')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        run(C.CDLL(sys.argv[1]), Path(sys.argv[2]), bytes.fromhex(sys.argv[3]), int(sys.argv[4]), Path(tmp))
