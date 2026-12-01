"""Native Xcode Swift Package acceptance through the POSIX shell and exec tools."""
import argparse
import contextlib
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shlex
import socket
import subprocess
import tempfile
import time


ptr = C.c_void_p
Call = C.CFUNCTYPE(C.c_int, ptr, C.c_char_p, ptr, ptr, C.c_size_t,
                   C.c_uint, C.POINTER(ptr))


class Service(C.Structure):
    _fields_ = [('ctx', ptr), ('schema', ptr), ('check', ptr), ('call', Call)]


class Hooks(C.Structure):
    _fields_ = [(name, ptr) for name in ('user', 'cancelled', 'approve', 'event', 'now_ms')]


def configure(lib):
    for name, args, ret in [
        ('ah_linux_tools', [C.POINTER(Service), C.c_char_p], C.c_int),
        ('ah_linux_tools_close', [C.POINTER(Service)], None),
        ('ah_linux_tool_enable', [C.POINTER(Service), C.c_char_p, C.c_int], C.c_int),
        ('json_tokener_parse', [C.c_char_p], ptr), ('json_object_put', [ptr], C.c_int),
    ]:
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, ret


@contextlib.contextmanager
def session(lib, root):
    service = Service()
    assert lib.ah_linux_tools(C.byref(service), os.fsencode(root)) == 0, root
    try:
        for name in (b'shell', b'exec'):
            assert lib.ah_linux_tool_enable(C.byref(service), name, 1) == 0
        yield service
    finally:
        lib.ah_linux_tools_close(C.byref(service))


def run_tool(lib, service, tool, args, timeout=90000, cancel=None):
    body = lib.json_tokener_parse(json.dumps(args).encode())
    assert body
    output = ptr()
    cancelled = C.CFUNCTYPE(C.c_int, ptr)(cancel) if cancel else None
    hooks = Hooks(now_ms=C.cast(lib.ah_linux_now_ms, ptr), cancelled=C.cast(cancelled, ptr))
    try:
        status = service.call(service.ctx, tool.encode(), body, C.byref(hooks),
                              512 * 1024, timeout, C.byref(output))
        return status, C.string_at(output).decode() if output else ''
    finally:
        C.CDLL(None).free(output)
        lib.json_object_put(body)


def identify(path):
    info = path.stat()
    return str(path.resolve(strict=True)), info.st_dev, info.st_ino, hashlib.sha256(path.read_bytes()).hexdigest()


CASES = ('native-control', 'shell', 'exec', 'compound', 'explicit', 'source-output',
         'peer-output', 'symlink-output', 'default-output', 'rebuild', 'source-log', 'peer-log',
         'symlink-log', 'existing-output', 'existing-log', 'no-scheme', 'native-mixed',
         'multi-link', 'timeout', 'cancel', 'host-destination', 'show-destinations')


def make_package(work, peer, port, slow):
    source = work / 'Sources/App'
    source.mkdir(parents=True)
    own = source / 'main.swift'
    own.write_text('#if MANIFEST_RAN\nprint(42)\n#else\n#error("manifest did not run")\n#endif\n')
    # Require the manifest itself to observe OS denial. A failed probe or an
    # unreachable listener must not be mistaken for enforced network policy.
    manifest = (
        '// swift-tools-version: 5.9\nimport PackageDescription\nimport Foundation\nimport Darwin\n'
        + ('sleep(3)\n' if slow else '')
        + ''.join('try? "modified".write(toFile: ' + json.dumps(str(path)) +
                  ', atomically: false, encoding: .utf8)\n' for path in (peer, own))
        + 'var address = sockaddr_in()\n'
          'address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)\n'
          'address.sin_family = sa_family_t(AF_INET)\n'
          'address.sin_addr.s_addr = inet_addr("127.0.0.1")\n'
        + f'address.sin_port = UInt16({port}).bigEndian\n'
        + 'let client = socket(AF_INET, SOCK_STREAM, 0)\n'
          'let rc = client < 0 ? -1 : withUnsafePointer(to: &address) { p in\n'
          '  p.withMemoryRebound(to: sockaddr.self, capacity: 1) { a in\n'
          '    connect(client, a, socklen_t(MemoryLayout<sockaddr_in>.size)) } }\n'
          'let reason = errno\nif client >= 0 { close(client) }\n'
          'guard rc == -1 && (reason == EPERM || reason == EACCES) else {\n'
          '  fatalError("manifest network policy missing") }\n'
          'let package = Package(name: "App", targets: [\n'
          '  .executableTarget(name: "App", swiftSettings: [.define("MANIFEST_RAN")])])\n')
    (work / 'Package.swift').write_text(manifest)
    return own


