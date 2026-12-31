"""实签 Command 调用原生 Workflow。使用临时目录与固定的本地回环响应，模型工具只由终端人工批准。"""
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import traceback

from cli_desktop_controls import cli, data, encode, sdk
from cli_desktop_plugins import call, extension, owner
from desktop_fixture_sqlite import isolated_sqlite
from macos_pinned_dsh_profile import prepare
from macos_pinned_dsh_install import pins

if sys.platform != 'darwin' or not __debug__:
    raise SystemExit('需要 macOS 且必须启用断言')
assets, archives, originals = [Path(p).resolve(strict=True) for p in sys.argv[3:6]]
action = sys.argv[6]
assert action in ('agent-run', 'team-run', 'reject')
if action != 'reject':
    assert sys.stdin.isatty() and sys.stderr.isatty()
sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
os.umask(0o077)
tasks = ['left', 'right']
barrier = threading.Barrier(2, timeout=12)
reads, writes, errors, results, active, helpers = {}, {}, [], [], {}, set()
request = dict(meta=dict(name='audit', description='Verify two local notes'), tools='project',
               script='return await parallel([() => agent("left"), () => agent("right")])')


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def tool(name, **fields):
    return dict(role='assistant', content=None, tool_calls=[dict(id='test-'+name, type='function',
                function=dict(name=name, arguments=json.dumps(fields)))])


def decide(body):
    assert action != 'reject', '拒绝测试不应请求模型'
    assert body['model'] == 'local'
    prompt = next(m['content'] for m in reversed(body['messages']) if m['role'] == 'user')
    task, _, supplemental = prompt.partition('\n\n<dunlin-extension-context>\n')
    current = body['messages'][-1]
    tools = {entry['function']['name']: entry['function'] for entry in body.get('tools', [])}
    if task == 'workflow':
        if current['role'] == 'user':
            assert 'Checkpoint keeper:' in supplemental and 'Image tools current default provider:' in supplemental
            for suffix in ('_checkpoint','_canvas_state','_card_manage'):
                assert any(t.startswith('ext_') and t.endswith(suffix) for t in tools), suffix
            # 执行进程持有写租约，只读独立连接核对本次恢复的六个原包实例。
            with closing(isolated_sqlite.connect((root/'conversations.sqlite').as_uri()+'?mode=ro', uri=True)) as sql:
                active.update(sql.execute('SELECT package,runtime_instance FROM extension_bindings WHERE enabled=1'))
                assert not sql.execute('SELECT COUNT(*) FROM extension_faults').fetchone()[0]
                assert set(active) == {p['name'] for p in pins()} and all(active.values()), active
            assert tools['workflow']['parameters']['properties']['tools']['enum'] == ['project']
            print('PASS CLI restored', len(active), sorted(active), flush=True)
            return tool('workflow', **request)
        assert current['tool_call_id'] == 'test-workflow', current
        print('CLI workflow receipt', current['content'], flush=True)
        receipt = json.loads(current['content'])
        assert receipt['value'] == tasks and receipt['agentsStarted'] == 2
        results.append(receipt)
        return dict(role='assistant', content='Verified both local writes')
    assert task in tasks and 'read_file' in tools and 'write_file' in tools, (task, sorted(tools))
    assert not set(tools) - {'read', 'read_file', 'list_files', 'glob', 'grep',
                             'write', 'write_file', 'edit', 'patch_file'}, sorted(tools)
    path = task+'.txt'
    if current['role'] == 'user':
        return tool('read_file', path=path)
    assert current['role'] == 'tool', current
    record = json.loads(current['content'])
    if current['tool_call_id'] == 'test-read_file':
        assert record['path'] == path and record['text'] == 'old '+task
        assert record['sha256'] == digest('old '+task) and task not in reads
        reads[task] = record['sha256']
        pids = subprocess.check_output(['pgrep', '-P', str(process.pid), '-x',
                                        'dunlin-worker-guest-helper'], text=True).split()
        assert len(pids) == 1
        helpers.update(pids)
        barrier.wait()
        return tool('write_file', path=path, text='new '+task, expected_sha256=reads[task])
    assert current['tool_call_id'] == 'test-write_file' and task not in writes, current
    assert record['status'] == 'written' and record['sha256'] == digest('new '+task)
    writes[task] = record['sha256']
    assert (work/path).read_text() == 'new '+task
    return dict(role='assistant', content=task)


