"""Standalone Command approval and real helper dispatch on macOS."""
import json
import os
from pathlib import Path
import pty
import re
import subprocess
import sys
import tempfile
import threading

import mock_model
from model_e2e import Case, finish_terminal, read_until


PROPOSALS = {
    'pwd': ('shell', {'command': 'pwd -P'}),
    'lookup': ('shell', {'command': 'command -v sh'}),
    'which': ('exec', {'executable': '/usr/bin/which', 'argv': ['sh']}),
    'missing': ('shell', {'command': 'which dunlin-nonexistent-fixture'}),
    'date': ('shell', {'command': 'date -u'}),
    'syntax': ('shell', {'command': 'pwd; printf fixture > escaped.txt'}),
    'path-lookup': ('shell', {'command': 'which /bin/sh'}),
    'shell': ('shell', {'command': 'printf fixture > escaped.txt'}),
    'exec': ('exec', {'executable': '/bin/sh', 'argv': ['-c', 'printf fixture > escaped.txt']}),
    'xcode': ('exec', {'executable': '/usr/bin/xcodebuild', 'argv': ['-scheme', 'Fixture', '-showdestinations']}),
    'query': ('shell', {'command': 'xcodebuild -scheme Fixture -showdestinations > query.log'}),
    'merged': ('shell', {'command': 'xcodebuild -scheme Fixture -derivedDataPath Output > merged.log 2>&1'}),
    'read': ('read_file', {'path': 'source.txt'}),
    'write': ('write_file', {'path': 'direct.txt', 'text': 'fixture'}),
}


def completion(request):
    last = request['messages'][-1]
    if last['role'] == 'tool':
        return last['content']
    name, args = PROPOSALS[last['content']]
    return [mock_model.call('guest-fixture-call', name, args)]


def approved_turn(case, options, prompt, session, answer, resume=False):
    master, slave = pty.openpty()
    action = 'resume' if resume else 'chat'
    process = subprocess.Popen(
        case.cmd(options + [action] + ([prompt] if resume else []), session, events=True),
        stdin=slave, stderr=slave, stdout=subprocess.PIPE, env=case.env)
    os.close(slave)
    try:
        if not resume:
            read_until(master, b'> ')
            os.write(master, prompt.encode() + b'\n')
        proposal = read_until(master, b'Type yes to allow once: ')
        name, args = PROPOSALS[prompt]
        assert f'Approval required for tool {name} with exactly these arguments?'.encode() in proposal, proposal
        approved_json, = (line for line in proposal.splitlines() if line.lstrip().startswith(b'{'))
        assert json.loads(approved_json) == args, proposal
        os.write(master, answer + b'\n')
        if not resume:
            read_until(master, b'> ')
            os.write(master, b'/q\n')
        output, _ = finish_terminal(process, master)
        case.server.assert_healthy()
        rows = [json.loads(line) for line in output.splitlines()]
        assert rows and 'status' in rows[-1], rows
        return rows
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)


