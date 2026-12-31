"""Native OS sandbox probe through the existing real Python worker port."""
import ctypes as C
import fcntl
import json
import os
from pathlib import Path
import socket
import sys
import tempfile

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
if not hasattr(sdk, 'dc_worker_open_sandboxed_python'):
    print('FAIL explicit OS sandbox worker launch unavailable in previous SDK')
    sys.exit(1)
P, S = C.c_void_p, C.c_char_p
Native = C.CFUNCTYPE(P, P, S, P)
class Grant(C.Structure):
    _fields_ = [('bytes', P), ('size', C.c_size_t), ('ttl_ms', C.c_uint64)]

for name, args, result in (
    ('dc_worker_open_sandboxed_python', [S, S, S, S, P, C.POINTER(P)], P),
    ('dc_worker_open', [S, P, C.POINTER(P)], P),
    ('dc_worker_call', [P, S, S, P], P), ('dc_worker_capabilities', [P], P),
    ('dc_worker_call_with_resources', [P, S, S, P, Native, P, S, C.POINTER(Grant), C.c_size_t], P),
    ('dc_worker_close', [P], None), ('dc_worker_alive', [P], C.c_int), ('dc_free', [P], None),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def diagnostic(raw):
    if not raw.value:
        return None
    try:
        return C.string_at(raw).decode()
    finally:
        sdk.dc_free(raw)


def request(worker, method, **params):
    return take(sdk.dc_worker_call(worker, method.encode(), json.dumps(params).encode(), None))


def good(worker, method, **params):
    value = request(worker, method, **params)
    assert value['ok'], value
    return value['data']


package_code = '''
import os
from pathlib import Path
import socket


def denied(check):
    try:
        check()
    except PermissionError:
        return True
    return False


def fork():
    child = os.fork()
    if child == 0:
        os._exit(0)
    os.waitpid(child, 0)


def spawn():
    child = os.posix_spawn('/usr/bin/true', ['true'], os.environ)
    os.waitpid(child, 0)


def activate(api, cfg):
    root = Path(__file__).parent
    home = Path(os.environ['HOME'])
    outside = Path(cfg['outside'])
    secret = outside / 'owned.txt'

    def outside_read(_):
        return secret.read_text()

    def probe(args):
        def connect():
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
                sock.settimeout(1)
                sock.connect(('127.0.0.1', args['port']))
        def network_bind():
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
                sock.bind(('127.0.0.1', 0))
        output = home / 'proof.txt'
        output.write_text('private')
        return {
            'packageRead': (root/'inside.txt').read_text() == 'approved bytes',
            'privateWrite': output.read_text() == 'private',
            'outsideRead': denied(secret.read_text),
            'outsideWrite': denied(lambda: secret.write_text('changed')),
            'symlinkRead': denied((root/'link-out').read_text),
            'packageWrite': denied(lambda: (root/'inside.txt').write_text('changed')),
            'exec': denied(spawn), 'fork': denied(fork),
            'tcp': denied(connect), 'udp': denied(network_bind),
            'inheritedFd': fd_closed(args['inheritedFd'])
        }
    api.register_command('probe', probe)
    api.register_command('outsideRead', outside_read)
    def resources(_):
        handle, size = api.resources()[0]
        chunk = api.read_resource(handle, 0, size)
        api.release_resource(handle)
        return chunk.hex()
    api.register_command('resources', resources)


def fd_closed(fd):
    import errno
    try:
        os.read(fd, 1)
    except OSError as error:
        return error.errno == errno.EBADF
    return False
'''

with tempfile.TemporaryDirectory(prefix='dunlin-macos-worker-sandbox-') as directory, \
     socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
    root = Path(directory).resolve()
    # Seatbelt literal escaping is checked with quote, backslash and Unicode.
    package = root / 'owned-package-"测试'
    home = root / 'private-home-\\fixture'
    outside = root / 'outside'
    for path in (package, home, outside):
        path.mkdir(mode=0o700)
    owned = outside / 'owned.txt'
    owned.write_text('outside canary')
    (package / 'main.py').write_text(package_code)
    (package / 'inside.txt').write_text('approved bytes')
    (package / 'link-out').symlink_to(owned)
    (outside / 'main.py').write_text('raise AssertionError("unexpected activation")')
    base = Path(sys.argv[2]).resolve() / 'hosts/python/worker.py'
    listener.bind(('127.0.0.1',0))
    listener.listen()

    def start(exe=sys.executable, bootstrap=base, selected=package, private=home):
        error = P()
        worker = sdk.dc_worker_open_sandboxed_python(os.fsencode(exe), os.fsencode(bootstrap),
                    os.fsencode(selected), os.fsencode(private), None, C.byref(error))
        return worker, diagnostic(error)

    with owned.open('rb') as file:
        outside_fd = fcntl.fcntl(file.fileno(), fcntl.F_DUPFD, 60)
        os.set_inheritable(outside_fd, True)
        try:
            worker, error = start()
        finally:
            os.close(outside_fd)
    # worker_sandbox.h provides only an optional native Linux adapter.
    # Darwin's separate VM contract is exercised by desktop_extension_sandbox.
    # --available always requires a successful launch, even on other platforms.
    assert sys.argv[3:] in ([], ['--available']), sys.argv[3:]
    available = '--available' in sys.argv[3:]
    if not available:
        assert not worker and error == 'worker_os_sandbox_unavailable', (worker, error)
        assert not any(home.iterdir()) and owned.read_text() == 'outside canary'
        print('PASS current platform has no OS sandbox adapter and refuses explicit grade')
        sys.exit(0)
    assert worker and not error, error
    try:
        hello = take(sdk.dc_worker_capabilities(worker))
        assert hello['runtime']['permissionModel'] == 'sandboxed', hello
        assert good(worker, 'system.info')['permissionModel'] == 'sandboxed'
        blocked = request(worker, 'plugins.activate', id='other', root=str(outside), entry='main.py')
        assert not blocked['ok'], blocked
        role = dict(id='demo', root=str(package), entry='main.py', config={'outside': str(outside)})
        good(worker, 'plugins.activate', **role)
        value = good(worker, 'plugins.command', plugin='demo', command='demo:probe',
                     arguments={'port': listener.getsockname()[1], 'inheritedFd': outside_fd})
        assert all(value.values()), value
        content = b'owned bytes\x00\xff'
        buffer = C.create_string_buffer(content)
        grant = Grant(C.addressof(buffer), len(content), 2000)
        call = json.dumps(dict(plugin='demo', command='demo:resources', arguments={})).encode()
        result = take(sdk.dc_worker_call_with_resources(worker, b'plugins.command', call, None,
                      Native(), None, b'demo', C.byref(grant), 1))
        assert result['ok'] and result['data'] == content.hex(), result
        assert owned.read_text() == 'outside canary'
        assert (package/'inside.txt').read_text() == 'approved bytes'
        listener.setblocking(False)
        try:
            client, _ = listener.accept()
        except BlockingIOError:
            pass
        else:
            client.close()
            raise AssertionError('network canary accepted connection')
        assert sdk.dc_worker_alive(worker)
        good(worker, 'plugins.deactivate', id='demo')
    finally:
        sdk.dc_worker_close(worker)

    rejected, reason = start(selected=root, private=home)
    assert not rejected and reason == 'invalid_worker_sandbox_roots', reason
    rejected, reason = start(selected=package/'missing')
    assert not rejected and reason == 'invalid_worker_sandbox_roots', reason

    inert = root / 'wrong-bootstrap.py'
    inert.write_text("import json,os\nprint(json.dumps(dict(protocol='dunlin.worker',major=1,"
                     "nonce=os.environ['DUNLIN_WORKER_NONCE'],methods=[],"
                     "runtime=dict(permissionModel='trusted-full-host'))),flush=True)\n")
    rejected, reason = start(bootstrap=inert)
    assert not rejected and reason == 'worker_os_sandbox_unavailable', reason

    failure = P()
    trusted = sdk.dc_worker_open(json.dumps(dict(executable=os.path.realpath(sys.executable),
        args=['-I','-B',str(base)],home=str(home))).encode(), None, C.byref(failure))
    assert trusted, diagnostic(failure)
    try:
        assert good(trusted, 'system.info')['permissionModel'] == 'trusted-full-host'
        good(trusted, 'plugins.activate', **role)
        assert good(trusted, 'plugins.command', plugin='demo', command='demo:outsideRead',
                    arguments={}) == 'outside canary'
    finally:
        sdk.dc_worker_close(trusted)
print('PASS actual kernel policy denies outside and inherited FD reads, package writes, network, fork and exec; private data and IPC work')