class Fixture(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == '/v1/chat/completions' and 'Authorization' not in self.headers
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            message = decide(body)
            reason = 'tool_calls' if 'tool_calls' in message else 'stop'
            if body.get('stream'):
                for item in message.get('tool_calls', []):
                    item['index'] = 0
                delta = encode(dict(choices=[dict(index=0, delta=message, finish_reason=None)]))
                end = encode(dict(choices=[dict(index=0, delta={}, finish_reason=reason)]))
                payload = b'data: '+delta+b'\n\ndata: '+end+b'\n\ndata: [DONE]\n\n'
                mime = 'text/event-stream'
            else:
                payload = encode(dict(choices=[dict(index=0, message=message, finish_reason=reason)]))
                mime = 'application/json'
            self.send_response(200)
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception:
            errors.append(traceback.format_exc())
            print(errors[-1], file=sys.stderr, flush=True)
            self.send_error(400)


def command(*args, code=0, body=b''):
    p = subprocess.run(argv+list(args), input=body, cwd=home, capture_output=True, timeout=20)
    assert p.returncode == code, (args, p.returncode, p.stdout[:400], p.stderr[-300:])
    return json.loads(p.stdout) if p.stdout else None


def reject():
    from cli_desktop_collab import Store
    control = Store.__new__(Store)
    control.argv, control.base = argv, home
    for verb, target in [('agent-run','workflow'), ('team-run','owned')]:
        for path in ('relative', ''):
            command('--compat-assets', path, '--revision', '1', verb, target, code=64)
        # 仅允许输入本地任务的运行确认。不会响应任何模型审批。
        result = control.tty('--compat-assets', str(home/'missing'), '--revision', '1', verb, target, code=69)
        assert 'compatibility environment' in result['text'], result
    command('--compat-assets', str(assets), 'agent-list', code=64)
    command('--compat-assets', str(assets), '--compat-assets', str(assets), 'agent-run', 'workflow', code=64)
    with closing(isolated_sqlite.connect(root/'conversations.sqlite')) as sql:
        assert sql.execute('DELETE FROM compatibility_engine_identity').rowcount == 1
        sql.commit()
    result = control.tty('--compat-assets', str(assets), '--revision', '1', 'agent-run', 'workflow', code=69)
    assert 'compatibility environment' in result['text'], result
    with owner(root) as db:
        assert call(db, 'compat.status')['enabled']
        call(db, 'extensions.assets', path=str(assets))
        attempt = extension(db, 'compat.enable', node=str(node), resumeOnly=True)
        assert attempt.get('error') == 'compatibility_saved_identity_unavailable', attempt
        call(db, 'compat.disable')
    result = control.tty('--compat-assets', str(assets), '--revision', '1', 'team-run', 'owned', code=69)
    assert 'compatibility environment' in result['text'], result
    assert command('agent-show', 'workflow')['job']['state'] == 'queued' and not errors
    print('PASS invalid arguments, missing assets, missing authorization and disabled DSH reject before dispatch')


directory = Path(__file__).resolve().parents[1]/'build'
with tempfile.TemporaryDirectory(dir=directory, prefix='wf-cli-') as temporary, \
        http.server.ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
    home = Path(temporary)/'home'
    root, work = home/'state', home/'work'
    os.environ.update(TMPDIR=temporary+'/', no_proxy='127.0.0.1', NO_PROXY='127.0.0.1')
    argv = [cli, '--desktop-data', str(root), '--json', '--identity', 'local']
    prepare(home, assets, archives, originals)
    for task in tasks:
        (work/(task+'.txt')).write_text('old '+task)
    with owner(root) as db:
        def get(op, **fields):
            return data(sdk.dc_workspace_request(db, encode(dict(op=op, **fields))))
        node = call(db, 'compat.status')['node']
        route = dict(id='m', model='local', name='macOS fixture', protocolName='chat',
                     endpoint='http://127.0.0.1:%d/v1'%server.server_port, authentication='none', maxOutput=1024)
        assert get('config.save', models=[route], providers=[], revision=0)['revision'] == 1
        get('projects.create', id='owned', name='Owned', path=str(work), model='m',
            policy='ask', context=[], instructions='')
    command('--revision', '1', '--stdin', 'agent-create', 'workflow', 'owned', 'm', body=b'workflow')
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        if action == 'reject':
            reject()
        else:
            target = 'workflow' if action == 'agent-run' else 'owned'
            with subprocess.Popen(argv+['--compat-assets', str(assets), '--revision', '1', action, target],
                                  cwd=home, stdout=subprocess.PIPE) as process:
                output = process.communicate(timeout=180)[0]
                print('Command', process.returncode, output.decode(), flush=True)
                assert process.returncode == 0 and not errors, errors
                job, = json.loads(output)['jobs']
                assert job['id'] == 'workflow' and job['state'] == 'succeeded'
            assert len(results) == 1 and len(helpers) == 1 and not barrier.broken
            assert set(reads) == set(writes) == set(tasks)
            assert not list((root/'Compatibility'/'dsh').glob('workflow.*'))
            assert all(not subprocess.run(['ps', '-p', pid, '-o', 'comm='], capture_output=True).stdout
                       for pid in helpers)
            print('PASS', action, 'guest', sorted(helpers), 'two matching read and write receipts', reads, writes)
    finally:
        server.shutdown()
        thread.join()
