#!/usr/bin/env python3
"""Build an independent C++ host; remove all objects/executable on exit.

Uses only C11/C++17 and a host-supplied static json-c installation. Does not
load Dunlin configuration, accounts, UI, native vaults or a model service.
"""
import argparse
import datetime
import hashlib
import json
import platform
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--json-prefix', required=True, type=Path)
parser.add_argument('--report', required=True, type=Path)
args = parser.parse_args()
prefix = args.json_prefix.resolve()
report = args.report.resolve()
if report.exists():
    parser.error('report already exists; retain earlier evidence with a new name')
sources = ['modules/model_credentials/credentials.c',
           'modules/provider_catalog/selection.c', 'modules/agent_policy/policy.c']
inputs = [root / s for s in sources] + [root / 'tests/reusable_host.cpp', Path(__file__).resolve()]
inputs += [root / 'include/dunlin' / (name + '.h')
           for name in ('model_credentials', 'provider_catalog', 'agent_policy',
                        'account_credentials', 'native_command', 'native_task_service',
                        'local_transport', 'native_vault_macos', 'native_vault_linux',
                        'terminal_display', 'identity')]
inputs += sorted((prefix / 'include/json-c').glob('*.h')) + [prefix / 'lib/libjson-c.a']
def identity(path):
    return {'path': str(path.relative_to(root)) if path.is_relative_to(root) else str(path),
            'sha256': hashlib.sha256(path.read_bytes()).hexdigest()}
result = {'at': datetime.datetime.now(datetime.timezone.utc).isoformat(),
          'environment': platform.platform(), 'inputs': [identity(p) for p in inputs],
          'commands': [], 'exit_code': None, 'scratch_removed': False}
def run(command):
    p = subprocess.run(command, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    result['commands'].append({'argv': [str(v) for v in command], 'exit_code': p.returncode, 'output': p.stdout})
    print(p.stdout, end='')
    p.check_returncode()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-reusable-host-') as temporary:
        scratch = Path(temporary)
        objects = []
        for i, source in enumerate(sources):
            obj = scratch / (str(i) + '.o')
            run(['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-Wall', '-Wextra', '-Werror',
                 '-Iinclude', '-isystem', str(prefix / 'include'), '-c', source, '-o', str(obj)])
            objects.append(str(obj))
        executable = scratch / 'host'
        run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Iinclude',
             '-isystem', str(prefix / 'include'), 'tests/reusable_host.cpp', *objects,
             str(prefix / 'lib/libjson-c.a'), '-o', str(executable)])
        result['artifact'] = identity(executable)
        run([str(executable)])
        result['exit_code'] = 0
except subprocess.CalledProcessError as error:
    result['exit_code'] = error.returncode
finally:
    result['scratch_removed'] = not scratch.exists()
    report.parent.mkdir(parents=True, exist_ok=True)
    report.write_text(json.dumps(result, indent=2) + '\n')
raise SystemExit(result['exit_code'])