def exercise(case, template, signed):
    state = case.root / 'state'
    state.mkdir(mode=0o700)
    tasks = state / 'workspace-guest' / 'tasks'
    options = ['--workspace-guest', str(template), str(state)]
    case.configure(enabled_tools=['shell', 'exec', 'read_file', 'write_file'], tool_timeout_ms=5000,
                   task_timeout_ms=20000)
    (case.work / 'Package.swift').write_text('// synthetic package, never built on host')
    (case.work / 'source.txt').write_text('fixture source')
    requests = len(case.server.prompts)
    proc = subprocess.run(case.cmd(['--workspace-guest', 'relative', str(state), 'run', 'shell']),
                          capture_output=True, env=case.env, timeout=5)
    assert proc.returncode == 64 and len(case.server.prompts) == requests and not tasks.exists(), proc
    case.work.chmod(0o700)
    nested_state = case.work / 'guest-state'
    nested_template = case.work / 'guest-template'
    nested_state.mkdir(mode=0o700)
    nested_template.mkdir(mode=0o700)
    marker = nested_template / 'installed'
    marker.write_text('fixture installed marker')
    marker.chmod(0o600)
    workspace_alias = case.root / 'workspace-alias'
    workspace_alias.symlink_to(case.work, target_is_directory=True)
    for invalid in ([str(case.work), str(state)], [str(template), str(case.work)],
                    [str(template), str(nested_state)], [str(template), str(case.root)],
                    [str(template), str(workspace_alias / nested_state.name)],
                    [str(nested_template), str(state)]):
        reply = case.execute(['--workspace-guest'] + invalid + ['run', 'shell'], 64)
        assert 'guest requires' in reply['text'], reply
        assert len(case.server.prompts) == requests and not tasks.exists()
        assert all(not (path / 'workspace-guest').exists()
                   for path in (state, case.work, nested_state, case.root))
    print('PASS overlapping private guest directories rejected before opening state or requesting the model', flush=True)
    marker.unlink()
    nested_template.rmdir()
    nested_state.rmdir()
    workspace_alias.unlink()

    unconfigured = approved_turn(case, [], 'shell', 'no-guest', b'yes')
    print('unconfigured', unconfigured[-1], flush=True)
    assert unconfigured[-1]['status'] in ('denied', 'failed') and not tasks.exists()
    for guest_options in ([], options):
        assert case.execute(guest_options + ['run', 'pwd'])['text'] == f'exit_code=0\n{case.work}\n'
        assert case.execute(guest_options + ['run', 'lookup'])['text'] == 'exit_code=0\n/bin/sh\n'
        assert case.execute(guest_options + ['run', 'which'])['text'] == '/bin/sh\n'
        missing = case.execute(guest_options + ['run', 'missing'])
        assert missing['text'] == 'exit_code=1\n', missing
    for prompt in ('date', 'syntax', 'path-lookup'):
        assert case.execute(options + ['run', prompt], 3)['status'] == 'denied'
    print('PASS native pwd and fixed-system lookups; other commands require approval', flush=True)
    assert case.execute(options + ['run', 'shell'], 3)['status'] == 'denied'
    denied = approved_turn(case, options, 'shell', 'denied', b'no')
    assert denied[-1]['status'] == 'denied' and not list(tasks.iterdir())

    assert 'fixture source' in case.execute(options + ['run', 'read'])['text']
    written = approved_turn(case, options, 'write', 'write', b'yes')
    assert written[-1]['status'] == 'completed' and (case.work / 'direct.txt').read_text() == 'fixture'
    assert not list(tasks.iterdir())

    for prompt in ('shell', 'exec', 'xcode', 'query', 'merged'):
        before = set(tasks.iterdir())
        rows = approved_turn(case, options, prompt, prompt, b'yes', resume=prompt == 'exec')
        print(prompt, rows[-1], flush=True)
        operation, = set(tasks.iterdir()) - before
        assert re.fullmatch('[0-9a-f]{64}', operation.name)
        assert not (case.work / 'escaped.txt').exists()
        assert not (case.work / 'query.log').exists()
        assert not (case.work / 'merged.log').exists()
        output = case.work / 'Output'
        if signed and prompt == 'merged':
            assert output.is_dir() and not list(output.iterdir())
        else:
            assert not output.exists()
        if signed:
            checkpoint = json.loads((case.root / 'sessions' / (prompt + '.json')).read_text())
            assert rows[-1]['status'] == 'unknown', rows
            assert checkpoint['pending_operation'] == operation.name
            assert json.loads(checkpoint['pending_arguments']) == PROPOSALS[prompt][1]
            command = (operation / 'job/input/command').read_bytes()
            assert command[:4] == b'DWQ\x01' and command.endswith(b'\0')
            job = command[4:20]
            receipt = (tasks.parent / 'journal' / ('start-' + operation.name)).read_bytes()
            assert receipt in (b'DGO\x01' + job, b'DGO\x01' + job + b'I'), receipt.hex()
            argv = command[20:-1].decode().split('\0')
            tool, args = PROPOSALS[prompt]
            if prompt in ('shell', 'exec'):
                expected = ['/bin/sh', '-c', args['command']] if tool == 'shell' else [args['executable'], *args['argv']]
                assert argv == expected, argv
            else:
                assert argv[:2] == ['/bin/sh', '-c'] and 'exec' in argv[2]
                tail = ['dunlin-xcode', '/Volumes/DunlinWorkspace']
                if prompt != 'xcode':
                    tail.append('--dunlin-log-stdout' if prompt == 'query' else '--dunlin-log-both')
                tail.extend(['-scheme', 'Fixture'])
                tail.extend(['-destination', 'platform=macOS'] if prompt == 'merged' else ['-showdestinations'])
                assert argv[3:] == tail, argv[3:]
                assert '-derivedDataPath "$work/artifacts"' in argv[2]
            print('retained', prompt, operation.name, receipt.hex(),
                  argv[3:] if prompt in ('xcode', 'query', 'merged') else argv, flush=True)
            count = len(case.server.prompts)
            assert case.execute(options + ['resume'], 5, session=prompt)['status'] == 'unknown'
            assert len(case.server.prompts) == count
            assert set(tasks.iterdir()) == before | {operation}
        else:
            assert rows[-1]['status'] == 'failed' and not list(operation.iterdir()), rows
    print('PASS configured CLI approval, direct file tools, process routing and refusal without host execution')


if __name__ == '__main__':
    mock_model.completion = completion
    server = mock_model.MockServer(bearer='command-guest-fixture')
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        with tempfile.TemporaryDirectory() as directory:
            case = Case(sys.argv[1], Path(directory).resolve(), server)
            signed = len(sys.argv) == 3
            template = Path(sys.argv[2]).resolve(strict=True) if signed else case.root / 'template'
            if not signed:
                template.mkdir(mode=0o700)
                (template / 'installed').write_text('synthetic unsigned marker')
            exercise(case, template, signed)
    finally:
        server.shutdown()
        thread.join()
        server.server_close()
