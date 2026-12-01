"""Native desktop admission and unsigned-helper rejection using a loopback model."""
from contextlib import closing
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import re
import sqlite3
import sys
import tempfile
import threading


def main():
    lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
    ptr, string = C.c_void_p, C.c_char_p
    event_type = C.CFUNCTYPE(None, ptr, string, string)
    approve_type = C.CFUNCTYPE(C.c_int, ptr, string, string)
    cancel_type = C.CFUNCTYPE(C.c_int, ptr)

    class Hooks(C.Structure):
        _fields_ = [('user', ptr), ('event', event_type), ('approve', approve_type),
                    ('cancelled', cancel_type)]

    for name, args, result in (
        ('dc_open', [string], ptr),
        ('dc_close', [ptr], None),
        ('dc_open_agent_worker', [ptr], ptr),
        ('dc_configure_workspace_guest', [ptr, string], C.c_int),
        ('dc_add_chat', [ptr, string, string, string], C.c_int),
        ('dc_run', [ptr, string, string, string, C.POINTER(Hooks)], ptr),
        ('dc_free', [ptr], None),
    ):
        call = getattr(lib, name)
        call.argtypes, call.restype = args, result

    proposal = None
    delivered = []

    class Model(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            if request['messages'][-1]['role'] == 'tool':
                delivered.append(request['messages'][-1]['content'])
                message = dict(role='assistant', content='fixture settled')
            else:
                tool, args = proposal
                message = dict(role='assistant', content=None, tool_calls=[
                    dict(id='guest-fixture-call', type='function',
                         function=dict(name=tool, arguments=json.dumps(args)))])
            body = json.dumps(dict(choices=[dict(message=message,
                finish_reason='stop' if message['content'] else 'tool_calls')])).encode()
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as server, \
            tempfile.TemporaryDirectory(prefix='dunlin-native-guest-') as tmp:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        root = Path(tmp).resolve()
        state, template, workspace = (root / name for name in ('state', 'template', 'work'))
        for directory in (state, template, workspace):
            directory.mkdir(mode=0o700)
        tasks = state / 'workspace-guest' / 'tasks'
        (workspace / 'source.txt').write_text('fixture source')
        owner = lib.dc_open(os.fsencode(state))
        worker = None
        try:
            assert owner
            assert not lib.dc_configure_workspace_guest(owner, os.fsencode(template))
            assert not tasks.exists()
            marker = template / 'installed'
            marker.write_text('fixture marker')
            marker.chmod(0o660)
            assert not lib.dc_configure_workspace_guest(owner, os.fsencode(template))
            marker.chmod(0o644)
            assert lib.dc_configure_workspace_guest(owner, os.fsencode(template))
            assert not lib.dc_configure_workspace_guest(owner, os.fsencode(template))
            worker = lib.dc_open_agent_worker(owner)
            assert worker
            config = json.dumps(dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',
                model='fixture', protocol='chat', stream=False, max_tokens=256,
                desktop_tools='ask', max_rounds=8)).encode()

            def run(chat, tool, args, allow=True, stop=False, store=owner):
                nonlocal proposal
                chat_id = chat.encode()
                assert lib.dc_add_chat(owner, chat_id, chat_id, os.fsencode(workspace))
                proposal = tool, args
                delivered.clear()
                approvals, checkpoints = [], []
                interrupted = False

                @approve_type
                def approve(_, name, proposed):
                    actual = name.decode(), json.loads(proposed)
                    approvals.append(actual)
                    return int(allow and actual == (tool, args))

                @event_type
                def event(_, name, payload):
                    nonlocal interrupted
                    if name != b'tool.pre_execute':
                        return
                    with closing(sqlite3.connect(state / 'conversations.sqlite')) as db:
                        raw, = db.execute('SELECT state FROM chats WHERE id=?', (chat,)).fetchone()
                    checkpoints.append((json.loads(raw), sorted(p.name for p in tasks.iterdir())))
                    interrupted = stop

                @cancel_type
                def cancelled(_):
                    return int(interrupted)

                hooks = Hooks(None, event, approve, cancelled)
                result = lib.dc_run(store, chat_id, config, b'Exercise project tools', C.byref(hooks))
                assert result
                try:
                    reply = json.loads(C.string_at(result))
                finally:
                    lib.dc_free(result)
                print(chat, reply['status'], delivered)
                return reply['status'], approvals, checkpoints

            shell = dict(command='printf forbidden > escaped.txt')
            status, approvals, checkpoints = run('deny', 'shell', shell, allow=False)
            assert status == 'denied' and approvals == [('shell', shell)] and not checkpoints
            assert not list(tasks.iterdir())

            status, approvals, checkpoints = run('cancel', 'shell', shell, stop=True)
            assert status == 'cancelled' and approvals == [('shell', shell)] and len(checkpoints) == 1
            assert checkpoints[0][0]['pending'] == 'guest-fixture-call'
            assert not list(tasks.iterdir())

            with sqlite3.connect(state / 'conversations.sqlite') as db:
                db.execute("""CREATE TRIGGER block_pending BEFORE UPDATE OF state ON chats
                    WHEN NEW.id = 'write-failure' AND json_extract(NEW.state, '$.pending_operation') IS NOT NULL
                    BEGIN SELECT RAISE(ABORT, 'fixture rejected checkpoint'); END""")
            status, approvals, checkpoints = run('write-failure', 'shell', shell)
            assert status == 'failed' and approvals == [('shell', shell)] and not checkpoints
            assert not list(tasks.iterdir())

            # The test host is Python, outside the signed app. The actual
            # launcher rejects it after reserving the exact checkpointed ID.
            literal = dict(executable='/bin/sh', argv=['-c', 'printf forbidden > escaped.txt'])
            status, approvals, checkpoints = run('worker', 'exec', literal, store=worker)
            assert approvals == [('exec', literal)] and len(checkpoints) == 1
            checkpoint, before = checkpoints[0]
            operation = checkpoint['pending_operation']
            assert re.fullmatch('[0-9a-f]{64}', operation)
            assert json.loads(checkpoint['pending_arguments']) == literal
            assert before == [] and list(tasks.iterdir()) == [tasks / operation]
            assert not list((tasks / operation).iterdir())
            assert status == 'failed'
            assert not (workspace / 'escaped.txt').exists()

            status, approvals, checkpoints = run('shell', 'shell', shell)
            assert status == 'failed' and approvals == [('shell', shell)] and len(checkpoints) == 1
            shell_operation = checkpoints[0][0]['pending_operation']
            assert re.fullmatch('[0-9a-f]{64}', shell_operation) and shell_operation != operation
            assert checkpoints[0][1] == [operation]
            reservations = sorted([operation, shell_operation])
            assert sorted(p.name for p in tasks.iterdir()) == reservations
            assert not (workspace / 'escaped.txt').exists()

            status, approvals, _ = run('read', 'read_file', dict(path='source.txt'))
            assert status == 'completed' and not approvals
            assert delivered and 'fixture source' in delivered[-1]
            assert sorted(p.name for p in tasks.iterdir()) == reservations

            (workspace / 'Package.swift').write_text('// Fixture, never compiled')
            xcode = dict(executable='/usr/bin/xcodebuild', argv=['-unsupported-guest-test-option'])
            status, approvals, _ = run('xcode', 'exec', xcode)
            assert status == 'denied' and approvals == [('exec', xcode)]
            assert sorted(p.name for p in tasks.iterdir()) == reservations

            literal_xcode = dict(executable='/usr/bin/xcodebuild',
                                 argv=['-scheme', 'Fixture', '-derivedDataPath', './Built'])
            status, approvals, checkpoints = run('xcode-deny', 'exec', literal_xcode, allow=False)
            assert status == 'denied' and approvals == [('exec', literal_xcode)] and not checkpoints
            status, approvals, checkpoints = run('xcode-cancel', 'exec', literal_xcode, stop=True)
            assert status == 'cancelled' and approvals == [('exec', literal_xcode)]
            assert len(checkpoints) == 1 and sorted(p.name for p in tasks.iterdir()) == reservations

            redirected = dict(command='xcodebuild -scheme Fixture -derivedDataPath LogBuilt > ./build.log')
            status, approvals, checkpoints = run('xcode-log-deny', 'shell', redirected, allow=False)
            assert status == 'denied' and approvals == [('shell', redirected)] and not checkpoints
            status, approvals, checkpoints = run('xcode-log-cancel', 'shell', redirected, stop=True)
            assert status == 'cancelled' and approvals == [('shell', redirected)] and len(checkpoints) == 1
            assert sorted(p.name for p in tasks.iterdir()) == reservations

            for chat, tool, requested in (
                ('xcode-build', 'exec', literal_xcode),
                ('xcode-shell', 'shell', dict(command='xcodebuild -scheme Fixture -derivedDataPath ShellBuilt')),
                ('xcode-product', 'shell', dict(command='xcodebuild -scheme Fixture -derivedDataPath ProductBuilt && ./ProductBuilt/Build/Products/Debug/Fixture')),
                ('xcode-log', 'shell', redirected),
                ('xcode-log-product', 'shell', dict(command='xcodebuild -scheme Fixture -derivedDataPath LogProduct > merged.log 2>&1 && ./LogProduct/Build/Products/Debug/Fixture')),
                ('xcode-log-query', 'shell', dict(command='xcodebuild -scheme Fixture -showdestinations > query.log 2>&1')),
                ('xcode-query', 'exec', dict(executable='/usr/bin/xcodebuild',
                                            argv=['-scheme', 'Fixture', '-showdestinations'])),
            ):
                status, approvals, checkpoints = run(chat, tool, requested, store=worker)
                assert status == 'failed' and approvals == [(tool, requested)] and len(checkpoints) == 1
                checkpoint, before = checkpoints[0]
                operation = checkpoint['pending_operation']
                assert json.loads(checkpoint['pending_arguments']) == requested and operation not in reservations
                assert before == reservations
                reservations = sorted([*reservations, operation])
                assert sorted(p.name for p in tasks.iterdir()) == reservations
                assert not list((tasks / operation).iterdir())
                assert not any((workspace / name).exists() for name in ('Built', 'ShellBuilt', 'ProductBuilt', 'LogBuilt', 'LogProduct', 'build.log', 'merged.log', 'query.log', '.swiftpm'))

            invalid_target = dict(executable='/usr/bin/xcodebuild',
                                  argv=['-scheme', 'Fixture', '-derivedDataPath', '../outside'])
            status, approvals, _ = run('xcode-outside', 'exec', invalid_target)
            assert status == 'denied' and approvals == [('exec', invalid_target)]
            invalid_product = dict(command='xcodebuild -scheme Fixture -derivedDataPath Built '
                                           '&& ./Other/Build/Products/Debug/Fixture')
            status, approvals, _ = run('xcode-product-outside', 'shell', invalid_product)
            assert status == 'denied' and approvals == [('shell', invalid_product)]
            for chat, command in (
                ('xcode-log-foreign-path', 'xcodebuild -scheme Fixture > sub/log.log'),
                ('xcode-log-collision', 'xcodebuild -scheme Fixture -derivedDataPath Same.log > same.log'),
                ('xcode-log-bad-syntax', 'xcodebuild -scheme Fixture >> append.log'),
            ):
                status, approvals, _ = run(chat, 'shell', dict(command=command))
                assert status == 'denied' and approvals == [('shell', dict(command=command))]
            assert sorted(p.name for p in tasks.iterdir()) == reservations

            background = dict(command='printf forbidden > background-escaped.txt',
                              foreground_wait_ms=2000)
            status, approvals, checkpoints = run('background-denied', 'job_start', background, allow=False)
            assert status == 'denied' and approvals == [('job_start', background)] and not checkpoints
            status, approvals, checkpoints = run('background-cancelled', 'job_start', background, stop=True)
            assert status == 'cancelled' and approvals == [('job_start', background)] and len(checkpoints) == 1
            assert sorted(p.name for p in tasks.iterdir()) == reservations

            status, approvals, checkpoints = run('background-guest', 'job_start', background, store=worker)
            assert status == 'completed' and approvals == [('job_start', background)] and len(checkpoints) == 1
            job = json.loads(delivered[-1])
            assert job['state'] == 'failed' and job['next_offset'] == 0 and 'exit_code' not in job, job
            assert checkpoints[0][1] == reservations
            reservations = sorted([*reservations, job['job_id']])
            assert sorted(p.name for p in tasks.iterdir()) == reservations
            assert not list((tasks / job['job_id']).iterdir())
            assert not (workspace / 'background-escaped.txt').exists()

            lib.dc_close(worker)
            worker = None
            lib.dc_close(owner)
            owner = lib.dc_open(os.fsencode(state))
            assert owner
            status, approvals, _ = run('background-no-guest', 'job_start', background, store=owner)
            assert status == 'denied' and approvals == [('job_start', background)]
            with sqlite3.connect(state / 'conversations.sqlite') as db:
                assert db.execute('SELECT scope,id FROM process_jobs').fetchall() == [
                    ('background-guest', job['job_id'])]
            assert sorted(p.name for p in tasks.iterdir()) == reservations
            assert not (workspace / 'background-escaped.txt').exists()
            print('PASS: durable background job dispatch and missing guest refusal without host execution')
        finally:
            if worker:
                lib.dc_close(worker)
            if owner:
                lib.dc_close(owner)
            server.shutdown()
            thread.join()


if __name__ == '__main__':
    main()
