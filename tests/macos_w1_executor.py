#!/usr/bin/env python3
"""Fresh signed local-runner checks and strict detached-lifetime regression.

No UI, model, approval bypass, account, daemon, container or existing app changes.
Detached observations never supply production signal targets. Every detached
child has a fixed finite lifetime and exits naturally, including failing cases.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

from macos_project_command_runner import Run, absent, bookmark, exercise


def main():
    parser = argparse.ArgumentParser(__doc__)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--helper', type=Path, help='Read-only helper bundle from a parent-granted Release build')
    a = parser.parse_args()
    assert sys.platform == 'darwin'
    root = Path(__file__).resolve().parents[1]
    report = a.report.resolve()
    assert (root / 'reports/w1-executor-20261205') in report.parents
    report.mkdir(parents=True, exist_ok=False)
    stage = report / 'stage'
    stage.mkdir(mode=0o700)
    (stage / 'OWNER').write_text('W1 executor finite signed-runner checks; remove after hashed archive/reference closure\n')
    sources = ['tests/macos_w1_executor.py', 'tests/macos_project_command_runner.py',
               'scripts/macos-project-command-supervisor.c', 'scripts/macos-project-command-runner.c',
               'scripts/build-macos-project-command.sh', 'scripts/macos-project-command-npm.c',
               'dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements',
               'dunlin-compact/platform/macos/workspace_local_command_protocol.h']
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    inputs = {p: digest(root / p) for p in sources}
    commands, cases = [], []

    def run(command, label):
        command = list(map(str, command))
        p = subprocess.run(command, capture_output=True, text=True, timeout=60)
        (report / (label + '.stdout')).write_text(p.stdout or '(no stdout)\n')
        (report / (label + '.stderr')).write_text(p.stderr or '(no stderr)\n')
        commands.append(dict(command=command, exit_code=p.returncode, label=label))
        assert p.returncode == 0, (label, p.stderr)
        return p.stdout

    def tree(pids):
        return subprocess.run(['/bin/ps', '-o', 'pid=,ppid=,pgid=,sess=,stat=,command=',
                               '-p', ','.join(map(str, pids))], capture_output=True, text=True).stdout

    try:
        run(['sw_vers'], 'environment')
        run(['uname', '-a'], 'kernel')
        run(['xcrun', 'clang', '--version'], 'compiler')
        if a.helper:
            helper = a.helper.resolve(strict=True)
        else:
            helper = stage / 'W1 Project Command.app'
            run(['sh', root / 'scripts/build-macos-project-command.sh', helper, '-',
                 helper / 'Contents/MacOS/dunlin-project-command-supervisor'], 'build-helper')
        run(['codesign', '--verify', '--strict', '--deep', helper], 'verify-helper')
        helper_inputs = {str(p): digest(p) for p in helper.rglob('*') if p.is_file()}
        runner = tuple(helper / 'Contents/MacOS' / n for n in
                       ('dunlin-project-command-supervisor', 'dunlin-project-command'))
        node = shutil.which('node')
        assert node
        exercise(stage, runner, node)
        cases.append(dict(case='existing-real-runner-boundary-suite', status='pass',
                          scope='Signed native helper: actual Node/Shell, bound and adjacent project rights, network denial, invalid bookmark, in-group cancellation. No App/model/approval acceptance.'))
        project = stage / 'workspace'
        grant = bookmark(project)
        # Independent sentinel is an exact Popen-owned direct child, never a
        # command-reported PID. No broad process scan or group signal is used.
        with subprocess.Popen(['/bin/sleep', '15']) as sentinel:
            try:
                for cancel in (False, True):
                    label = 'cancel' if cancel else 'normal-exit'
                    marker = project / ('detached-' + label)
                    child_script = ('setTimeout(()=>{require("fs").writeFileSync(' +
                                    json.dumps(str(marker)) + ',"late effect");},1200)')
                    parent_script = ('const c=require("child_process").spawn(process.execPath,' +
                                     json.dumps(['-e', child_script]) +
                                     ',{detached:true,stdio:"ignore"});console.log(c.pid);c.unref();' +
                                     ('setTimeout(()=>{},5000);' if cancel else ''))
                    with Run(runner, project, grant, (node, '-e', parent_script)) as command:
                        command.frame(1, 0)
                        child = int(command.line())
                        before = tree([command.pid, child, sentinel.pid])
                        assert not absent(child) and not marker.exists()
                        if cancel:
                            command.cancel()
                            command.frame(3, 0)
                            command.finish(125)
                        else:
                            command.frame(2, 0)
                            command.finish(0)
                        at_settlement = tree([child, sentinel.pid])
                        live = not absent(child)
                        marker_at_settlement = marker.exists()
                        assert sentinel.poll() is None
                        deadline = time.monotonic() + 7
                        while time.monotonic() < deadline and not absent(child):
                            time.sleep(.02)
                        expired = absent(child)
                        assert expired, 'finite detached diagnostic did not expire'
                        assert sentinel.poll() is None
                        cases.append(dict(case='detached-' + label,
                            status='fail' if live or marker.exists() else 'pass',
                            live_at_settlement=live, marker_at_settlement=marker_at_settlement,
                            late_effect=marker.read_text() if marker.exists() else None,
                            child_absent_after_natural_exit=expired,
                            independent_sentinel_survived=True, before=before, at_settlement=at_settlement,
                            scope='Actual signed native sandbox helper, installed Node detached:true/unref, separate SID/PGID. No App/model acceptance.'))
            finally:
                sentinel.terminate()
                sentinel.wait(timeout=5)
        assert helper_inputs == {str(p): digest(Path(p)) for p in map(Path, helper_inputs)}
        drift = [p for p, h in inputs.items() if digest(root / p) != h]
        assert not drift, drift
        result = dict(inputs=inputs, helper_inputs=helper_inputs, commands=commands, cases=cases,
                      passed=all(x['status'] == 'pass' for x in cases),
                      limits='Runner-level actual OS checks. Does not establish native UI/model/per-effect approval, restart, publication recovery or Release acceptance unless a parent Release artifact was supplied.')
        (report / 'results.json').write_text(json.dumps(result, indent=2) + '\n')
        return 0 if result['passed'] else 1
    except BaseException as error:
        (report / 'interrupted.json').write_text(json.dumps(dict(inputs=inputs, commands=commands,
            cases=cases, error=repr(error)), indent=2) + '\n')
        raise


if __name__ == '__main__':
    sys.exit(main())
