"""Inspect an exact signed dependency plan through the Desktop catalog entry."""
import base64
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import time

from fixture_ed25519 import Signer
from desktop_catalog_native_fixture import native_catalog

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P),
    ('dc_catalog_call', [P, S, P], P), ('dc_identity_open', [S], P),
    ('dc_identity_request', [P, S], P), ('dc_identity_close', [P], None),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = arguments, result


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def sha(value):
    return hashlib.sha256(value).hexdigest()


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def pin(package, version='1.0.0'):
    return dict(packageId=package, version=version)


def artifact(package, version, dependencies, platforms):
    manifest = dict(packageId=package, kind='skill', version=version, platforms=platforms,
                    architectures=['arm64', 'x86_64'], engines={'dunlin': 'desktop@1'},
                    capabilities=[], dependencies=dependencies)
    skill = ('---\nname: Owned\nversion: {}\n---\nReview a detached fixture.\n'.format(version)).encode()
    archive = encode(dict(protocol='dunlin.files', major=1, manifest=manifest, manifestJSON=encode(manifest).decode(),
                         files=[dict(path='SKILL.md', data=base64.b64encode(skill).decode(), digest=sha(skill))]))
    row = {key: value for key, value in manifest.items() if key not in ('packageId', 'kind')}
    row.update(digest=sha(archive), manifestDigest=sha(encode(manifest)),
               artifactSource=dict(type='https_immutable_archive', format='dunlin.files.v1',
                                   url='https://package.invalid/content.json'))
    return row, archive.decode()


def entry(package, dependencies=(), version='1.0.0', platforms=None):
    row, archive = artifact(package, version, list(dependencies), platforms or ['linux', 'macos'])
    result = dict(packageId=package, kind='skill', displayName='Owned ' + package,
                  publisher='fixture', license='MIT', versions=[row])
    return result, archive


signer = Signer(bytes(range(32)))
issued = int(time.time()) - 1


def signed(revision, entries, withdrawals=()):
    payload = encode(dict(protocol='dunlin.catalog', major=1, catalogId='owned-dependencies', title='Owned',
                          publisher='fixture', keyId='signer-key', revision=revision, issuedAt=issued,
                          expiresAt=issued + 3600, entries=entries, withdrawals=list(withdrawals)))
    return encode(dict(algorithm='Ed25519', payload=base64.b64encode(payload).decode(),
                       signature=signer.sign(payload))).decode()


def native_gtk(controls):
    controls.open_sources()
    controls.click('查看依赖 1.0.0…')
    controls.find('Owned leaf · 1.0.0', dialog='依赖方案')
    controls.find('Owned root · 1.0.0', dialog='依赖方案')
    controls.click('关闭', dialog='依赖方案')
    controls.click('查看依赖 2.0.0…')
    controls.find('签名目录中没有所需版本。', dialog='无法生成依赖方案')
    controls.find('absent 1.0.0', dialog='无法生成依赖方案')
    controls.click('关闭', dialog='无法生成依赖方案')
    print('PASS actual GTK dependency review dialog, digest-only preflight and scoped error attribution')


with tempfile.TemporaryDirectory(prefix='dunlin-catalog-deps-') as directory:
    db = sdk.dc_open(os.fsencode(directory))
    assert db

    def request(op, **fields):
        return take(sdk.dc_workspace_request(db, encode(dict(op=op, **fields))))

    def good(op, **fields):
        result = request(op, **fields)
        assert result['ok'], (op, result)
        return result.get('data')

    def review(package='root'):
        return good('catalog.planInstall', source='owned', package=package, version='1.0.0')

    def reject(package, error, problem):
        result = request('catalog.planInstall', source='owned', package=package, version='1.0.0')
        assert not result['ok'] and result['error'] == error, result
        assert result['data']['package'] == problem, result

    try:
        good('catalog.add', id='owned', title='Owned graph', url='https://catalog.invalid/owned', publicKey=signer.public)
        leaf, leaf_archive = entry('leaf')
        leaf['versions'].append(entry('leaf', version='2.0.0')[0]['versions'][0])
        entries = [leaf, entry('left', [pin('leaf')])[0], entry('right', [pin('leaf')])[0],
                   entry('root', [pin('left'), pin('right')])[0],
                   entry('cycle-a', [pin('cycle-b')])[0], entry('cycle-b', [pin('cycle-a')])[0],
                   entry('conflict', [pin('leaf'), pin('leaf', '2.0.0')])[0],
                   entry('missing', [pin('absent')])[0], entry('wrong-platform', platforms=['windows'])[0],
                   entry('bad-origin', [dict(pin('leaf'), source='elsewhere')])[0]]
        good('catalog.verify', id='owned', envelope=signed(1, entries))
        first = review()
        assert first['catalogID'] == 'owned-dependencies' and first['revision'] == 1
        assert first['keyID'] == 'signer-key' and len(first['sourceDigest']) == len(first['planDigest']) == 64
        assert [row['package'] for row in first['items']] == ['leaf', 'left', 'right', 'root']
        assert first['items'][0]['digest'] == leaf['versions'][0]['digest']
        assert first['items'][0]['manifestDigest'] == leaf['versions'][0]['manifestDigest']
        assert not first['installed'] and first == review()
        assert not list(Path(directory).glob('catalog-staging/*'))
        assert not good('skills.list', scope='global', scopeID='')

        reject('cycle-a', 'catalog_dependency_cycle', 'cycle-a')
        reject('conflict', 'catalog_dependency_version_conflict', 'leaf')
        reject('missing', 'version_missing', 'absent')
        reject('wrong-platform', 'platform_or_architecture_unsupported', 'wrong-platform')
        reject('bad-origin', 'invalid_catalog_dependency', 'bad-origin')
        result = request('catalog.install', source='owned', package='root', version='1.0.0', archive='{}')
        assert result['error'] == 'dependencies_not_resolved', result
        good('catalog.install', source='owned', package='leaf', version='1.0.0', archive=leaf_archive)
        after_install = review()
        assert after_install['installed'] == ['leaf'] and after_install['planDigest'] == first['planDigest']
        skill, = good('skills.list', scope='global', scopeID='')
        assert skill['package'] == 'leaf' and not skill['enabled']

        good('catalog.verify', id='owned', envelope=signed(2, entries))
        updated = review()
        assert updated['items'] == first['items'] and updated['planDigest'] != first['planDigest']
        good('catalog.verify', id='owned', envelope=signed(3, entries, [dict(pin('leaf'), reason='owned withdrawal')]))
        reject('root', 'version_withdrawn', 'leaf')
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(directory))
        assert db
        reject('root', 'version_withdrawn', 'leaf')
        if len(sys.argv) == 4:
            native = signed(1, [leaf, entry('root', [pin('leaf')])[0],
                                entry('missing', [pin('absent')], version='2.0.0')[0]])
            arguments = ('--catalog-dependencies',) if sys.argv[2] == 'macos' else ()
            native_catalog(sdk, take, Path(directory), *sys.argv[2:], 'https://catalog.invalid/native',
                           signer.public, native_gtk, native, arguments)
    finally:
        sdk.dc_close(db)

print('PASS signed exact dependency review, graph conflicts, withdrawn/unsupported nodes and side-effect-free planning')
