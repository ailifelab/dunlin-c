#!/usr/bin/env python3
"""Prepare a frozen local extension directory from a reviewed OFM Git revision."""
import argparse
import io
import json
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tarfile
import tempfile

DEFAULT_VERSION = '2.8.9'
PINS = {
    '2.8.9': 'e05742d1700d3a8cf0aeae54ce7099ca461ad534',
    '2.9.0': 'b8c029b85503e5de7783be76f801a98225ca6682',
    '2.9.1': '748d97a9dde64eb024be832bbaf66d27f6cfb4fd',
}
WORKBENCH_VERSIONS = {'2.9.0', '2.9.1'}
NAME = 'dsh-our-free-model'
MAX_FILE = 16 * 1024 * 1024
MAX_PACKAGE = 64 * 1024 * 1024


def package(source, output, version=DEFAULT_VERSION):
    def git(*args):
        return subprocess.check_output(['git','-C',str(source),*args])
    pin = PINS[version]
    descriptor = json.loads(git('show',pin+':package.json'))
    if descriptor.get('name') != NAME or descriptor.get('version') != version or descriptor.get('main') != './index.js':
        raise ValueError('The checked-out package does not match the pinned extension.')
    declared = [PurePosixPath(name) for name in descriptor['files']]
    if any(path.is_absolute() or '..' in path.parts for path in declared):
        raise ValueError('Package declaration escaped the upstream tree.')
    tracked = {PurePosixPath(path.decode()) for path in git('ls-tree','-r','-z','--name-only',pin).split(b'\0') if path}
    selected = {'package.json'}
    for path in tracked:
        if any(path == entry or entry in path.parents for entry in declared):
            selected.add(path.as_posix())
    required = {'package.json','index.js','src/forward.js','src/store.js','LICENSE'}
    if version in WORKBENCH_VERSIONS:
        required.add('client.js')
    if not required.issubset(selected):
        raise ValueError('Pinned package is missing a required runtime file.')
    output = output.absolute()
    if output.exists() or output.is_symlink():
        raise ValueError('Choose a new output directory.')
    archive = git('archive','--format=tar',pin,'--',*sorted(selected))
    with tempfile.TemporaryDirectory(prefix='.ofm-stage-',dir=output.parent) as temp:
        stage = Path(temp)/NAME
        stage.mkdir(mode=0o700)
        with tarfile.open(fileobj=io.BytesIO(archive),mode='r:') as files:
            copied = set()
            size = 0
            for member in files:
                if member.isdir():
                    continue
                if not member.isfile() or member.name not in selected or member.name in copied:
                    raise ValueError('Unexpected archive member: '+member.name)
                size += member.size
                if member.size > MAX_FILE or size > MAX_PACKAGE:
                    raise ValueError('The package exceeds the local extension file limit.')
                copied.add(member.name)
                target = stage/member.name
                target.parent.mkdir(parents=True,exist_ok=True)
                with files.extractfile(member) as data, target.open('xb') as destination:
                    shutil.copyfileobj(data,destination)
            if copied != selected:
                raise ValueError('The archive did not contain the selected files.')
        manifest = dict(protocol='dunlin.extension',major=1,packageId=NAME,version=version,
                        displayName='Our Free Model',kind='plugin',entry='index.js',
                        engines={'dunlin':'desktop@1','host':'node-dsh','dsh':'0.2.1-rc.3'},
                        capabilities=['trusted-full-host'],requires=[],dependencies=[])
        if version in WORKBENCH_VERSIONS:
            manifest.update(version=version+'+dunlin.1',upstreamVersion=version,adapterRevision=1,
                            client=dict(format='dsh-lazy-cjs@1',entry='client.js',slots=['dunlin.workbench']))
        (stage/'dunlin.json').write_text(json.dumps(manifest,indent=2)+'\n')
        output.mkdir(mode=0o700)
        try:
            stage.rename(output)
        except OSError:
            output.rmdir()
            raise
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source',type=Path,help='Local upstream Git clone containing the exact reviewed revision')
    parser.add_argument('output',type=Path,help='New directory to import with Dunlin’s extension manager')
    parser.add_argument('--version',choices=PINS,default=DEFAULT_VERSION,help='Reviewed upstream version (default: %(default)s)')
    args = parser.parse_args()
    try:
        print(package(args.source,args.output,args.version))
    except (OSError,ValueError,subprocess.CalledProcessError) as error:
        parser.exit(1,f'{error}\n')
