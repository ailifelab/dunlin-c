"""Standalone Darwin Command. The process-capable suite runs on Linux."""
import json
import os
import pty
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

import model_e2e as suite
from mock_model import MockServer


def unavailable(case, rows, call_id):
    final = rows[-1]
    assert final['status'] == 'failed', rows
    assert final['text'].startswith('macOS workspace execution requires an authenticated local executor'), final
    assert [r['data'] for r in rows if r.get('event') == 'tool.execution_failed'] == [call_id]
    assert not any(r.get('event') == 'exec.progress' for r in rows)
    state = json.loads((case.root / 'sessions' / (final['session'] + '.json')).read_text())
    assert not state.get('active') and not state.get('pending_operation')
    last = state['messages'][-1]
    assert last['role'] == 'tool' and last['tool_call_id'] == call_id and last['content'] == final['text']
    assert not (case.work / 'marker').exists()
    return state['messages']


def literal(case):
    unavailable(case, case.run('exec', 1, events=True), 'id-0')


def approved(case, prompt, session, proposals):
    master, slave = pty.openpty()
    proc = subprocess.Popen(case.cmd(['chat'], session, events=True), stdin=slave,
                            stdout=subprocess.PIPE, stderr=slave, env=case.env)
    os.close(slave)
    try:
        suite.read_until(master, b'> ')
        os.write(master, prompt.encode() + b'\n')
        for name, args in proposals:
            question = suite.read_until(master, b'Type yes to allow once: ')
            assert ('Approval required for tool ' + name + ' with exactly these arguments?').encode() in question
            line, = [line for line in question.splitlines() if line.startswith(b'{')]
            assert json.loads(line) == args, question
            os.write(master, b'yes\n')
        suite.read_until(master, b'> ')
        os.write(master, b'/q\n')
        output, _ = suite.finish_terminal(proc, master)
        assert proc.returncode == 0
        case.server.assert_healthy()
        return [json.loads(line) for line in output.splitlines()]
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)


def commands(case):
    case.permission_mode = 'read-only'
    case.configure(enabled_tools=['shell', 'exec', 'write_file'])
    unavailable(case, case.run('ui-date', 1, events=True), 'id-ui-date')
    literal(case)
    curl = 'ui-curl ' + case.server_url.replace('/v1', '/cli-read')
    unavailable(case, case.run(curl, 1, events=True), 'id-ui-curl')
    for action in ('help', '--help', '-h'):
        assert 'Chat commands' in case.execute([action])['help']
    assert case.run('ui-write-denied', 3)['status'] == 'denied'
    assert not (case.work/'ui-denied.txt').exists()
    rows = approved(case, 'ui-filequoted', 'basename', [
        ('write_file', {'path': 'ui-quoted.py', 'text': 'plain'})])
    assert rows[-1]['status'] == 'completed'
    assert (case.work/'ui-quoted.py').read_text() == 'plain'
    assert not (case.work/'"ui-quoted.py"').exists()
    case.permission_mode = 'strict'
    assert case.run('shell-error', 3)['status'] == 'denied'
    rows = approved(case, 'shell-error', 'shell-error', [
        ('shell', {'command': 'printf observed-error >&2; exit 201'})])
    unavailable(case, rows, 'id-0')
    print('PASS native file correction and exact approval, unavailable date, curl, exec and shell')


def no_repair(case):
    case.configure(enabled_tools=['shell', 'write_file'])
    script = case.work/'repaired.sh'
    script.write_text('exit 17')
    for family, modes, command in [
            ('command-fix-', ('ok', 'prose', 'twice', 'recover', 'deny', 'extra'), '"printf original"'),
            ('exec-file-repair-', ('ok', 'deny-fix', 'deny-run', 'twice'), 'sh repaired.sh 50')]:
        for mode in modes:
            prompt = family + mode
            before = len(case.server.prompts)
            rows = approved(case, prompt, prompt, [('shell', {'command': command})])
            unavailable(case, rows, 'id-broken')
            assert case.server.prompts[before:] == [prompt]
            assert script.read_text() == 'exit 17'
            assert not (case.work/'command-repair-output').exists()
            assert not (case.work/'command-repair-unwanted').exists()
    print('PASS missing executor cannot trigger model repair, script overwrite or retry')


