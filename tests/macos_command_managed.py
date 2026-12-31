"""真实签名 Command 的受管委派。只在终端逐次确认固定动作，没有自动批准入口。"""
import ctypes as C
from contextlib import closing
import json
from pathlib import Path
import subprocess
import sys
import threading
import time

from cli_desktop_plugins import call, owner
from desktop_fixture_sqlite import isolated_sqlite
from macos_command_product import answer, digest, project, sdk, tool
from macos_pinned_dsh_profile import verify_originals


PACKAGE = 'dsh-image-gen'
BRANCHES = ['LOCAL-LEFT', 'CANVAS-RIGHT']
LEAVES = ['TEXT-LEFT', 'TEXT-RIGHT']
READ = 'cat local.txt'
WRITE = 'printf stage > queued.txt; /bin/sleep 4; printf final > queued.txt; printf one >> once.txt'
FILES = {'read_file', 'read', 'list_files', 'glob', 'grep', 'write_file', 'patch_file', 'write', 'edit'}


def install(case, assets, archives, originals):
    node, all_packages = verify_originals(assets, archives, originals)
    path = dict(all_packages)[PACKAGE]
    assert path.name == PACKAGE + '-0.11.0'
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    with owner(case.state) as db:
        assert sdk.dc_bind_identity(db, b'local')
        call(db, 'extensions.assets', path=str(assets))
        assert call(db, 'compat.detect', node=str(node))['action'] == 'reuse'
        assert call(db, 'compat.enable', node=str(node))['healthy']
        row, = call(db, 'extensions.import', path=str(path))
        assert not row['enabled'] and row['package'] == PACKAGE and row['version'] == '0.11.0+dunlin.3'
        ref = {k:row[k] for k in ('source', 'package', 'version')}
        active, = call(db, 'extensions.bind', **ref, enabled=True, acceptHostPermissions=True)
        assert active['active']
        client, = call(db, 'extensions.clients')
        assert client['package'] == PACKAGE and client['instance']
        # 工具目录记录完整的插件身份前缀，原生菜单使用的短命令不能直接用于模型调用审计。
        declared = call(db, 'extensions.tools')
        model_action, = [r for r in declared if r['command'].endswith(':tool:canvas_state')]
        assert model_action['package'] == PACKAGE and model_action['digest'] == client['digest']
        method = model_action['command']
        assert method == model_action['plugin'] + ':tool:canvas_state'
        print('PIN', ref, client['digest'], 'initial', client['instance'], 'method', method, flush=True)
        assert call(db, 'extensions.quiesce')['closed'] == 1
    return client['instance'], method, 'ext_' + client['digest'][:20] + '_'


