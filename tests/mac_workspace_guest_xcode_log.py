from pathlib import Path
import hashlib
import os
import subprocess
import sys

mapper, root = map(Path, sys.argv[1:])
package = root / 'package with space'
source = package / 'Sources' / 'App' / 'main.swift'
source.parent.mkdir(parents=True)
source.write_text('print("Product output marker")\n')
(package / '.swiftpm' / 'xcode').mkdir(parents=True)
(package / 'Package.swift').write_text(
    '// swift-tools-version: 5.9\nimport PackageDescription\n'
    'let package = Package(name: "App", targets: [.executableTarget(name: "App")])\n')
paths = [package, *package.rglob('*')]
for path in paths:
    path.chmod(0o555 if path.is_dir() else 0o444)


def snapshot():
    return {str(path): (path.stat().st_mode, path.stat().st_mtime_ns,
                        hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None)
            for path in [package, *package.rglob('*')]}


before = snapshot()


def xcode(case, mode, options, product='-', occupied=None):
    work = root / case
    work.mkdir()
    (work / 'artifacts').mkdir()
    log = work / '.dunlin-xcode-build.log'
    if occupied == 'file':
        log.write_text('untouched')
    elif occupied == 'symlink':
        log.symlink_to(root / 'forbidden')
    result = subprocess.run([mapper, '--exec-log', package, mode, product, '/usr/bin/xcodebuild',
                             *options], cwd=work, capture_output=True, text=True, timeout=100)
    (root / (case + '.stdout')).write_text(result.stdout)
    (root / (case + '.stderr')).write_text(result.stderr)
    print(case, result.returncode, log.is_file(), flush=True)
    assert snapshot() == before
    return result, log


try:
    result, log = xcode('query-stdout', 'stdout', ['-scheme', 'App', '-showdestinations'])
    assert result.returncode == 0 and result.stdout == '', (result.stdout, result.stderr)
    assert 'platform:macOS' in log.read_text() and log.stat().st_mode & 0o777 == 0o600

    bad = ['-scheme', 'Missing Scheme', '-quiet', 'build']
    result, log = xcode('failure-stdout', 'stdout', bad)
    assert result.returncode != 0 and 'Missing Scheme' in result.stderr
    assert 'Missing Scheme' not in log.read_text()
    result, log = xcode('failure-merged', 'both', bad)
    assert result.returncode != 0 and result.stdout == result.stderr == ''
    assert 'Missing Scheme' in log.read_text()

    result, log = xcode('product', 'both', ['-scheme', 'App', 'build'],
                        './.dunlin-xcode/DerivedData/Build/Products/Debug/App')
    assert result.returncode == 0 and result.stdout == 'Product output marker\n', result.stderr
    assert 'BUILD SUCCEEDED' in log.read_text() and 'Product output marker' not in log.read_text()

    for occupied in ('file', 'symlink'):
        result, log = xcode('occupied-' + occupied, 'both', ['-scheme', 'App', '-showdestinations'],
                            occupied=occupied)
        assert result.returncode != 0 and result.stdout == ''
        if occupied == 'file':
            assert log.read_text() == 'untouched'
        else:
            assert log.is_symlink() and not (root / 'forbidden').exists()
finally:
    for path in paths:
        path.chmod(0o700 if path.is_dir() else 0o600)
print('PASS: real Xcode private log mapping, exclusive creation, failure and product output')
