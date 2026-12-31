"""独立命令行只验证无执行器时的行为。"""
import json
import os
import pty
import subprocess
import sys
import tempfile
import threading

from intent_progress import natural_progress, read_to
from mock_model import MockServer
from model_e2e import Case, finish_terminal


def check(case, prompt, command, call_id, *, term=None, no_color=False):
    env = case.env.copy()
    session = prompt
    if term:
        session += '-' + term + ('-plain' if no_color else '')
        env['TERM'] = term
        if no_color:
            env['NO_COLOR'] = '1'
        else:
            env.pop('NO_COLOR', None)
    args = [case.exe, '--config', str(case.cfg), '--session', session, '--events']
    if prompt == 'progress-long':
        args += ['--permissions', 'strict']
    master, slave = pty.openpty()
    with tempfile.TemporaryFile() as output:
        child = subprocess.Popen(args + ['chat'], stdin=slave, stderr=slave,
                                 stdout=output, env=env)
        os.close(slave)
        try:
            read_to(master, b'> ')
            os.write(master, prompt.encode() + b'\n')
            proposal = read_to(master, b'Type yes to allow once: ')
            line, = [line for line in proposal.splitlines() if line.startswith(b'{')]
            assert json.loads(line) == {'command': command}, proposal
            os.write(master, b'yes\n')
            terminal = read_to(master, b'> ')
            assert '执行 · '.encode() not in terminal and b'completed' not in terminal, terminal
            if term == 'dumb':
                assert b'\x1b[2K' not in terminal
            os.write(master, b'/q\n')
            finish_terminal(child, master, timeout=8)
            assert child.returncode == 0
            output.seek(0)
            rows = [json.loads(line) for line in output]
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
            os.close(master)

    state = json.loads((case.root / 'sessions' / (session + '.json')).read_text())
    tools = [m for m in state['messages'] if m['role'] == 'tool']
    assert tools[-1]['tool_call_id'] == call_id
    assert tools[-1]['content'].startswith('macOS workspace execution requires an authenticated local executor')
    assert [r['data'] for r in rows if r.get('event') == 'tool.execution_failed'] == [call_id]
    assert rows[-1]['status'] == 'failed', rows
    assert rows[-1]['text'] == tools[-1]['content']
    assert state['messages'][-1] == tools[-1]
    assert not state.get('active') and not state.get('pending_operation')
    assert [r['data'] for r in rows if r.get('event') == 'turn.end'] == ['failed']
    assert not any(r.get('event') == 'exec.progress' for r in rows)
    assert not (case.work / 'ui-finished').exists()
    if prompt == 'ui-probe-cycle':
        assert [m['tool_call_id'] for m in tools] == ['id-probe0', 'id-probe2', call_id]
        assert tools[0]['content'] == 'exit_code=0\n/bin/sh\n'
        assert 'already succeeded' in tools[1]['content']
        assert [r['data'] for r in rows if r.get('event') == 'tool.start'] == ['id-probe0', call_id]
    else:
        assert len(tools) == 1
    print('PASS', prompt, 'paired refusal without process output or workspace effects')


def check_progress(case):
    check(case, 'progress-long', 'sleep 11; printf observed', 'id-progress')


def check_ui(case):
    check(case, 'ui-probe-cycle', 'printf progressed; :', 'id-continue')
    for term, plain in [(None, False), ('xterm-256color', False), ('xterm-256color', True), ('dumb', False)]:
        check(case, 'ui-stages',
              "printf 'phase-one\\n'; sleep 1; printf 'phase-two\\n' >&2; sleep 2; printf done > ui-finished",
              'id-stages', term=term, no_color=plain)


if __name__ == '__main__':
    assert sys.platform == 'darwin'
    with tempfile.TemporaryDirectory() as tmp:
        state = os.path.join(tmp, "state")
        retired = subprocess.run([os.path.abspath(sys.argv[1]), "--workspace-guest", tmp, state, "chat"],
                                 cwd=tmp, capture_output=True, input=b"", timeout=5)
        assert retired.returncode == 64 and b"--workspace-guest" not in retired.stderr + retired.stdout
        assert not os.listdir(tmp)
        print("PASS retired CLI option rejected before initialization")
    server = MockServer(bearer='isolated-no-guest')
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        with tempfile.TemporaryDirectory() as root:
            case = Case(sys.argv[1], root, server)
            case.configure(enabled_tools=['shell'], tool_timeout_ms=20000, task_timeout_ms=40000)
            check_progress(case)
            check_ui(case)
            rows = case.run('progress-model', events=True)
            assert any(r.get('event') == 'model.progress' for r in rows)
            assert rows[-1]['status'] == 'completed' and rows[-1]['text'] == 'waited'
            print('PASS model wait heartbeat independent of process admission')
            natural_progress(case)
    finally:
        server.shutdown()
        thread.join()
        server.server_close()
        server.assert_healthy()