def run(case, assets, archives, originals, mode):
    assert sys.stdin.isatty() and sys.stderr.isatty()
    first_instance, method, prefix = install(case, assets, archives, originals)
    root = 'exercise-' + mode
    command = ['--compat-assets', str(assets), '--revision', '1', 'agent-run', root]
    scope = 'project' if mode == 'project' else 'managed'
    # 单独 cat 可走内置的有限读取。要求签名执行器也在同一次暂存写入里实际读取已有文件。
    write = WRITE + '; /bin/cat local.txt' if mode == 'managed' else WRITE
    left, right = BRANCHES
    user = 'Run two isolated tasks ' + mode
    case.call('--revision', '1', '--stdin', 'agent-create', root, 'project', 'model', body=user.encode())
    if mode == 'unknown':
        # 只在本次新建的临时资料上模拟结算写入失败。真实插件仍须收到调用，不能伪造返回。
        with closing(isolated_sqlite.connect(case.state/'conversations.sqlite')) as db, db:
            db.execute("""CREATE TRIGGER owned_canvas_fault BEFORE UPDATE OF status ON extension_calls
                WHEN OLD.package='dsh-image-gen' AND OLD.method LIKE '%:tool:canvas_state'
                    AND OLD.status='running' AND NEW.status='reported'
                BEGIN SELECT RAISE(ABORT,'fixture cannot persist the reply'); END""")
        print('FAULT enabled after real plugin response, before reported receipt commit')
    (case.work / 'local.txt').write_text('verified')
    (case.work / 'queued.txt').write_text('before')
    start = threading.Barrier(2, timeout=40)
    ready = threading.Barrier(2, timeout=80)
    nested = threading.Barrier(2, timeout=80)
    observed, reply, receipts, steps = {}, [], {}, []

    def respond(messages, tools):
        last = messages[-1]
        name = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
        name = name.partition('\n\n<dunlin-extension-context>\n')[0]
        stamp = time.monotonic_ns()
        ident = last.get('tool_call_id', '')
        print('REQUEST', stamp, name, last['role'], ident, sorted(tools) if not ident else '', flush=True)
        if ident:
            assert ident not in receipts and last['role'] == 'tool'
            receipts[ident] = last['content']
            print('RECEIPT', ident, last['content'][:1100], flush=True)
        if name == user:
            if not ident:
                assert 'managed' in tools['delegate_parallel']['parameters']['properties']['tools']['enum']
                observed['canvas'], = [key for key in tools if key.startswith('ext_') and key.endswith('_canvas_state')]
                assert observed['canvas'] == prefix + 'canvas_state'
                instance, = case.query('SELECT runtime_instance FROM extension_bindings WHERE package=? AND enabled=1',
                                       PACKAGE)
                assert instance[0] and instance[0] != first_instance
                observed['instance'] = instance[0]
                print('RESTORED', observed, flush=True)
                return tool('pair', 'delegate_parallel', tasks=BRANCHES, tools=scope)
            assert ident == 'pair'
            reply.extend(json.loads(last['content']))
            assert len(reply) == 2 and all(item['status'] != 'unknown' for item in reply)
            return answer('已核对逐项工具回执。')
        if name in LEAVES:
            assert not tools and name not in steps
            steps.append(name)
            if mode in ('managed', 'shell'):
                nested.wait()
            return answer('RESULT-' + name)
        assert name in BRANCHES and not {'host_exec', 'ssh_exec', 'exec', 'workflow', 'delegate_parallel'} & tools.keys()
        target = BRANCHES.index(name)
        canvas = observed['canvas']
        assert 'read_file' in tools and 'write_file' in tools
        for key in tools:
            assert key in FILES or (scope == 'managed' and
                (key in ('shell', 'delegate_agent') or key.startswith(prefix))), key
        if not ident:
            assert name not in steps
            steps.append(name)
            start.wait()
            if mode == 'project':
                assert not {'shell', canvas, 'delegate_agent'} & tools.keys()
                assert not any(k.startswith('ext_') for k in tools)
                return (tool('no-shell', 'shell', command='printf forbidden > forbidden.txt')
                        if name == left else tool('no-plugin', canvas))
            assert {'shell', 'delegate_agent', canvas} <= tools.keys(), sorted(tools)
            assert set(tools['delegate_agent']['parameters']['properties']) == {'task'}
            if mode == 'unknown':
                if name == right:
                    return tool('canvas', canvas)
                until = time.monotonic() + 80
                while time.monotonic() < until:
                    if case.query("SELECT id FROM extension_calls WHERE method=? AND status='unknown'", method):
                        print('FAULT observed, now request a conflicting read', flush=True)
                        return tool('after-unknown', 'read_file', path='local.txt')
                    time.sleep(.15)
                raise AssertionError('没有观察到原版插件的未知回执')
            if mode in ('managed', 'shell'):
                return tool('local-read', 'shell', command=READ) if name == left else tool('canvas', canvas)
            if mode == 'failure' and name == left:
                return 400
            return tool('leaf-' + str(target), 'delegate_agent', task=LEAVES[target])
        if mode == 'project':
            assert ident in ('no-shell', 'no-plugin') and last['content'].startswith('Tool not executed.')
            return answer('权限范围外，未执行。')
        if ident in ('local-read', 'canvas'):
            if ident == 'local-read':
                data = json.loads(last['content'])
                assert name == left and data['output'] == 'verified' and not data['exit_code']
            else:
                data = json.loads(last['content'])
                assert name == right and data.get('content') and not data.get('isError')
                assert data['value']['connected'] is False and data['value']['nodeCount'] == 0
                assert data['value']['selectionCount'] == 0 and data['value']['hasSelectionImage'] is False
                assert data['value']['digest'] == data['content'][0]['text'] and 'canvas' in data['value']['digest'].lower()
            ready.wait()
            if name == left:
                return tool('sandbox-write', 'shell', command=write)
            # 观察本次签名执行器的私有暂存内容；发起读取时真实文件仍为旧版。
            until = time.monotonic() + 80
            while time.monotonic() < until:
                candidates = (case.state/'workspace-guest/tasks').glob('*/job/stage/queued.txt')
                if any(p.is_file() and p.read_text() == 'stage' for p in candidates):
                    assert (case.work/'queued.txt').read_text() == 'before'
                    observed['submitted'] = time.monotonic_ns()
                    print('STAGED', observed['submitted'], 'stage=stage project=before', flush=True)
                    return (tool('queued-read', 'shell', command='cat queued.txt') if mode == 'shell' else
                            tool('queued-read', 'read_file', path='queued.txt'))
                time.sleep(.02)
            raise AssertionError('签名助手没有进入真实暂存阶段')
        if ident in ('sandbox-write', 'queued-read'):
            if ident == 'sandbox-write':
                assert name == left and last['content'].startswith('exit_code=0')
                assert '/job/stage' in last['content']
                if mode == 'managed':
                    assert 'verified' in last['content']
                observed['settled'] = stamp
            else:
                data = json.loads(last['content'])
                assert name == right
                if mode == 'shell':
                    assert data['output'] == 'final' and data['exit_code'] == 0
                else:
                    assert data['text'] == 'final' and data['sha256'] == digest('final')
                observed['received'] = stamp
            assert (case.work/'queued.txt').read_text() == 'final' and (case.work/'once.txt').read_text() == 'one'
            return tool('leaf-' + str(target), 'delegate_agent', task=LEAVES[target])
        assert ident == 'leaf-' + str(target)
        result = json.loads(last['content'])
        assert result['status'] == 'completed' and result['text'] == 'RESULT-' + LEAVES[target]
        return answer('VERIFIED-' + name)

    case.respond = respond
    result = subprocess.run([*case.argv, *command], cwd=case.base, stdout=subprocess.PIPE, timeout=300)
    print('JOB', result.returncode, result.stdout.decode()[:1200])
    print('OBSERVED', observed, 'VISITS', steps)
    jobs = case.query('SELECT id,task,chat,parent,state,generation FROM agent_jobs ORDER BY seq')
    records = case.query('SELECT id,chat,call_id,name,stage,outcome,grant_id,wait_ms,execution_ms,committed_ms '
                         'FROM tool_records ORDER BY id')
    calls = case.query("SELECT c.id,c.package,c.method,c.status,s.chat,s.instance FROM extension_calls c "
                       "LEFT JOIN extension_native_scopes s ON s.call=c.id WHERE c.method LIKE '%tool:%'")
    print('JOBS', jobs, 'RECORDS', records, 'PLUGIN', calls, flush=True)
    grants = []
    for _, task, chat, *_ in jobs:
        rows = case.read('grants.list', chat=chat)
        print('GRANTS', task, rows, flush=True)
        grants.extend(rows)
    assert not start.broken and not case.reviews
    assert not case.errors
    if mode == 'unknown':
        assert result.returncode and b'unknown' in result.stdout and not reply
        assert len(calls) == 1 and calls[0][1:4] == (PACKAGE, method, 'unknown')
        # committed 也可表示取消回执已落库，必须核对 outcome，不能把持久化等同于执行成功。
        assert len(case.requests) == 3 and len(grants) == 2
        assert {r[2]: r[4:6] for r in records} == {
            'pair': ('unknown', None), 'canvas': ('unknown', None), 'after-unknown': ('committed', 'cancelled')}
        assert not any(r[6] for r in records if r[2] == 'after-unknown')
        assert all(g['allowed'] and g['execution']['stage'] == 'unknown' for g in grants)
        assert {r[1]: r[4] for r in jobs} == {user: 'failed', left: 'cancelled', right: 'failed'}
        assert not (case.work/'once.txt').exists() and (case.work/'queued.txt').read_text() == 'before'
        for _ in range(2):
            saved = case.call('agent-show', root)['job']
            print('REOPEN', saved, flush=True)
            assert saved['state'] == 'failed' and saved['outcome'] == 'unknown'
            assert case.query("SELECT id,status FROM extension_calls WHERE method=?", method) == [(calls[0][0], 'unknown')]
            assert len(case.requests) == 3 and not (case.work/'once.txt').exists()
            assert case.query("SELECT call_id,stage,outcome FROM tool_records ORDER BY id") == [
                (r[2], r[4], r[5]) for r in records]
        print('PASS managed Command unknown, pending work stopped, no replay on two reopens')
        return
    assert result.returncode == 0 and len(reply) == 2
    expected = dict(managed=['completed']*2, shell=['completed']*2, project=['completed']*2,
                    deny=['denied', 'completed'], failure=['failed', 'completed'])[mode]
    assert [item['status'] for item in reply] == expected
    assert all(item[4] in ('succeeded', 'failed', 'cancelled') for item in jobs)
    ids = {row[1]: row[0] for row in jobs}
    chats = {row[1]: row[2] for row in jobs}
    assert [item['child'] for item in reply] == [ids[name] for name in BRANCHES]
    assert len(grants) == len({g['id'] for g in grants})
    by_id = {r[0]: r for r in records}
    for grant in grants:
        assert digest(grant['arguments']) == grant['argsHash']
        r = by_id[grant['execution']['recordID']]
        assert r[1] == grant['chat'] and r[3] == grant['tool'] and r[6] == grant['id']
        assert r[4] == grant['execution']['stage']
    assert len([r for r in records if r[6]]) == len(grants)
    delegated, = [g for g in grants if g['tool'] == 'delegate_parallel']
    assert delegated['chat'] == chats[user] and delegated['allowed']
    assert json.loads(delegated['arguments']) == dict(tasks=BRANCHES, tools=scope)
    if mode in ('managed', 'shell'):
        assert not ready.broken and not nested.broken and set(steps) == set(BRANCHES + LEAVES)
        assert 3e9 <= observed['received'] - observed['submitted'] < 30e9
        assert len(calls) == 1 and calls[0][1:4] == (PACKAGE, method, 'reported')
        assert calls[0][-2:] == (chats[right], observed['instance'])
        assert (case.work/'once.txt').read_text() == 'one'
        assert len(grants) == 5 and len(records) == 7 and all(g['allowed'] for g in grants)
        shell, = [g for g in grants if g['tool'] == 'shell']
        assert json.loads(shell['arguments']) == dict(command=write) and shell['chat'] == chats[left]
        plug, = [g for g in grants if g['tool'] == observed['canvas']]
        assert json.loads(plug['arguments']) == {} and plug['chat'] == chats[right]
        assert plug['origin']['package'] == PACKAGE and plug['origin']['capability'] == 'canvas_state'
        assert all(r[4:6] == ('committed', 'completed') for r in records)
        assert next(r for r in records if r[2] == 'queued-read')[8] > 2000
        for target, leaf in enumerate(LEAVES):
            branch = BRANCHES[target]
            grant, = [g for g in grants if g['tool'] == 'delegate_agent' and g['chat'] == chats[branch]]
            assert json.loads(grant['arguments']) == dict(task=leaf)
            assert next(r for r in jobs if r[1] == leaf)[3] == ids[branch]
            assert json.loads(receipts[f'leaf-{target}'])['child'] == ids[leaf]

        def identity():
            return [(p.stat().st_ino, p.stat().st_mtime_ns, digest(p.read_text()))
                    for p in (case.work/'once.txt', case.work/'queued.txt')]

        saved = identity()
        for _ in range(2):
            reopened = case.call('agent-show', root)['job']
            assert reopened['state'] == 'succeeded' and len(case.requests) == 12
            assert case.query("SELECT id,status FROM extension_calls WHERE method=?", method) == [
                (calls[0][0], 'reported')]
            print('REOPEN', reopened['state'], 'files', identity(), flush=True)
            assert identity() == saved
    else:
        assert not calls and not (case.work/'forbidden.txt').exists()
        if mode == 'project':
            assert len(grants) == 1 and len(records) == 3
            assert all(r[4] == 'not_executed' for r in records if r[2].startswith('no-'))
        else:
            assert set(steps) == set(BRANCHES + [LEAVES[1]]) and len(jobs) == 4
            assert next(j for j in jobs if j[1] == LEAVES[1])[3] == ids[right]
            assert len(grants) == (3 if mode == 'deny' else 2)
            for grant in grants:
                if grant['tool'] == 'delegate_agent':
                    task = json.loads(grant['arguments'])['task']
                    assert grant['chat'] == chats[BRANCHES[LEAVES.index(task)]]
                    assert grant['allowed'] == (task == LEAVES[1])
    assert not case.query("SELECT id FROM agent_jobs WHERE state IN ('running','waiting','queued','unknown')")
    print('PASS managed Command', mode, 'jobs', len(jobs), 'tools', len(records), 'grants', len(grants))


if __name__ == '__main__':
    assert len(sys.argv) == 7 and sys.argv[6] in ('managed', 'shell', 'project', 'deny', 'failure', 'unknown')
    with project('managed') as session:
        run(session, *(Path(arg).resolve(strict=True) for arg in sys.argv[3:6]), sys.argv[6])
