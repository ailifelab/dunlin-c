"""Common signed catalog bundle data for owned integration fixtures."""
import base64
import hashlib
import json
import time

from fixture_ed25519 import Signer

signer = Signer(bytes(reversed(range(32))))
issued = int(time.time()) - 1


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(',', ':')).encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def create_artifact(base, package, dependencies=(), version='1.0.0', leaf=None):
    manifest = dict(kind='skill', packageId=package, version=version, engines={'dunlin': 'desktop@1'},
                    platforms=['linux', 'macos'], architectures=['arm64', 'x86_64'],
                    capabilities=[], dependencies=list(dependencies))
    skill = ('---\nname: {0}\nversion: {1}\n---\nReview owned {0} {1}.\n'.format(package, version)).encode()
    return create_archive(base, manifest, {'SKILL.md': skill}, leaf)


def create_archive(base, manifest, files, leaf=None):
    package = manifest['packageId']
    archive = encode(dict(protocol='dunlin.files', major=1, manifest=manifest, manifestJSON=encode(manifest).decode(),
                          files=[dict(path=name, data=base64.b64encode(content).decode(), digest=sha(content))
                                 for name, content in files.items()]))
    fields = ('version', 'engines', 'platforms', 'architectures', 'capabilities', 'dependencies')
    row = {name: manifest[name] for name in fields}
    row.update(digest=sha(archive), manifestDigest=sha(encode(manifest)),
               artifactSource=dict(type='https_immutable_archive', format='dunlin.files.v1',
                                   url=base + '/' + (leaf or package)))
    return dict(packageId=package, kind=manifest['kind'], displayName=package, publisher='owned',
                license='MIT', versions=[row]), archive


def signed(revision, entries, withdrawals=()):
    payload = encode(dict(protocol='dunlin.catalog', major=1, catalogId='owned-install', title='Approved version set',
                          publisher='fixture', keyId='owned', revision=revision, issuedAt=issued,
                          expiresAt=issued+3600, entries=entries, withdrawals=list(withdrawals)))
    return encode(dict(algorithm='Ed25519', payload=base64.b64encode(payload).decode(),
                       signature=signer.sign(payload))).decode()
