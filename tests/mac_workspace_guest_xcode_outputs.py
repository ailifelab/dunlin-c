"""Exercise the signed pinned helper on a prepared, blank Apple guest disk."""
import fcntl
import os
from pathlib import Path
import signal
import subprocess
import sys
import time


def main():
    helper, template, fixture = (Path(p).resolve() for p in sys.argv[1:])
    fixture.mkdir(mode=0o700)
    workspace, journal, registry = (fixture / p for p in ('source', 'journal', 'registry'))
    for path in (workspace, journal, registry):
        path.mkdir(mode=0o700)
    manifest = workspace / 'Package.swift'
    manifest.write_text('// swift-tools-version: 5.9\n')
    shell = 'exec 3<"$1" 4<"$2" 5<"$3" 6<"$4" 7<"$5"; shift 5; exec "$@"'

    def command(case, operation, publish, *extra, product=None, log=None):
        job = fixture / case
        job.mkdir(mode=0o700)
        args = ['/bin/sh', '-c', shell, 'pinned-fixture', template, job, workspace, journal, registry,
                helper, '--run', template, job, '2', str(4 << 30), '800',
                '--workspace', workspace, '--xcode']
        if product is not None:
            args += ['--product', product]
        if log is not None:
            args += list(log)
        args += ['--operation', journal, operation]
        if publish is not None:
            args += ['--publish', publish]
        args += ['--pinned', '--', '/usr/bin/xcodebuild', '-scheme', 'App', *extra]
        return job, args

    def run(case, operation, target, *extra):
        job, args = command(case, operation, target, *extra)
        result = subprocess.run(args, capture_output=True, text=True, timeout=15)
        print(case, result.returncode, result.stderr.strip(), flush=True)
        assert result.returncode == 125 and not result.stdout
        return job, result.stderr

    def receipt(operation):
        return journal / ('start-' + operation)

    one = '1' * 64
    job, diagnostic = run('first', one, 'BuildSpace', '-derivedDataPath', './BuildSpace')
    output = workspace / 'BuildSpace'
    assert output.is_dir() and (job / 'baseline').is_dir()
    assert receipt(one).read_bytes()[-1:] == b'I' and 'guest session' in diagnostic
    keep = output / 'keep'
    keep.write_text('old output')
    two = '2' * 64
    job, diagnostic = run('reuse', two, 'BuildSpace', '-derivedDataPath', str(output))
    assert (job / 'baseline' / 'keep').read_text() == 'old output'
    assert keep.read_text() == 'old output' and receipt(two).read_bytes()[-1:] == b'I'
    assert 'guest session' in diagnostic

    job, diagnostic = run('default', '3' * 64, '.dunlin-xcode/DerivedData')
    assert (workspace / '.dunlin-xcode/DerivedData').is_dir()
    assert (job / 'baseline').is_dir() and 'guest session' in diagnostic
    job, diagnostic = run('replay', one, 'NoReplay', '-derivedDataPath', 'NoReplay')
    assert not (workspace / 'NoReplay').exists() and not (job / 'baseline').exists()
    assert 'publication baseline' in diagnostic

    def reject(case, operation, target):
        job, diagnostic = run(case, operation, target, '-derivedDataPath', target)
        assert 'publication baseline' in diagnostic
        assert not receipt(operation).exists() and not (job / 'baseline').exists()

    unowned = workspace / 'Unowned'
    unowned.mkdir()
    (unowned / 'keep').write_text('owned by user')
    reject('unowned', '4' * 64, 'Unowned')
    assert (unowned / 'keep').read_text() == 'owned by user'

    key = 'org.dunlin.xcode-output'
    forged = subprocess.check_output(['/usr/bin/xattr', '-px', key, output], text=True).strip()
    old_output = workspace / 'old-output'
    output.rename(old_output)
    output.mkdir()
    subprocess.run(['/usr/bin/xattr', '-wx', key, forged, output], check=True)
    reject('substitution', '5' * 64, 'BuildSpace')
    assert (old_output / 'keep').read_text() == 'old output'

    (workspace / 'Alias').symlink_to(unowned)
    reject('symlink', '6' * 64, 'Alias')
    assert (workspace / 'Alias').is_symlink() and (unowned / 'keep').exists()

    identity = old_output.stat()
    record = registry / f'r-{identity.st_dev:x}-{identity.st_ino:x}'
    with record.open('w+') as active:
        record.chmod(0o600)
        active.write(str(old_output))
        active.flush()
        fcntl.flock(active, fcntl.LOCK_SH)
        reject('active-peer', '7' * 64, 'old-output')
    record.unlink()

    job, diagnostic = run('query', '8' * 64, None, '-showdestinations', '-derivedDataPath', 'QueryOutput')
    assert 'guest session' in diagnostic and not (workspace / 'QueryOutput').exists()
    assert not (job / 'baseline').exists()

    job, args = command('product-outside', 'b' * 64, 'NoProductOutput',
                        '-derivedDataPath', 'NoProductOutput', product='./Other/Build/Products/Debug/App')
    result = subprocess.run(args, capture_output=True, text=True, timeout=15)
    print('product-outside', result.returncode, result.stderr.strip(), flush=True)
    assert result.returncode == 64 and 'Invalid approved Xcode' in result.stderr
    assert not (workspace / 'NoProductOutput').exists() and not receipt('b' * 64).exists()
    assert not (job / 'baseline').exists()

    log_cases = (
        ('redirect-stdout', 'c' * 64, '--log-stdout', './query.log', 125, 'guest session'),
        ('redirect-merged', 'd' * 64, '--log-both', 'merged.log', 125, 'guest session'),
        ('redirect-traversal', 'e' * 64, '--log-both', '../outside.log', 64, 'Invalid approved'),
        ('redirect-unowned', 'f' * 64, '--log-both', 'user.log', 125, 'approved Xcode log destination'),
    )
    (workspace / 'user.log').write_text('user bytes')
    for case, operation, mode, name, code, diagnostic in log_cases:
        job, args = command(case, operation, None, '-showdestinations', log=(mode, name))
        result = subprocess.run(args, capture_output=True, text=True, timeout=15)
        print(case, result.returncode, result.stderr.strip(), flush=True)
        assert result.returncode == code and diagnostic in result.stderr and not result.stdout
        request = job / 'input' / 'command'
        if case in ('redirect-stdout', 'redirect-merged'):
            record = request.read_bytes()[20:].split(b'\0')
            assert record[3:6] == [b'dunlin-xcode', b'/Volumes/DunlinWorkspace',
                                   b'--dunlin-' + mode[2:].encode()]
            assert name.encode() not in record and receipt(operation).read_bytes()[-1:] == b'I'
        else:
            assert not request.exists() and not receipt(operation).exists()
    assert (workspace / 'user.log').read_text() == 'user bytes'
    assert not any((workspace / name).exists() for name in ('query.log', 'merged.log', '../outside.log'))
    assert not (journal / 'xcode-logs').exists()

    descriptor = os.open(workspace, os.O_DIRECTORY)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX)
        job, args = command('cancelled', '9' * 64, 'NoCancelOutput', '-derivedDataPath', 'NoCancelOutput')
        with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as child:
            deadline = time.monotonic() + 3
            while not (job / 'guest').exists() and child.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            assert (job / 'guest').exists() and child.poll() is None
            child.send_signal(signal.SIGTERM)
            _, diagnostic = child.communicate(timeout=5)
            assert child.returncode == 125 and 'Operation canceled' in diagnostic, diagnostic
    finally:
        os.close(descriptor)
    assert not (workspace / 'NoCancelOutput').exists() and not receipt('9' * 64).exists()
    assert manifest.read_text() == '// swift-tools-version: 5.9\n'
    manifest.rename(workspace / 'saved-manifest')
    reject('missing-manifest', 'a' * 64, 'NoPackageOutput')
    assert not (workspace / 'NoPackageOutput').exists()
    print('PASS: signed pinned Xcode output provisioning and reuse, rejection, replay and cancellation')


if __name__ == '__main__':
    main()