def installation_intent(case):
    case.permission_mode = 'read-only'
    case.configure(enabled_tools=['shell'])
    previous = '帮我安装wget（回归前文）'
    for target, call_id in [('node', 'id-first-probe'), ('wget', 'id-lookup')]:
        session = 'intent-' + target
        assert case.run(previous, session=session)['text'] == 'ready'
        prompt = '那' + target + '呢？'
        rows = case.run(prompt, 1, session=session, events=True)
        messages = unavailable(case, rows, call_id)
        assert [m['content'] for m in messages if m['role'] == 'user'] == [previous, prompt]
        assert [r['data'] for r in rows if r.get('event') == 'tool.start'] == [call_id]
    assert case.run(previous, session='intent-budget')['text'] == 'ready'
    case.configure(enabled_tools=['shell'], max_message_bytes=128)
    rows = case.run('那node呢？', 4, session='intent-budget', events=True)
    assert rows[-1]['status'] == 'budget' and not any(r.get('event') == 'tool.start' for r in rows)
    case.permission_mode = 'strict'
    print('PASS installation context and original input retained, no fabricated prerequisite')


def saved_proposal(case):
    case.configure(omlx_chat_template='test-template')
    assert case.run('template-override')['text'] == 'template forwarded'
    source = "printf '%s\\n' \"$@\""
    save = ('write_file', {'path': 'parameterized.sh', 'text': source})
    run = ('shell', {'command': 'sh parameterized.sh 50 25 123454321 12345678987654321'})
    for name in ('proposal-ok', 'proposal-during-args', 'proposal-after-args', 'proposal-window'):
        window = dict(max_messages=8, system_prompt='window policy', tool_result_prompt='window guidance')
        case.configure(enabled_tools=['write_file', 'shell'], stream=True, max_tokens=256,
                       enable_thinking=False, **(window if name == 'proposal-window' else {}))
        if name == 'proposal-window':
            for n in range(3):
                case.run('old-' + str(n), session=name)
        rows = approved(case, name, name, [save, run])
        messages = unavailable(case, rows, 'id-run')
        assert sum(r.get('event') == 'model.proposal_retry' for r in rows) == 1
        starts = [r['data'] for r in rows if r.get('event') == 'tool.start']
        assert starts == ['id-fixed-save' if name.endswith('-args') else 'id-save', 'id-run']
        assert (case.work/'parameterized.sh').read_text() == save[1]['text']
        if name == 'proposal-window':
            assert len(messages) > 8 and any(r.get('event') == 'context.trimmed' for r in rows)
    print('PASS proposal correction saves once, trimmed context retains journal and exact execution refusal')


def interrupted_process_cases(case):
    case.configure()
    command = {'executable': '/bin/sh', 'argv': ['-c', 'echo launch >> marker; exec /bin/sleep 20']}
    for prompt, ids in [('compact-parallel-crash', ['id-0', 'id-1', 'id-2']), ('crash_tool', ['id-0'])]:
        rows = approved(case, prompt, prompt, [('exec', command)])
        messages = unavailable(case, rows, ids[-1])
        assert [m['tool_call_id'] for m in messages if m['role'] == 'tool'] == ids
        assert [r['data'] for r in rows if r.get('event') == 'tool.start'] == ids
    print('PASS ordered parallel reads and approved execution refusal without a launched child')


def run(case):
    suite.basics(case)
    suite.fresh_sessions(case)
    commands(case)
    no_repair(case)
    installation_intent(case)
    saved_proposal(case)
    suite.turn_boundary(case)
    suite.dynamic_rounds(case)
    suite.chat_utf8(case)
    suite.chat_budget(case)
    suite.chat_exit(case)
    suite.image_turn(case)
    suite.argument_repair(case)
    suite.required_tools(case)
    suite.errors(case, literal)
    suite.tls_failure(case)
    suite.compact_parallel(case)
    interrupted_process_cases(case)
    suite.model_recovery(case)
    print('PASS native CLI cancellation, exclusive writer, killed model request, resume and approved file write')


if __name__ == '__main__':
    assert sys.platform == 'darwin' and len(sys.argv) == 2
    server = MockServer(bearer='isolated-native-model')
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        with tempfile.TemporaryDirectory() as root:
            run(suite.Case(sys.argv[1], Path(root).resolve(), server))
    finally:
        server.shutdown()
        worker.join()
        server.server_close()
        server.assert_healthy()
