#!/usr/bin/env python3
"""Current-source native project check; no tool dispatch/SSH/container/network.

Builds only a small check bridge with canonical project_files.c and tools.c.
Existing SDK provides dependencies, not the tested command-policy functions.
All permission callbacks refuse; full-access is observed without dispatch.
Parent owns concurrent G2 source changes. Capture G3 function/header hashes and
refuse to endorse a run whose command-policy inputs changed during compilation.
"""
import argparse
import ctypes as C
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def policy_inputs():
    text = (ROOT/'desktop/project_files.c').read_text()
    start = text.index('static const char *command_policy_reason_depth(')
    end = text.index('\nstatic ', text.index('static const char *workspace_command_policy(', start) + 8)
    paths = ['dunlin-compact/platform/tools.c', 'dunlin-compact/platform/installation_guard.h',
        'dunlin-compact/platform/destructive_guard.h', 'tests/mac_desktop_remote_command_policy.c']
    return dict(project_policy_sha256=hashlib.sha256(text[start:end].encode()).hexdigest(),
        dependencies={p: sha(ROOT/p) for p in paths})


class Observation(C.Structure):
    _fields_ = [(k, C.c_int) for k in ('status', 'approval', 'effect', 'requests', 'authorized')] + [('error', C.c_char * 512)]