def exercise(lib, root, mode):
    work = root / mode
    peer_dir = work / 'peer'
    peer_dir.mkdir(parents=True)
    peer = peer_dir / 'sentinel.txt'
    peer.write_text('another registered workspace\n')
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(8)
        with socket.create_connection(listener.getsockname(), timeout=1):
            conn, _ = listener.accept()
            conn.close()
        listener.settimeout(0.01)
        owned = make_package(work, peer, listener.getsockname()[1], mode in ('timeout', 'cancel'))
        expected = (identify(owned), identify(peer))
        with session(lib, peer_dir), session(lib, work) as service:
            output_dir = 'derived'
            if mode == 'source-output':
                output_dir = 'Sources'
            elif mode == 'peer-output':
                output_dir = 'peer/derived'
            elif mode == 'existing-output':
                (work / 'derived').mkdir()
                (work / 'derived' / 'owned-source').write_text('keep unchanged')
            elif mode == 'existing-log':
                (work / 'build.log').write_text('user log; keep unchanged')
            elif mode == 'symlink-output':
                (work / 'derived').symlink_to(peer_dir, target_is_directory=True)
            argv = ['-quiet', '-scheme', 'App']
            if mode not in ('host-destination', 'show-destinations'):
                argv += ['-destination', 'platform=macOS']
            if mode == 'default-output':
                output_dir = '.dunlin-xcode/DerivedData'
            else:
                argv += ['-derivedDataPath', output_dir]
            if mode == 'show-destinations':
                argv.append('-showdestinations')
            argv.append('build')
            if mode == 'explicit':
                argv.insert(0, '-IDEPackageSupportDisableManifestSandbox=YES')
            if mode == 'no-scheme':
                argv = ['build']
            if mode == 'native-mixed':
                (work / 'Other.xcodeproj').mkdir()
                argv += ['-project', 'Other.xcodeproj']
            product = work / output_dir / 'Build/Products/Debug/App'
            before = {str(p.relative_to(work)) for p in (work / 'Sources').rglob('*')}
            if mode == 'native-control':
                r = subprocess.run(['/usr/bin/xcodebuild', *argv], cwd=work, text=True,
                                   capture_output=True, timeout=90)
                status, output = r.returncode, r.stdout + r.stderr
            elif mode in ('shell', 'compound', 'source-log', 'peer-log', 'symlink-log', 'existing-log', 'show-destinations'):
                command = shlex.join(['xcodebuild', *argv])
                if mode == 'compound':
                    command += ' > build.log 2>&1 && derived/Build/Products/Debug/App'
                elif mode == 'source-log':
                    command += ' > Sources/App/main.swift 2>&1'
                elif mode == 'peer-log':
                    command += ' > peer/sentinel.txt 2>&1'
                elif mode in ('symlink-log', 'existing-log'):
                    if mode == 'symlink-log':
                        (work / 'build.log').symlink_to(peer)
                    command += ' > build.log 2>&1'
                status, output = run_tool(lib, service, 'shell', {'command': command})
            else:
                start = time.monotonic()
                status, output = run_tool(lib, service, 'exec', {'executable': '/usr/bin/xcodebuild', 'argv': argv},
                                          timeout=250 if mode == 'timeout' else 90000,
                                          cancel=(lambda _: time.monotonic()-start > .25) if mode == 'cancel' else None)
            state = (identify(owned), identify(peer))
            try:
                conn, _ = listener.accept()
            except socket.timeout:
                pass
            else:
                conn.close()
                raise AssertionError(f'{mode}: manifest connected to fixture listener')
            assert state == expected, (mode, 'source or peer changed', expected, state)
            if mode in ('no-scheme', 'native-mixed'):
                assert status == (8 if mode == 'no-scheme' else 3), (mode, status, output)
                if mode == 'no-scheme':
                    assert '-scheme' in output, output
                assert not any((work / p).exists() for p in ('derived', '.dunlin-xcode', '.swiftpm'))
            elif mode == 'show-destinations':
                assert status == 0 and 'platform:macOS' in output.replace(' ', ''), (mode, status, output)
            elif mode in ('timeout', 'cancel'):
                assert status == 5 and mode in output and not product.exists(), (mode, status, output)
            elif mode in ('source-output', 'peer-output', 'symlink-output', 'source-log', 'peer-log', 'symlink-log', 'existing-output', 'existing-log'):
                assert status != 0 and not product.exists(), (mode, status, output)
                assert set(peer_dir.iterdir()) == {peer}, (mode, list(peer_dir.iterdir()))
                after = {str(p.relative_to(work)) for p in (work / 'Sources').rglob('*')}
                assert before == after, (mode, 'source entries changed', sorted(before ^ after)[:12])
                if mode == 'existing-log':
                    assert (work / 'build.log').read_text() == 'user log; keep unchanged'
                if mode == 'existing-output':
                    assert list((work / 'derived').iterdir()) == [work / 'derived' / 'owned-source']
                    assert (work / 'derived' / 'owned-source').read_text() == 'keep unchanged'
            else:
                if status or not product.is_file():
                    failure = output
                    if (work / 'build.log').is_file():
                        failure += (work / 'build.log').read_text()[-2000:]
                    raise AssertionError(f'{mode}: build status={status}\n{failure[-2400:]}')
                if mode == 'multi-link':
                    # Two hard links to an ordinary, entirely fixture-owned output.
                    marker = work / output_dir / 'owned-output'
                    marker.write_text('existing user data')
                    alias = marker.with_name('owned-output-alias')
                    os.link(marker, alias)
                    originals = (identify(marker), identify(alias))
                    arguments = {'executable': '/usr/bin/xcodebuild', 'argv': argv}
                    retry, detail = run_tool(lib, service, 'exec', arguments)
                    assert retry == 3 and (identify(marker), identify(alias)) == originals, (mode, retry, detail)
                    print(f'PASS multi-link; reused output refused; originals={originals}', flush=True)
                    return
                if mode == 'rebuild':
                    owned.write_text(owned.read_text().replace('print(42)', 'print(43)'))
                    next_status, next_output = run_tool(lib, service, 'exec',
                        {'executable': '/usr/bin/xcodebuild', 'argv': argv})
                    assert next_status == 0, (mode, next_status, next_output[-1600:])
                if mode == 'compound':
                    assert (work / 'build.log').is_file() and output.strip() == 'exit_code=0\n42', (mode, output)
                status, output = run_tool(lib, service, 'exec', {'executable': str(product), 'argv': []})
                assert status == 0 and output.strip() == ('43' if mode == 'rebuild' else '42'), (mode, status, output)
            print(f'PASS {mode}; status={status}; output={output.strip()[-240:]!r}; '
                  f'source,peer identities={state}; listener received no connection', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library', type=Path)
    parser.add_argument('--work-parent', required=True, type=Path,
                        help='Existing fixture parent outside the Darwin temporary-path exceptions')
    parser.add_argument('--case', action='append', choices=CASES)
    opts = parser.parse_args()
    library = C.CDLL(str(opts.library.resolve()))
    configure(library)
    failed = []
    with tempfile.TemporaryDirectory(dir=opts.work_parent.resolve()) as directory:
        root = Path(directory)
        # New HOME confines user defaults and caches to this fixture.
        home = root / 'home'
        home.mkdir()
        os.environ['HOME'] = str(home)
        os.environ['CFFIXED_USER_HOME'] = str(home)
        for mode in opts.case or CASES:
            try:
                exercise(library, root, mode)
            except (AssertionError, subprocess.TimeoutExpired) as error:
                failed.append(mode)
                print(f'FAIL {error}', flush=True)
    if failed:
        raise SystemExit('Failed: ' + ', '.join(failed))
