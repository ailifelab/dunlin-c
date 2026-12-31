"""Real CLI/child process heartbeat, with only the model HTTP boundary replaced."""
import json
import os
import pty
import re
import select
import subprocess
import sys
import tempfile
import threading
import time
from model_e2e import Case, finish_terminal
from mock_model import MockServer


def read_to(fd, marker, timeout=20):
    data=bytearray()
    deadline=time.monotonic()+timeout
    while marker not in data:
        assert time.monotonic()<deadline, bytes(data)
        if select.select([fd],[],[],0.1)[0]:
            data.extend(os.read(fd,65536))
    return bytes(data)



def natural_progress(case):
    """Observe the running CLI, including the interval before any model token."""
    master, slave = pty.openpty()
    cmd = [case.exe, '--config', str(case.cfg), '--permissions', 'strict', 'chat']
    proc = subprocess.Popen(cmd, stdin=slave, stderr=slave, stdout=subprocess.PIPE,
                            env=dict(case.env, TERM='xterm-256color', NO_COLOR='1'))
    os.close(slave)
    try:
        read_to(master, b'> ')
        refused = b''
        if sys.platform == 'darwin':
            os.write(master, b'progress-long\n')
            proposal = read_to(master, b'Type yes to allow once: ')
            assert b'Approval required for tool shell with exactly these arguments?' in proposal
            line, = [line for line in proposal.splitlines() if line.lstrip().startswith(b'{')]
            assert json.loads(line) == {'command': 'sleep 11; printf observed'}, proposal
            os.write(master, b'yes\n')
            refused = read_to(master, b'> ')
            assert b'macOS workspace execution requires an authenticated local executor' in refused, refused

        os.write(master, b'progress-model\n')
        first = read_to(master, '思考 · 0s'.encode())
        assert not select.select([proc.stdout], [], [], 0)[0], first
        waiting = first + read_to(master, b'> ')
        os.write(master, b'/q\n')
        output, _ = finish_terminal(proc, master, timeout=8)
        assert proc.returncode == 0 and output.strip() == b'waited', (output, waiting)
        assert '执行 · '.encode() not in refused and b'$ sleep' not in refused, (refused, waiting)
        frames = re.findall('思考 · ([0-9]+)s'.encode(), waiting)
        assert len(frames) >= 2 and frames[0] == b'0' and int(frames[-1]) >= 5, waiting
        assert waiting.index('思考'.encode()) < waiting.index('答复'.encode())
        assert b'\x1b[2K' in waiting and b'\x1b[0m' not in waiting
        print('PASS natural model wait before first token, elapsed seconds', frames)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)


def exercise(case, events, options=()):
    master,slave=pty.openpty()
    command=[case.exe,*options,'--config',str(case.cfg),'--permissions','strict']
    if events: command+=['--events']
    command+=['--session','heartbeat-events' if events else 'heartbeat-natural','chat']
    process=subprocess.Popen(command,stdin=slave,stderr=slave,stdout=subprocess.PIPE,env=case.env)
    os.close(slave)
    try:
        read_to(master,b'> ')
        os.write(master,b'progress-long\n')
        proposal=read_to(master,b'Type yes to allow once: ')
        assert b'sleep 11; printf observed' in proposal
        os.write(master,b'yes\n')
        terminal=read_to(master,b'> ')
        os.write(master,b'/q\n')
        output,_=finish_terminal(process,master,timeout=8)
        assert process.returncode==0,(output,terminal)
        if events:
            rows=[json.loads(line) for line in output.splitlines()]
            ticks=[r['data'] for r in rows if r.get('event')=='exec.progress']
            assert len(ticks)==2,ticks
            assert 'output_bytes=0' in ticks[0],ticks
            assert rows[-1]['status']=='completed' and rows[-1]['text']=='observed',rows
        else:
            assert '[执行中]'.encode() not in terminal and b'completed' in terminal and b'observed' in terminal,terminal
            assert b'observed' in output,output
        case.server.assert_healthy()
    finally:
        if process.poll() is None: process.kill();process.wait()
        os.close(master)


