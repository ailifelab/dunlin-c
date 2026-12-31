"""Run with python3 -B. No package manager, external cache or network."""
import hashlib
import io
from pathlib import Path, PurePosixPath
import runpy
import tarfile
import tempfile
from unittest.mock import patch

stage = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/stage-dsh-offline.py'))

notices = {'licenses/node/LICENSE', 'licenses/gcc/COPYING3', 'licenses/gcc/COPYING.RUNTIME'}
runtime = stage['lock']['runtime']
assert notices <= runtime['linux-arm64'].keys()
assert notices.isdisjoint(runtime['darwin-arm64'])

with tempfile.TemporaryDirectory() as directory:
    cache = Path(directory)
    # Exercise the real admission path with just one locked input at a time.
    # A refusal must happen before any compiler or package manager runs.
    for name in sorted(notices):
        digest = runtime['linux-arm64'][name]
        runtime['fixture'] = {name: digest}
        dest = cache / 'bad-runtime'
        for missing in (True, False):
            if not missing:
                (cache / digest).write_bytes(b'wrong notice')
            try:
                stage['stage'](cache, dest, cache / 'unused', 'fixture')
            except FileNotFoundError as error:
                assert missing and Path(error.filename) == cache / digest
            except ValueError as error:
                assert not missing and str(error) == 'runtime mismatch ' + name
            else:
                raise AssertionError('unverified runtime notice was consumed')
            assert not (dest / name).exists()
    del runtime['fixture']
    print('PASS Linux-only Node/GCC notices, missing and substituted files rejected')

    data = bytes(range(256)) * 1536
    pin = hashlib.sha256(data).hexdigest()
    (cache / pin).write_bytes(data)
    with stage['verified'](cache, pin, 'digest mismatch') as source:
        # A cache replacement after verification must not change input bytes.
        (cache / pin).write_bytes(b'changed')
        assert source.read() == data
    try:
        stage['unpack'](cache, pin, cache / 'bad')
    except ValueError as error:
        assert str(error) == 'digest mismatch ' + pin
    else:
        raise AssertionError('unverified archive was consumed')
    assert not (cache / 'bad').exists()

    archive = cache / 'fixture.tgz'
    with tarfile.open(archive, 'w:gz') as output:
        for name in ['LICENSE', 'src/a/b', 'src/a2/b', 'src/other']:
            entry = tarfile.TarInfo('package/' + name)
            entry.size = len(name)
            output.addfile(entry, io.BytesIO(name.encode()))
    pin = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.rename(cache / pin)
    dest = cache / 'out'
    stage['unpack'](cache, pin, dest, [PurePosixPath('LICENSE'), PurePosixPath('src/a')])
    assert {p.relative_to(dest).as_posix(): p.read_text() for p in dest.rglob('*') if p.is_file()} == {
        'LICENSE': 'LICENSE', 'src/a/b': 'src/a/b'}
print('PASS offline staging immutable bytes, digest rejection and exact subtree selection')

# Both pnpm entry points use the POSIX clone path on Linux. Keep Darwin's
# complete distribution, other packages in the same scope, and names that
# merely start with one of the excluded package names.
with tempfile.TemporaryDirectory() as directory:
    cache = Path(directory)
    base = 'dist/node_modules/@reflink/'
    foreign = {base + 'reflink/index.js', base + 'reflink/binding.js'}
    foreign.update({'dist/node-gyp-bin/node-gyp.cmd', 'dist/node_modules/node-gyp/gyp/gyp.bat',
                    'dist/vendor/fastlist-0.3.0-x86.exe', 'dist/vendor/fastlist-0.3.0-x64.exe'})
    for suffix in ('darwin-arm64', 'darwin-x64', 'win32-arm64-msvc', 'win32-x64-msvc'):
        prefix = base + 'reflink-' + suffix + '/'
        foreign.update({prefix + 'package.json', prefix + 'nested/binding.node'})
    common = {'LICENSE', 'bin/pnpm.mjs', 'dist/worker.js', 'dist/vendor/keep',
              'dist/node-gyp-bin/node-gyp', 'dist/node_modules/node-gyp/gyp/gyp_main.py',
              base + 'reflink-linux-arm64-gnu/binding.node', base + 'reflink-darwin-arm64-extra/index.js'}
    archive = cache / 'packages.tgz'
    with tarfile.open(archive, 'w:gz') as tar:
        for name in sorted(foreign | common):
            item = tarfile.TarInfo('package/' + name)
            item.size = len(name)
            tar.addfile(item, io.BytesIO(name.encode()))
    pin = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.rename(cache / pin)
    missing = '0' * 64
    with patch.dict(stage['lock'], pnpm=pin, typescript=pin, source=missing,
                    runtime={'linux-arm64': {}, 'darwin-arm64': {}}):
        for target in ('darwin-arm64', 'linux-arm64'):
            dest = cache / target
            try:
                stage['stage'](cache, dest, dest / 'work', target)
            except FileNotFoundError as error:
                assert Path(error.filename) == cache / missing
            else:
                raise AssertionError('missing official source must stop staging')
            for folder, expected in ((dest / 'work/typescript', common | foreign),
                                     (dest / 'pnpm', common if target == 'linux-arm64' else common | foreign)):
                observed = {p.relative_to(folder).as_posix(): p.read_text()
                            for p in folder.rglob('*') if p.is_file()}
                assert observed == {name: name for name in expected}, target
print('PASS Linux pnpm omits only foreign entries, Darwin and compiler unchanged')

with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'sample.node'
    header = bytearray.fromhex('7f454c460201010000000000000000000300b700')
    binary.write_bytes(header)
    stage['check_linux_elf'](binary)
    for offset, byte in ((0, 0x4d), (4, 1), (5, 2), (16, 2), (18, 62), (19, 1)):
        bad = header.copy()
        bad[offset] = byte
        binary.write_bytes(bad)
        try:
            stage['check_linux_elf'](binary)
        except ValueError as error:
            assert 'AArch64' in str(error)
        else:
            raise AssertionError('unexpected ELF header admitted')
print('PASS native module ELF magic, class, endianness, object type and machine')
