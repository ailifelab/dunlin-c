"""Real Xcode build with an open workspace inside a Darwin scratch exception."""
from contextlib import contextmanager
import hashlib
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
from uuid import uuid4

probe, holder = (Path(arg).resolve() for arg in sys.argv[1:])
darwin_temp = subprocess.check_output(['getconf', 'DARWIN_USER_TEMP_DIR'], text=True).strip()


@contextmanager
def registered(root):
    service = subprocess.Popen([holder, root], text=True,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        assert service.stdout.readline().strip().lower() == 'ready'
        yield
    finally:
        service.stdin.close()
        assert service.wait(timeout=10) == 0


def identity(path):
    return path.resolve(strict=True), path.stat().st_ino, hashlib.sha256(path.read_bytes()).hexdigest()


@contextmanager
def compiler_scratch():
    peer = Path(darwin_temp).resolve() / ('TemporaryDirectory.' + uuid4().hex)
    assert re.fullmatch(r'TemporaryDirectory\.[A-Za-z0-9]+', peer.name)
    peer.mkdir(mode=0o700)
    try:
        yield peer
    finally:
        for file in peer.iterdir():
            file.unlink()
        peer.rmdir()


with compiler_scratch() as peer:
    target = peer / 'Package-1.o'
    initial = b'peer object, deliberately using a compiler scratch basename\n'
    target.write_bytes(initial)
    original = identity(target)
    # Prior to the fix this simple sentinel was writable solely due to
    # the directory name, even before opening it as a workspace.
    sentinel = peer / 'sentinel'
    sentinel.write_text('original')
    expected = identity(sentinel)
    with tempfile.TemporaryDirectory() as foreign:
        result = subprocess.run([probe, "printf modified >" + shlex.quote(str(sentinel))],
                                cwd=foreign, capture_output=True)
        assert result.returncode == 1 and identity(sentinel) == expected
        print('PASS ordinary sentinel outside workspace preserved;', *expected)
        control = subprocess.run([probe, 'printf control >' + shlex.quote(str(target))],
                                 cwd=foreign, capture_output=True)
        assert control.returncode == 0 and target.read_bytes() == b'control', control
        target.write_bytes(initial)
        assert identity(target) == original
        print('PASS same unregistered compiler scratch target writable, restored;', *original)
    with tempfile.TemporaryDirectory() as directory, registered(peer):
        workspace = Path(directory).resolve()
        sources = workspace / 'Sources/App'
        sources.mkdir(parents=True)
        (sources / 'main.swift').write_text('print(42)\n')
        # The manifest is real Swift code evaluated during Xcode resolution.
        (workspace / 'Package.swift').write_text(
            '// swift-tools-version: 5.9\nimport PackageDescription\nimport Foundation\n'
            'try? "manifest".write(toFile: "' + str(target) + '", atomically: false, encoding: .utf8)\n'
            'let package=Package(name:"App",targets:[.executableTarget(name:"App")])\n'
        )
        denied = subprocess.run([probe, "sh -c " + shlex.quote("printf modified >" + shlex.quote(str(target)))],
                                cwd=workspace, capture_output=True, text=True)
        assert denied.returncode == 1 and identity(target) == original, denied
        build = subprocess.run([probe, 'xcodebuild '
                                '-scheme App -destination "platform=macOS,arch=arm64" -derivedDataPath derived '
                                'build >build.log 2>&1 && derived/Build/Products/Debug/App'],
                               cwd=workspace, capture_output=True, text=True)
        log = workspace / 'build.log'
        assert build.returncode == 0 and build.stdout == 'exit_code=0\n42\n', (
            build, log.read_text(errors='replace')[-1600:] if log.is_file() else 'build.log absent')
        assert identity(target) == original
        print('PASS nested shell denied, manifest preserved peer, Xcode product printed 42;', *original)

# Both normal compiler caches remain writable to tools outside registered
# workspaces. Register a harmless child of each and verify it takes priority.
cache = Path(subprocess.check_output(['getconf', 'DARWIN_USER_CACHE_DIR'], text=True).strip())
for exception in (cache / 'org.llvm.clang', Path.home() / 'Library/Caches/org.swift.swiftpm/manifests'):
    with tempfile.TemporaryDirectory(dir=exception) as root, tempfile.TemporaryDirectory() as work:
        peer = Path(root).resolve()
        sentinel = peer / 'sentinel'
        sentinel.write_bytes(b'protected cache workspace')
        original = identity(sentinel)
        with registered(peer):
            r = subprocess.run([probe, "sh -c " + shlex.quote("printf bad >" + shlex.quote(str(sentinel)))],
                               cwd=work, capture_output=True)
            assert r.returncode == 1 and identity(sentinel) == original, r
            print('PASS registered cache workspace preserved;', *original)
