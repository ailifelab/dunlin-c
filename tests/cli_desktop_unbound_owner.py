"""用真实 Command owner 和本机只读工具回合验证无目录会话的轮数暂停与继续。"""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import connect, isolated_sqlite
from desktop_knowledge_agent_hybrid import Fixture, P, S, encode
from native_schedule_knowledge import FixtureServer, call, sdk

sdk.dc_read_view.argtypes, sdk.dc_read_view.restype = [S, S], P


class Peer(Fixture):
    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.turns.append(payload)
        if self.path != '/v1/chat/completions' or self.headers.get('Authorization'):
            self.send_error(400)
            return
        first = not any(row['role'] == 'tool' for row in payload['messages'])
        if first:
            # 只读当前合成会话自己的空任务列表，不启动任务或回答审批。
            tool = dict(index=0, id='jobs-probe', type='function',
                        function=dict(name='job_list', arguments='{}'))
            message = dict(role='assistant', content=None, tool_calls=[tool])
        else:
            message = dict(role='assistant', content='Finished after pause')
        choice = dict(index=0, finish_reason='tool_calls' if first else 'stop')
        if payload.get('stream'):
            choice['delta'] = message
            data = b'data: ' + encode(dict(choices=[choice])) + b'\n\ndata: [DONE]\n\n'
            mime = 'text/event-stream'
        else:
            choice['message'] = message
            data = encode(dict(choices=[choice]))
            mime = 'application/json'
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def exercise(root, peer, cli):
    data = root / 'data'
    data.mkdir(mode=0o700)
    identity = sdk.dc_identity_open(os.fsencode(data))
    assert identity
    try:
        user, = (r for r in call(identity, sdk.dc_identity_request, 'list') if r['selected'])
    finally:
        sdk.dc_identity_close(identity)

    base = [cli, '--desktop-data', str(data)]
    env = dict(PATH=os.environ['PATH'], HOME=str(root), CFFIXED_USER_HOME=str(root),
               TMPDIR=str(root), NO_PROXY='127.0.0.1,localhost', no_proxy='127.0.0.1,localhost')

    def command(*args, code=0):
        reply = subprocess.run(base + list(args), cwd=root, env=env, stdin=subprocess.DEVNULL,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        assert reply.returncode == code, (args, reply.stderr, reply.stdout)
        value = json.loads(reply.stdout)
        return value if args[0] in ('--identity', 'actions', 'messages') else value['data']

    def binding(chat):
        return call(os.fsencode(user['directory']), sdk.dc_read_view, 'chats.workspace.get', chat=chat)

    @contextmanager
    def owner():
        proc = subprocess.Popen(base + ['owner'], cwd=root, env=env, stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            readable, _, _ = select.select([proc.stdout], [], [], 12)
            assert readable and proc.stdout.readline() == b'Desktop Command owner ready.\n'
            yield
        finally:
            if proc.poll() is None:
                proc.terminate()
            stdout, stderr = proc.communicate(timeout=12)
            assert proc.returncode == 0, (stdout, stderr)

    def settled(task, state):
        end = time.monotonic() + 15
        while time.monotonic() < end:
            record = command('status', task)
            if record['state'] not in ('queued', 'running', 'waiting_credential'):
                print(record['chat_id'], record['state'], 'requests=', len(peer.turns),
                      record.get('text', ''), flush=True)
                assert record['state'] == state and record['id'] == task, record
                return record
            time.sleep(.05)
        raise AssertionError(record)

    restored = ('restart', 'partial', 'missing', 'pending', 'mismatch')
    ordinary = ('plain', 'cancelled') + restored
    for chat in ordinary:
        created = command('--identity', user['id'], 'session-add', chat, 'Ordinary session')
        assert created['project'] == '' and created['mode'] == 'request'
    work = root / 'work'
    work.mkdir(mode=0o700)
    project = root / 'project'
    project.mkdir(mode=0o700)
    saved = command('--identity', user['id'], 'project-add', 'group', 'Group', str(project))
    created = command('--identity', user['id'], '--revision', str(saved['revision']),
                      'session-add', 'project', 'Project session', 'group')
    assert created['project'] == 'group' and created['mode'] == 'request'
    store = sdk.dc_open(os.fsencode(user['directory']))
    assert store and sdk.dc_bind_identity(store, user['id'].encode())
    try:
        workspace = sdk.dc_workspace_request
        endpoint = f'http://127.0.0.1:{peer.server_port}/v1'
        provider = dict(id='provider', routeID='route', name='Local provider', endpoint=endpoint,
                        authentication='none', protocolName='chat')
        profile = dict(id='limited', providerID='provider', name='Limited', model='wire-limited',
                       endpoint=endpoint, authentication='none', protocolName='chat', maxOutput=256,
                       contextLimit=65536, contextBudget=65536, maxRounds=1)
        config = call(store, workspace, 'config.save', revision=0, providers=[provider], models=[profile])
        for chat in ('bound', 'changed'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
        for chat in ordinary + ('bound', 'changed', 'project'):
            plan = call(store, workspace, 'chats.model.preview', chat=chat, target='limited',
                        revision=config['revision'])
            call(store, workspace, 'chats.model.apply', chat=chat, target=plan['targetID'],
                 revision=plan['configRevision'], currentID=plan['currentID'], historyHash=plan['historyHash'],
                 pendingID=plan['pendingID'], currentImagePolicy=plan['currentImagePolicy'],
                 imagePolicy=plan['imagePolicy'])
            view = call(store, workspace, 'chats.workspace.get', chat=chat)
            assert view['revision'] > 0 and view['project'] == ('group' if chat == 'project' else '')
            if chat in ordinary:
                assert not view['available'] and all(view[k] == '' for k in ('path', 'device', 'inode'))
            else:
                assert view['available'] and view['path'] == str(project if chat == 'project' else work)
            if chat == 'plain':
                print('session-add model=limited workspace=', view, flush=True)
    finally:
        sdk.dc_close(store)

    def pause(chat):
        before = len(peer.turns)
        task = command('--terminal-approval', 'followup', chat, 'follow-' + chat, 'Check ' + chat, 'ask')['id']
        record = settled(task, 'waiting_budget')
        assert record['chat_id'] == chat and record['bound_model_id'] == 'limited'
        assert record['bound_project_id'] == ('group' if chat == 'project' else '')
        assert not record['native_recovery_required']
        assert len(peer.turns) == before + 1 and peer.turns[-1]['model'] == 'wire-limited'
        assert 'job_list' in [tool['function']['name'] for tool in peer.turns[-1]['tools']]
        if sys.platform.startswith('linux') and not binding(chat)['path']:
            offered = {tool['function']['name'] for tool in peer.turns[-1]['tools']}
            assert {'job_list', 'job_status', 'job_output'} <= offered
            assert not offered.intersection({'job_start', 'job_cancel', 'shell', 'exec', 'shell_session_run'})
        action, = command('actions', chat)['actions']
        assert (action['name'], action['stage'], action['outcome']) == ('job_list', 'committed', 'completed')
        if chat == 'plain':
            print('pause: committed job_list once, run=', action['run'], flush=True)
        return chat, task, action

    def resume(paused, state='completed'):
        chat, task, action = paused
        before = len(peer.turns)
        if state == 'cancelled':
            command('cancel', task)
            assert settled(task, state)['native_recovery_required']
        else:
            args = ('continue', task, 'resume-' + chat)
            assert command(*args)['id'] == task
            record = settled(task, state)
            assert record['chat_id'] == chat and record['bound_model_id'] == 'limited'
            if state == 'completed':
                assert record['text'] == 'Finished after pause'
                assert len(peer.turns) == before + 1 and peer.turns[-1]['model'] == 'wire-limited'
                history = peer.turns[-1]['messages']
                assert [r['content'] for r in history if r['role'] == 'user'] == ['Check ' + chat]
                tool, = [t for r in history for t in r.get('tool_calls', [])]
                receipt, = [r for r in history if r['role'] == 'tool']
                assert tool['id'] == receipt['tool_call_id'] == 'jobs-probe'
                assert tool['function']['name'] == 'job_list' and json.loads(receipt['content']) == {'jobs': []}
                saved = command('messages', chat)['messages']
                assert [(m['role'], m['content']) for m in saved if m.get('content')] == [
                    ('user', 'Check ' + chat), ('assistant', 'Finished after pause')]
                if chat in ordinary:
                    assert binding(chat)['path'] == ''
            else:
                assert record['text'] == 'Native binding unavailable or needs review'
            # 已处理的请求只查回原结果，新的请求不允许复活终态任务。
            duplicate = command(*args)
            assert duplicate['id'] == task and duplicate['state'] == state
        refused = command('continue', task, 'again-' + chat, code=1)
        assert refused['error'] == 'native_review_required_or_not_budget_paused', refused
        assert command('actions', chat)['actions'] == [action]
        assert len(peer.turns) == before + (1 if state == 'completed' else 0)

    with owner():
        resume(pause('plain'))
        resume(pause('bound'))
        for chat, path in (('changed', work), ('project', project)):
            changed = pause(chat)
            path.rename(root / ('previous-' + chat))
            path.mkdir(mode=0o700)
            view = binding(chat)
            assert not view['available'] and view['path'] == str(path) and view['inode'] != str(path.stat().st_ino)
            resume(changed, 'failed')
        resume(pause('cancelled'), 'cancelled')
        paused = {chat: pause(chat) for chat in restored}

    # 仅在合成数据的写者都退出后注入故障，保持正常暂停作对照。
    database = Path(user['directory']) / 'conversations.sqlite'
    with closing(connect(database)) as db, db:
        assert db.execute("UPDATE chat_workspace_bindings SET device='123' WHERE chat='partial'").rowcount == 1
        # 打开库时会迁移补行。只在此夹具模拟补行后丢失绑定，权威视图应返回修订 0。
        db.execute("CREATE TRIGGER fixture_missing AFTER INSERT ON chat_workspace_bindings "
                   "WHEN NEW.chat='missing' BEGIN DELETE FROM chat_workspace_bindings WHERE chat=NEW.chat; END")
        assert db.execute("DELETE FROM chat_workspace_bindings WHERE chat='missing'").rowcount == 1
        # 暂停中的模型身份来自已接纳回合的快照，不能用偏好模型替代。
        snapshot = json.loads(db.execute("SELECT snapshot FROM run_records WHERE chat='mismatch'").fetchone()[0])
        assert snapshot['_public_settings']['desktop_profile_id'] == 'limited'
        snapshot['_public_settings']['desktop_profile_id'] = 'other'
        db.execute("UPDATE run_records SET snapshot=? WHERE chat='mismatch'", (json.dumps(snapshot),))
        checkpoint = json.loads(db.execute("SELECT state FROM chats WHERE id='pending'").fetchone()[0])
        assert checkpoint['active'] and 'pending' not in checkpoint
        checkpoint.update(pending='unknown-effect', pending_arguments='{}')
        db.execute("UPDATE chats SET state=? WHERE id='pending'", (json.dumps(checkpoint),))

    def read_pending():
        with closing(isolated_sqlite.connect(database.as_uri() + '?mode=ro', uri=True)) as db:
            raw, = db.execute("SELECT state FROM chats WHERE id='pending'").fetchone()
            status, = db.execute("SELECT status FROM run_records WHERE chat='pending'").fetchone()
            return json.loads(raw), status

    with owner():
        missing, partial = binding('missing'), binding('partial')
        assert missing['revision'] == 0 and not missing['available']
        assert partial['path'] == '' and partial['device'] == '123' and not partial['available']
        # macOS 启动恢复会把旧待决效果标为 AH_UNKNOWN。分开检查启动恢复和继续请求。
        recovered, status = read_pending()
        changed_keys = sorted(k for k in recovered.keys() | checkpoint.keys() if recovered.get(k) != checkpoint.get(k))
        print('pending before continue:', status, 'startup changes=', changed_keys)
        if sys.platform == 'darwin':
            assert status == 'unknown' and recovered['status'] == 5 and recovered['detail']
            assert changed_keys == ['detail', 'status'], changed_keys
            assert recovered == dict(checkpoint, status=5, detail=recovered['detail'])
        else:
            assert recovered == checkpoint
        resume(paused['restart'])
        for chat in ('partial', 'missing', 'pending', 'mismatch'):
            resume(paused[chat], 'failed')
    assert read_pending() == (recovered, status)
    print('PASS unbound and bound resume, owner restart, replaced ordinary/project paths, partial/missing binding, '
          'pending, model mismatch, cancellation, no replay')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='cli-unbound-') as directory:
        with FixtureServer(('127.0.0.1', 0), Peer) as server:
            server.turns = []
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                exercise(Path(directory).resolve(), server, str(Path(sys.argv[2]).resolve()))
            finally:
                server.shutdown()
                thread.join()
