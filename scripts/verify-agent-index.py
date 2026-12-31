"""用包外摘要核验 HV-AGENT-1 离线交接件。只读，不解包或运行包内程序。"""
import hashlib
import json
from pathlib import Path
import sys
import tarfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def check_contract(sdk):
    require(sdk['contract'] == 'HV-AGENT-1' and sdk['scope'] == 'compatibility-library'
            and sdk['external_runtime_bundled'] is False, 'SDK scope')
    require(sdk['target'] == 'aarch64-linux-gnu' and sdk['endianness'] == 'little'
            and sdk['minimum_glibc'] == '2.27', 'target')
    abi = sdk['abi']
    require((abi['sdk'], abi['struct_size'], abi['kernel'], abi['agent']) == (1, 24, 1, 1),
            'incompatible ABI')
    # 即使清单把某项降为可选，消费方也要坚持 v1 约定的必需集。
    names = ('compact identity knowledge_graph person_sessions native_tools worker '
             'approval_recovery events dsh_management mcp_client skills single_executor '
             'write_reservation').split()
    required = (1 << len(names)) - 1
    require(sdk['required_mask'] == required and all(
        sdk['features'].get(key) == 1 << i for i, key in enumerate(names)), 'required feature')
    if abi.get('minor', 0) >= 1:
        require(sdk['features'].get('schedule_files') == 1 << 13, 'required feature schedule_files')
    if abi.get('minor', 0) >= 2:
        require(sdk['features'].get('local_action') == 1 << 14, 'required feature local_action')


def check_file(data, entry, name):
    require(len(data) == entry['bytes'] and digest(data) == entry['sha256'], name)


def verify(index, trusted):
    raw = index.read_bytes()
    require(digest(raw) == trusted, 'index digest')
    doc = json.loads(raw)
    check_contract(doc['sdk'])
    for name, entry in doc['attachments'].items():
        require(Path(name).name == name, 'attachment path')
        check_file((index.parent / name).read_bytes(), entry, name)
    archive = index.parent / 'arm64-sdk.tar.gz'
    check_file(archive.read_bytes(), doc['archive'], archive.name)
    expected = doc['members']
    allowed = {'README.md', 'SHA256SUMS', 'sdk.json', 'dependencies.json', 'verify-sdk.sh'}
    require(all(name in allowed or name.startswith(('lib/', 'include/', 'deps/include/',
                'licenses/', 'examples/')) for name in expected), 'unexpected payload')
    seen = set()
    with tarfile.open(str(archive), 'r:gz') as tar:
        for member in tar:
            name = member.name
            if name.startswith('./'):
                name = name[2:]
            require(not name.startswith('/') and '..' not in name.split('/'), 'member path')
            if member.isdir():
                continue
            require(member.isfile() and name in expected and name not in seen, name)
            seen.add(name)
            data = tar.extractfile(member).read()
            check_file(data, expected[name], name)
            if name == 'sdk.json':
                require(json.loads(data) == doc['sdk'], 'header metadata')
            if name == 'SHA256SUMS':
                require(digest(data) == doc['manifest_sha256'], 'manifest pin')
    require(seen == set(expected) and {'sdk.json', 'dependencies.json', 'SHA256SUMS',
            'verify-sdk.sh', 'include/dunlin/agent_sdk.h'} <= seen, 'incomplete SDK')
    if doc['sdk']['abi'].get('minor', 0) >= 2:
        require({'include/dunlin/compact/local_action.h', 'examples/local_action.c',
                 'lib/libdunlin.a', 'lib/libdunlin-embedded-agent.a'} <= seen,
                'incomplete local action SDK')
    return doc['manifest_sha256']


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('usage: verify-agent-index.py INDEX TRUSTED_INDEX_SHA256')
    try:
        print(verify(Path(sys.argv[1]), sys.argv[2]))
    except (KeyError, ValueError, TypeError, OSError, tarfile.TarError) as error:
        sys.exit('SDK rejected: ' + str(error))