def installation_guard(case, options=()):
    for target,version,probe,retry in [('node','v20.fixture','printf probe','model.proposal_retry'),
                                       ('wget','v1.fixture','printf present','tool.required_retry')]:
        case.configure(enabled_tools=['shell'])
        executable=case.work/target
        executable.write_text("#!/bin/sh\nprintf '%s\\n' '"+version+"'\n")
        executable.chmod(0o700)
        session='intent-'+target
        assert case.run('帮我安装wget（回归前文）',session=session)['text']=='ready'
        master,slave=pty.openpty()
        process=subprocess.Popen(case.cmd([*options,'chat'],session=session,events=True),
                                 stdin=slave,stderr=slave,stdout=subprocess.PIPE,env=case.env)
        os.close(slave)
        try:
            read_to(master,b'> ')
            original='那'+target+'呢？'
            os.write(master,(original+'\n').encode())
            first=read_to(master,b'Type yes to allow once: ')
            if options:
                line, = [line for line in first.splitlines() if line.startswith(b'{')]
                assert json.loads(line) == {'command': probe}, first
                os.write(master,b'yes\n')
                first=read_to(master,b'Type yes to allow once: ')
            # Otherwise trusted literal printf must not request review.
            # The workspace executable is untrusted even with --version, and
            # must still stop for approval after the prerequisite observation.
            assert ('./'+target+' --version').encode() in first,first
            assert probe.encode() not in first,first
            os.write(master,b'yes\n')
            read_to(master,b'> ')
            os.write(master,b'/q\n')
            output,_=finish_terminal(process,master,timeout=8)
            rows=[json.loads(line) for line in output.splitlines()]
            assert rows[-1]['status']=='completed' and rows[-1]['text']=='verified',rows
            assert sum(row.get('event')=='tool.start' for row in rows)==2,rows
            assert any(row.get('event')=='exec.result' and row.get('data')=='exit_code=0\n'+probe[len('printf '):] for row in rows),rows
            assert sum(row.get('event')==retry for row in rows)==1,rows
            state=json.loads((case.root/('sessions/'+session+'.json')).read_text())
            assert [m['content'] for m in state['messages'] if m['role']=='user']==['帮我安装wget（回归前文）',original]
        finally:
            if process.poll() is None:
                process.kill();process.wait()
            os.close(master)
    assert case.run('帮我安装wget（回归前文）',session='intent-budget')['text']=='ready'
    case.configure(enabled_tools=['shell'],max_message_bytes=128)
    rows=case.run('那node呢？',4,session='intent-budget',events=True)
    assert rows[-1]['status']=='budget' and not any(r.get('event')=='tool.start' for r in rows),rows
    print('PASS installation intent, repeat rejection before execution, original user text and projection budgets')


if __name__=='__main__':
    server=MockServer(bearer='isolated-heartbeat-fixture')
    worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    try:
        with tempfile.TemporaryDirectory() as directory:
            case=Case(sys.argv[1],directory,server)
            case.configure(enabled_tools=['shell'],tool_timeout_ms=15000,task_timeout_ms=30000)
            assert len(sys.argv)==2
            options=[]
            standalone = sys.platform == 'darwin' and not options
            if standalone:
                from mac_command_no_guest import check_progress
                check_progress(case)
            else:
                exercise(case,True,options);exercise(case,False,options)
            rows=case.run('progress-model',events=True)
            assert any(row.get('event')=='model.progress' for row in rows),rows
            assert rows[-1]['status']=='completed' and rows[-1]['text']=='waited',rows
            natural_progress(case)
            if standalone:
                from mac_model_e2e import installation_intent
                installation_intent(case)
                print('PASS standalone Mac denies process execution and preserves model progress')
            else:
                installation_guard(case,options)
                print('PASS silent child emits two five-second heartbeats in events; natural CLI renders command completion, model wait heartbeat; exact final output preserved')
    finally:
        server.shutdown();worker.join();server.server_close();server.assert_healthy()