def cases():
    remote = [
        'ssh fixture-host mkdir -p /tmp/g3-remote',
        "ssh fixture-host 'apt install fixture-package'",
        'ssh fixture-host apt install fixture-package',
        'ssh fixture-host docker ps',
        'docker exec fixture-container mkdir -p /tmp/g3-remote',
        'docker exec fixture-container apt install fixture-package',
        'kubectl exec fixture-pod -- mkdir -p /tmp/g3-remote',
        'env ssh fixture-host apt install fixture-package',
        'command ssh fixture-host mkdir /tmp/g3-remote',
        "env -S 'ssh fixture-host mkdir /tmp/g3-remote'",
    ]
    mkdir = ['mkdir /tmp/g3-local', '/bin/mkdir -p /private/tmp/g3-local',
        'ssh fixture-host true; mkdir /tmp/g3-local',
        'mkdir /tmp/g3-local && ssh fixture-host true',
        'printf ssh; mkdir /tmp/g3-local',
        'sudo -n mkdir -p /tmp/g3-local', 'env MODE=fixture mkdir /tmp/g3-local',
        "env -S 'mkdir /tmp/g3-local'",
        "env --split-string='mkdir /tmp/g3-local'",
        "env -S'mkdir /tmp/g3-local'",
        "env -iS 'mkdir /tmp/g3-local'",
        "env -S 'mkdir\\_/tmp/g3-local'",
        "env -S '-i mkdir /tmp/g3-local'",
        "env -S '-- mkdir /tmp/g3-local'",
        "ssh fixture-host true; env -S 'mkdir /tmp/g3-local'",
        "env -S 'env -S mkdir' /tmp/g3-local"]
    install = [
        'brew install fixture-package', 'apt install fixture-package', 'apt-get install fixture-package',
        'pip install fixture-package', 'pip3 install fixture-package',
        'python3 -m pip install fixture-package', '/usr/bin/python3 -m pip install fixture-package',
        '/opt/homebrew/bin/brew install fixture-package',
        'sudo apt-get install fixture-package', 'sudo -n apt-get install fixture-package',
        'env apt install fixture-package', 'env MODE=fixture apt install fixture-package',
        'command apt-get install fixture-package', 'command -p pip3 install fixture-package',
        'env command apt-get install fixture-package', 'sudo env pip3 install fixture-package',
        "env -i PATH=/usr/bin:/bin pip3 install fixture-package",
        "/bin/sh -c 'apt install fixture-package'",
        'ssh fixture-host true && apt install fixture-package',
        'ssh fixture-host true; env apt-get install fixture-package',
        "printf 'ssh fixture-host'; brew install fixture-package",
        'docker exec fixture-container true; python3 -m pip install fixture-package',
    ]
    for command in remote + mkdir + install:
        expected = 'ask' if command in remote else 'deny'
        reason = None if expected == 'ask' else 'mkdir_workspace' if command in mkdir else 'install'
        yield dict(name='shell', arguments=dict(command=command), expected=expected, reason=reason)
        # exec requires an absolute executable and argv excluding argv[0].
        yield dict(name='exec', arguments=dict(executable='/bin/sh', argv=['-c', command]), expected=expected, reason=reason)
    direct = [
        ('/usr/bin/ssh', ['fixture-host', 'mkdir', '-p', '/tmp/g3-remote'], 'ask', None),
        ('/usr/bin/ssh', ['fixture-host', 'apt', 'install', 'fixture-package'], 'ask', None),
        ('/usr/local/bin/docker', ['exec', 'fixture-container', 'mkdir', '/tmp/g3-remote'], 'ask', None),
        ('/bin/mkdir', ['-p', '/tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['MODE=fixture', 'apt-get', 'install', 'fixture-package'], 'deny', 'install'),
        ('/usr/bin/sudo', ['-n', 'pip3', 'install', 'fixture-package'], 'deny', 'install'),
        ('/usr/bin/env', ['-S', 'mkdir /tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['--split-string=mkdir /tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['-Smkdir /tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['-S', 'mkdir', '/tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['-S', r'mkdir\_/tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['-S', '-i mkdir /tmp/g3-local'], 'deny', 'mkdir_workspace'),
        ('/usr/bin/env', ['-S', 'ssh fixture-host mkdir /tmp/g3-remote'], 'ask', None),
    ]
    for executable, argv, expected, reason in direct:
        yield dict(name='exec', arguments=dict(executable=executable, argv=argv), expected=expected, reason=reason)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('sdk', type=Path)
    p.add_argument('--stage', type=Path, required=True)
    args = p.parse_args()
    if sys.platform != 'darwin':
        raise SystemExit('macOS native check only; other platforms unverified')
    stage = args.stage.resolve(strict=True)
    assert ROOT/'build' in stage.parents and (stage/'OWNER').is_file(), 'Task-owned stage required'
    out = Path(tempfile.mkdtemp(prefix='g3-check-', dir=stage))
    work = out/'workspace'
    work.mkdir()
    sdk = args.sdk.resolve(strict=True)
    before = policy_inputs()
    identity = dict(sdk=str(sdk), sdk_sha256=sha(sdk), policy_inputs=before,
        project_source_sha256=sha(ROOT/'desktop/project_files.c'), injected_executor_route='local (0), not known-none (-1)',
        test_sha256=sha(Path(__file__)), scope='Actual native check only, current project/core check; no tool execution')
    (out/'identity.json').write_text(json.dumps(identity, indent=2)+'\n')
    library = out/'policy-check.dylib'
    command = ['cc', '-dynamiclib', '-Wl,-undefined,dynamic_lookup', '-std=c11', '-D_DARWIN_C_SOURCE',
        '-Wall', '-Wextra', '-I'+str(ROOT/'include'), '-I'+str(ROOT/'desktop'),
        '-I'+str(ROOT/'build/native-deps/macos26/include'),
        str(ROOT/'tests/mac_desktop_remote_command_policy.c'), str(ROOT/'desktop/project_files.c'),
        str(ROOT/'dunlin-compact/platform/tools.c'), '-o', str(library)]
    compiled = subprocess.run(command, capture_output=True, text=True)
    (out/'compile.json').write_text(json.dumps(dict(command=command, exit_code=compiled.returncode,
        stdout=compiled.stdout, stderr=compiled.stderr), indent=2)+'\n')
    if compiled.returncode:
        print(compiled.stdout+compiled.stderr)
        raise SystemExit(compiled.returncode)
    assert policy_inputs() == before, 'G3 policy changed while compiling; preserve run and retry after owner stable'
    # Dependencies are already built; no App initialization or store/model call.
    dependency = C.CDLL(str(sdk), mode=C.RTLD_GLOBAL)
    native = C.CDLL(str(library))
    check = native.dc_test_remote_command_policy
    check.argtypes, check.restype = [C.c_char_p, C.c_char_p, C.c_char_p, C.c_int, C.POINTER(Observation)], C.c_int
    rows, failures = [], []
    for mode in range(3):
        for case in cases():
            observation = Observation()
            raw = json.dumps(case['arguments'], separators=(',', ':')).encode()
            assert check(bytes(work), case['name'].encode(), raw, mode, C.byref(observation)) == 1
            actual = {k: getattr(observation, k) for k in ('status', 'approval', 'effect', 'requests', 'authorized')}
            actual['error'] = observation.error.decode()
            if case['expected'] == 'ask':
                passed = (actual['status'] == 0 and actual['approval'] == 1 and actual['effect'] == 1 and
                    actual['requests'] == (0 if mode == 2 else 1) and actual['authorized'] == (1 if mode == 2 else 0))
            else:
                permitted_status = (3,) if case['reason'] == 'install' else (3, 15)
                passed = (actual['status'] in permitted_status and actual['requests'] == 0 and actual['authorized'] == 0 and
                    case['reason'].lower() in actual['error'].lower())
            row = dict(mode=['request', 'agent', 'full-access'][mode], **case, actual=actual, passed=passed)
            rows.append(row)
            if not passed:
                failures.append(row)
    assert policy_inputs() == before, 'G3 policy changed during run; no current-source endorsement'
    assert sha(sdk) == identity['sdk_sha256'], 'Dependency SDK changed during run'
    assert not list(work.iterdir()), 'Check-only test produced a workspace effect'
    result = dict(pass_=not failures, cases=len(rows), failures=failures, rows=rows,
        current_policy_inputs=before, bridge_sha256=sha(library), no_dispatch=True,
        permission_mode_note='Project check is mode-independent; authorization is called only for accepted approval-required cases. All callbacks refuse; no call/dispatch is performed.')
    (out/'result.json').write_text(json.dumps(result, indent=2)+'\n')
    print('OWNED_RUN_ROOT='+str(out))
    print(json.dumps(dict(cases=len(rows), failures=len(failures), result=str(out/'result.json'))))
    for row in failures[:12]:
        print(json.dumps(row))
    _ = dependency  # Keep loaded through all native calls.
    raise SystemExit(1 if failures else 0)


if __name__ == '__main__':
    main()
