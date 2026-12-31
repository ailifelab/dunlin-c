"""复跑签名 Command。每次指定新输出目录。人工审批仅由操作员在终端逐笔回答。"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build'
PRODUCT = 'macos_command_product'
RECOVERY = 'macos_command_recovery'
WORKFLOW = 'macos_workflow_command'
CASES = {
    'core': [
        ('dialog', 'cli_desktop_dialog', (), 'PASS connected owner'),
        ('permissions', 'cli_desktop_saved_permissions', (), 'PASS restart, persisted policy'),
        ('turns', PRODUCT, ('surface', 'review', 'edit', 'hard', 'cancel', 'crash'), 'PASS crash'),
        ('parallel', 'macos_command_parallel', ('separate', 'same', 'failure', 'cancel'), 'PASS cancel HTTP'),
        ('context', PRODUCT, ('long_task', 'long_large'), 'PASS 20 files'),
        ('default-recovery', RECOVERY, ('default-limit', 'default-server', 'default-empty', 'default-disconnect',
                                        'default-tool', 'default-exhausted'), 'PASS exhausted'),
        ('configured-recovery', RECOVERY, ('server', 'empty', 'disconnect', 'exhausted'), 'PASS exhausted'),
        ('boundaries', RECOVERY, ('legacy', 'auxiliary', 'off', 'default-permanent'), 'PASS permanent'),
    ],
    'plugins': [
        ('originals', 'macos_pinned_dsh_cli', (), 'PASS all six original packages'),
        ('node', 'macos_pinned_dsh_node', (), 'PASS no download'),
        ('reject', WORKFLOW, ('reject',), 'PASS invalid arguments'),
    ],
    'manual': [
        ('approval', PRODUCT, ('manual',), 'PASS manual approval'),
        ('uncertain', PRODUCT, ('uncertain',), 'PASS model asked for review'),
    ],
    'workflow': [(name, WORKFLOW, (name,), 'PASS ' + name + ' guest') for name in ('agent-run', 'team-run')],
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('app', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('suite', choices=(*CASES, 'batch', 'all', 'agent-run', 'team-run'))
    parser.add_argument('--sdk', type=Path, default=BUILD / 'mac-command-live/fifth/sdk/libdunlin-test.dylib')
    parser.add_argument('--dsh', type=Path, default=BUILD / 'mac-dsh-live')
    args = parser.parse_args()
    if not __debug__ or sys.platform != 'darwin' or platform.machine() != 'arm64':
        parser.error('需要启用断言的 Darwin arm64 主机')
    os.umask(0o077)
    app, output = args.app.resolve(strict=True), args.output.resolve()
    sdk, dsh = args.sdk.resolve(strict=True), args.dsh.resolve()
    cli = app / 'Contents/MacOS/dunlin'
    assets = app / 'Contents/Resources/ExtensionAssets'
    helpers = app / 'Contents/Helpers'
    command = helpers / 'Dunlin Command.app/Contents/MacOS/dunlin'
    groups = [g for g in CASES if args.suite == 'all' or args.suite == g or
              (args.suite == 'batch' and g in ('core', 'plugins')) or
              (g == 'workflow' and args.suite in ('agent-run', 'team-run'))]
    if set(groups) & {'workflow', 'manual'} and not (sys.stdin.isatty() and sys.stderr.isatty()):
        parser.error('人工复核要求真实终端')
    # 证据目录只建一次。重复运行不会覆盖失败日志或复用上次的 HOME。
    output.mkdir(parents=True, exist_ok=False)
    subprocess.run(['codesign', '--verify', '--deep', '--strict', app], check=True)
    for target in (cli, command):
        subprocess.run(['codesign', '--verify', '--strict', target], check=True)
        signature = subprocess.check_output(['codesign', '-dvv', target], stderr=subprocess.STDOUT)
        assert b'Authority=Apple Development' in signature or b'Authority=Developer ID Application' in signature
    inputs = [cli, command, helpers / 'dunlin-worker-guest-helper', sdk, Path(__file__).resolve(),
              ROOT / 'catalogs/dsh-test-pins.json', assets / 'assets.json']
    inputs.extend(ROOT / 'tests' / (row[1] + '.py') for group in groups for row in CASES[group])
    report = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), host=platform.platform(),
                  app=str(app), suite=args.suite, inputs={str(p): digest(p) for p in inputs}, results={})
    with tempfile.TemporaryDirectory(dir=BUILD, prefix='command-run-') as temporary:
        env = dict(os.environ, HOME=temporary, CFFIXED_USER_HOME=temporary, XDG_CONFIG_HOME=temporary,
                   XDG_DATA_HOME=temporary, TMPDIR=temporary + '/', XDG_CACHE_HOME=temporary,
                   NO_PROXY='127.0.0.1,localhost', no_proxy='127.0.0.1,localhost')
        env.pop('DUNLIN_COMMAND_KEEP', None)
        for group in groups:
            for label, entry, actions, marker in CASES[group]:
                if args.suite in ('agent-run', 'team-run') and label != args.suite:
                    continue
                argv = [sys.executable, '-Bu', 'tests/' + entry + '.py', cli, sdk]
                if group in ('plugins', 'workflow'):
                    argv += [assets, dsh / 'packages', dsh / 'published']
                argv.extend(actions)
                log = output / (label + '.log')
                print('RUN', label, flush=True)
                if group in ('manual', 'workflow'):
                    # macOS script 的退出码不单独作为成功证据，必须同时读到本场景的最终断言标记。
                    run = subprocess.run(['/usr/bin/script', '-q', log, *argv], cwd=ROOT, env=env)
                else:
                    with log.open('xb') as stream:
                        run = subprocess.run(argv, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                                             stdout=stream, stderr=subprocess.STDOUT)
                raw = log.read_bytes()
                passed = not run.returncode and marker.encode() in raw and b'Traceback (' not in raw
                row = dict(status='pass' if passed else 'fail', exit=run.returncode, sha256=digest(log))
                report['results'][label] = row
                print(label, row['status'], flush=True)
                (output / 'summary.json').write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n')
    return int(not report['results'] or any(r['status'] != 'pass' for r in report['results'].values()))


if __name__ == '__main__':
    raise SystemExit(main())
