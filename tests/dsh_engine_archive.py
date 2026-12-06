"""Exercise the DSH catalog encoder's format, publication, and input rejection."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
PACKER = ROOT / 'scripts/package-dsh-engine-assets.sh'


def sha(data):
    return hashlib.sha256(data).hexdigest()


def invoke(root, output, succeeds=True):
    proc = subprocess.run(['sh', str(PACKER), str(root), str(output)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if succeeds:
        assert proc.returncode == 0, proc.stderr.decode()
        return json.loads(proc.stdout)
    assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
    assert not proc.stdout


def verify():
    with tempfile.TemporaryDirectory(prefix='dunlin-engine-archive-test-') as tmp:
        directory = Path(tmp)
        root = directory / 'assets'
        root.mkdir()
        manifest = root / 'assets.json'
        output = directory / 'bundle'
        data = {'protocol': 'dunlin.dsh.assets', 'commit': '1' * 40, 'files': []}
        for index in range(11):
            name = f'file-{index}-中文-📎'
            content = f'member {index}\n'.encode()
            target = root / name
            target.write_bytes(content)
            if index == 10:
                target.chmod(0o700)
            data['files'].append({'path': name, 'sha256': sha(content), 'executable': False})

        def save():
            manifest.write_text(json.dumps(data), encoding='ascii')

        save()
        result = invoke(root, output)
        archive = output.read_bytes()
        packed = json.loads(manifest.read_bytes())
        for row in packed['files']:
            row.pop('executable')
        packed['files'][-1]['executable'] = True
        raw_manifest = (json.dumps(packed, separators=(',', ':')) + '\n').encode()
        records = [raw_manifest] + [(root / row['path']).read_bytes() for row in packed['files']]
        assert archive == b'DUNEAS1\n' + b''.join(struct.pack('>I', len(b)) + b for b in records)
        assert result == {'format': 'dunlin.engine-files.v1', 'digest': sha(archive),
                          'manifestDigest': sha(raw_manifest)}
        invoke(root, output, succeeds=False)
        assert output.read_bytes() == archive

        def refused():
            other = directory / 'must-not-publish'
            invoke(root, other, succeeds=False)
            assert not list(directory.glob(other.name + '*'))

        first, last = data['files'][0], data['files'][-1]
        good_path, good_hash = last['path'], last['sha256']
        for bad_path in ('../outside', '/outside', first['path'], 'dir//entry'):
            last['path'] = bad_path
            save()
            refused()
        last['path'] = good_path
        last['sha256'] = 'a' * 64
        save()
        refused()

        last['sha256'] = good_hash
        save()
        target = root / good_path
        content = target.read_bytes()
        target.unlink()
        replacement = directory / 'outside'
        replacement.write_bytes(content)
        target.symlink_to(replacement)
        refused()

        target.unlink()
        with target.open('wb') as stream:
            stream.truncate(64 * 1024 * 1024 + 1)
        refused()

        target.write_bytes(content)
        manifest.write_bytes(manifest.read_bytes() + b'invalid')
        refused()
        assert output.read_bytes() == archive
        print('PASS DUNEAS1 bytes, Unicode and modes, alias/size/digest/malformed refusal, existing output intact')


if __name__ == '__main__':
    verify()
