#!/usr/bin/env python3
"""Owned, offline command checks only; never macOS client or Guest acceptance."""
import argparse
import concurrent.futures
import hashlib
import json
import pathlib
import subprocess
import time
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--report', required=True)
    parser.add_argument('--image', default='ubuntu:24.04')
    parser.add_argument('--long-seconds', type=int, default=300)
    args = parser.parse_args()
    if not 1 <= args.long_seconds <= 3600:
        parser.error('--long-seconds must be 1..3600')
    report = pathlib.Path(args.report)
    if report.exists():
        parser.error('refusing to overwrite prior evidence')
    name = 'dunlin-timeouts-' + uuid.uuid4().hex[:12]
    commands = []

    def run(command, timeout=30):
        started = time.monotonic()
        result = subprocess.run(command, capture_output=True, timeout=timeout)
        row = dict(command=command, exit=result.returncode,
                   seconds=time.monotonic() - started,
                   stdout=result.stdout.decode(errors='replace'),
                   stderr=result.stderr.decode(errors='replace'))
        commands.append(row)
        return row

    image = run(['docker', 'image', 'inspect', args.image, '--format', '{{.Id}}'])
    if image['exit']:
        raise SystemExit('existing local image required; no pull is performed')
    identity = image['stdout'].strip()
    record = dict(scope='container-only; no Dunlin runtime, native client or Guest VM acceptance',
                  guestIsolationStatus='unverified', image=identity, container=name,
                  runnerSHA256=hashlib.sha256(pathlib.Path(__file__).read_bytes()).hexdigest(),
                  cases=[], commands=commands)
    created = False
    try:
        row = run(['docker', 'run', '--pull=never', '--detach', '--name', name,
                   '--label', 'dunlin.owner=macos-timeouts-20261207', '--network', 'none',
                   '--read-only', '--cap-drop', 'ALL', '--security-opt', 'no-new-privileges',
                   '--pids-limit', '32', '--memory', '128m', '--tmpfs', '/tmp:rw,noexec,nosuid,size=8m',
                   identity, 'sleep', 'infinity'])
        if row['exit']:
            raise RuntimeError(row['stderr'])
        created = True
        def command(label, script, expected, timeout=30):
            row = run(['docker', 'exec', name, '/bin/sh', '-c', script], timeout)
            row = dict(row, case=label, status='pass' if row['exit'] == expected else 'fail')
            return row
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            long = pool.submit(command, 'normal-settlement',
                               'sleep %d; printf NORMAL_SETTLED' % args.long_seconds, 0,
                               args.long_seconds + 30)
            record['cases'].append(command('timeout',
                "timeout 1s /bin/sh -c 'printf STARTED; exec sleep 30'", 124))
            proc = subprocess.Popen(['docker', 'exec', name, '/bin/sh', '-c',
                'echo $$ > /tmp/cancel.pid; printf CANCEL_STARTED; exec sleep 30'],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            deadline = time.monotonic() + 10
            while True:
                pid = run(['docker', 'exec', name, 'cat', '/tmp/cancel.pid'])
                if pid['exit'] == 0:
                    break
                if time.monotonic() >= deadline:
                    raise RuntimeError('cancel target did not start')
                time.sleep(.1)
            killed = run(['docker', 'exec', name, '/bin/kill', '-TERM', pid['stdout'].strip()])
            out, err = proc.communicate(timeout=10)
            record['cases'].append(dict(case='cancel', exit=proc.returncode,
                command=['docker', 'exec', name, '<exact cancellation command in runner>'],
                stdout=out.decode(), stderr=err.decode(),
                status='pass' if killed['exit'] == 0 and proc.returncode == 143 else 'fail'))
            record['cases'].append(command('exit-code', 'printf EXIT_23; exit 23', 23))
            bounded = run(['docker', 'exec', name, '/bin/sh', '-c',
                           "head -c 16384 /dev/zero | tr '\\000' x"])
            data = bounded['stdout'].encode()
            # The producer is finite and fully drained; only the bounded receipt is retained.
            bounded['stdout'] = '<finite producer drained; see bounded receipt>'
            record['cases'].append(dict(case='output-truncation', exit=bounded['exit'],
                producedBytes=len(data), retainedBytes=min(1024, len(data)), capBytes=1024,
                stdout=data[:1024].decode(), truncated=len(data) > 1024,
                producedSHA256=hashlib.sha256(data).hexdigest(),
                status='pass' if bounded['exit'] == 0 and len(data) == 16384 else 'fail'))
            normal = long.result()
            if normal['stdout'] != 'NORMAL_SETTLED':
                normal['status'] = 'fail'
            record['cases'].append(normal)
    except Exception as error:
        record['error'] = str(error)
    finally:
        if created:
            cleanup = run(['docker', 'rm', '--force', name])
            record['cleanupExit'] = cleanup['exit']
        report.parent.mkdir(parents=True, exist_ok=True)
        record['status'] = 'pass' if (len(record['cases']) == 5 and
            all(x['status'] == 'pass' for x in record['cases']) and
            record.get('cleanupExit') == 0 and 'error' not in record) else 'fail'
        report.write_text(json.dumps(record, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(dict(status=record['status'], report=str(report))))
    return 0 if record['status'] == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
