#!/usr/bin/env python3
"""Build the optional rc.3 profile host and two separate offline bundles.

The input directory holds SHA-256 named files from the reviewed lock.
Run on the build host only. No package install, fetching or lifecycle scripts.
"""
from contextlib import contextmanager
import gzip
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile
import tempfile

repo = Path(__file__).resolve().parents[1]
lock = json.loads((repo / 'compat/dsh/offline-rc3.json').read_text())

# In the pinned pnpm, only Darwin and Windows load @reflink. Linux uses
# Node's POSIX copy API and does not use Windows launchers or fastlist.
linux_pnpm_omissions = frozenset(map(PurePosixPath, (
    'dist/node_modules/@reflink/reflink',
    'dist/node_modules/@reflink/reflink-darwin-arm64',
    'dist/node_modules/@reflink/reflink-darwin-x64',
    'dist/node_modules/@reflink/reflink-win32-arm64-msvc',
    'dist/node_modules/@reflink/reflink-win32-x64-msvc',
    'dist/node-gyp-bin/node-gyp.cmd',
    'dist/node_modules/node-gyp/gyp/gyp.bat',
    'dist/vendor/fastlist-0.3.0-x86.exe',
    'dist/vendor/fastlist-0.3.0-x64.exe',
)))


def check_linux_elf(path):
    """Check ELF identification, e_type and e_machine without running the file."""
    with path.open('rb') as stream:
        header = stream.read(20)
    # Node can be ET_EXEC or PIE. Native modules and shared libraries are ET_DYN.
    types = (2, 3) if path.name == 'node' else (3,)
    if (header[:7] != b'\x7fELF\x02\x01\x01' or header[18:20] != b'\xb7\x00'
            or int.from_bytes(header[16:18], 'little') not in types):
        raise ValueError('expected little-endian AArch64 ELF: ' + path.name)


def hashed_copy(path, output=None):
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(128 * 1024), b''):
            digest.update(block)
            if output is not None:
                output.write(block)
    return digest.hexdigest()


@contextmanager
def verified(cache, digest, error):
    # Consume exactly the private bytes we checked. Reopening a shared cache
    # after verification would allow a replacement between the two reads.
    with tempfile.SpooledTemporaryFile(max_size=256 * 1024) as copy:
        if hashed_copy(cache / digest, copy) != digest:
            raise ValueError(error)
        copy.seek(0)
        yield copy


def unpack(cache, digest, dest, selected=(), *, omit=frozenset()):
    selected = frozenset(selected)
    with verified(cache, digest, 'digest mismatch ' + digest) as raw, \
            tarfile.open(fileobj=raw, mode='r:gz') as archive:
        for member in archive:
            path = PurePosixPath(member.name)
            if path.is_absolute() or '..' in path.parts:
                raise ValueError('unsafe archive path')
            if member.isdir():
                continue
            relative = PurePosixPath(*path.parts[1:])
            if selected and relative not in selected and selected.isdisjoint(relative.parents):
                continue
            if not member.isfile() or not relative.parts or (not selected and path.parts[0] != 'package'):
                raise ValueError('unexpected archive member ' + member.name)
            if omit and (relative in omit or not omit.isdisjoint(relative.parents)):
                continue
            target = dest / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open('xb') as stream:
                shutil.copyfileobj(archive.extractfile(member), stream)


def pack(folder, output):
    files = {}
    with gzip.GzipFile(filename=str(output), mode='xb', mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode='w|') as archive:
            for path in sorted(folder.rglob('*')):
                if not path.is_file():
                    continue
                name = path.relative_to(folder).as_posix()
                data = path.read_bytes()
                files[name] = hashlib.sha256(data).hexdigest()
                info = tarfile.TarInfo('package/' + name)
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))
    return dict(sha256=hashed_copy(output), files=files)


def stage(cache, dest, tmp, target):
    for path, digest in lock['runtime'][target].items():
        runtime = dest / path
        runtime.parent.mkdir(parents=True, exist_ok=True)
        with verified(cache, digest, 'runtime mismatch ' + path) as data, runtime.open('xb') as out:
            shutil.copyfileobj(data, out)
        if path == 'bin/node':
            runtime.chmod(0o700)
    unpack(cache, lock['typescript'], tmp / 'typescript')
    unpack(cache, lock['pnpm'], dest / 'pnpm',
           omit=linux_pnpm_omissions if target == 'linux-arm64' else frozenset())
    paths = lock['host'] + list(lock['plugins'].values())
    selected = [PurePosixPath('LICENSE')]
    for path in paths:
        selected.extend(PurePosixPath(path, part) for part in ('src', 'locale', 'package.json'))
    unpack(cache, lock['source'], tmp / 'source', selected)
    for key, digest in lock['dependencies'].items():
        name, version = key.rsplit('@', 1)
        if target != 'linux-arm64' and name == 'node-addon-require-builtin-linux-arm64-gnu':
            continue
        directory = dest / 'node_modules' / name
        unpack(cache, digest, directory)
        meta = json.loads((directory / 'package.json').read_text())
        if (name, version) != (meta['name'], meta['version']):
            raise ValueError('wrong dependency ' + key)
    subprocess.run(['node', str(repo / 'scripts/compile-dsh-offline.cjs'), str(tmp), str(dest), target], check=True)
    for name in ('profile.mjs', 'worker.mjs'):
        shutil.copyfile(repo / 'hosts/dsh-offline' / name, dest / name)
    bundles = dest / 'bundles'
    bundles.mkdir()
    receipts = {}
    for key in lock['plugins']:
        folder = tmp / key
        meta = json.loads((folder / 'package.json').read_text())
        receipts[key] = dict(name=meta['name'], version=meta['version'],
                             **pack(folder, bundles / (key + '.tgz')))
    (dest / 'receipts.json').write_text(json.dumps(receipts, indent=2) + '\n')
    # Match verify-sdk.sh byte ordering. Authenticate this digest separately.
    inventory = hashlib.sha256()
    paths = sorted(p.relative_to(dest).as_posix() for p in dest.rglob('*') if p.is_file())
    with (dest / 'SHA256SUMS').open('xb') as stream:
        for name in paths:
            if any(c in name for c in '\\\n\r') or not name.isascii():
                raise ValueError('unsupported runtime path')
            path = dest / name
            if target == 'linux-arm64' and (name == 'bin/node' or '.so.' in path.name or
                    path.suffix.lower() in ('.node', '.so', '.exe', '.dll', '.dylib')):
                check_linux_elf(path)
            line = f'{hashed_copy(path)}  ./{name}\n'.encode()
            inventory.update(line)
            stream.write(line)
    print(target, 'SHA256SUMS', inventory.hexdigest())
    print(json.dumps({k: v['sha256'] for k, v in receipts.items()}))


if __name__ == '__main__':
    if len(sys.argv) != 4 or sys.argv[3] not in lock['runtime']:
        sys.exit('usage: stage-dsh-offline.py CACHE NEW_DESTINATION linux-arm64|darwin-arm64')
    os.umask(0o077)
    cache, dest = (Path(p).resolve() for p in sys.argv[1:3])
    if dest.exists():
        sys.exit('destination exists')
    with tempfile.TemporaryDirectory(dir=dest.parent) as work:
        out = Path(work) / 'host'
        stage(cache, out, Path(work), sys.argv[3])
        out.rename(dest)
