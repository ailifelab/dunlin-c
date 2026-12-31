"""Live Command owner opt-in, exact loopback wire and cancellation before model delivery."""
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_knowledge_agent_hybrid import Fixture, encode
from native_schedule_knowledge import FixtureServer, call, sdk


class Peer(Fixture):
    def do_POST(self):
        if self.path == '/v1/embeddings' and self.server.hold:
            self.rfile.read(int(self.headers['Content-Length']))
            self.server.held.set()
            self.server.release.wait(30)
            return
        if self.path == '/v1/embeddings':
            return Fixture.do_POST(self)
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.turns.append(payload)
        history = payload['messages']
        start = max(i for i, row in enumerate(history) if row['role'] == 'user')
        prompt = history[start]['content']
        message, finish = dict(role='assistant', content='Owned reply'), 'stop'
        if prompt.startswith('Continue checking the beacon'):
            receipts = [row for row in history[start:] if row['role'] == 'tool']
            assert all('OWNED_READ_ONLY_SOURCE' in row['content'] for row in receipts)
            if len(receipts) < 16:
                tool = dict(index=0, id=f'owned-read-{len(receipts)}', type='function',
                            function=dict(name='shell', arguments='{"command":"printf OWNED_READ_ONLY_SOURCE"}'))
                message = dict(role='assistant', content=None, tool_calls=[tool])
                finish = 'tool_calls'
        choice = dict(index=0, finish_reason=finish)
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


def exercise(root, peer, cli, mode):
    data, work = root / 'data', root / 'work'
    data.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    (work / 'source.txt').write_text('OWNED_READ_ONLY_SOURCE')
    identity = sdk.dc_identity_open(os.fsencode(data))
    assert identity
    owner, = (row for row in call(identity, sdk.dc_identity_request, 'list') if row['selected'])
    sdk.dc_identity_close(identity)
    directory = Path(owner['directory'])
    store = sdk.dc_open(os.fsencode(directory))
    assert store and sdk.dc_bind_identity(store, owner['id'].encode())
    vector = sdk.dc_knowledge_vector_call
    workspace = sdk.dc_workspace_request
    try:
        endpoint = f'http://127.0.0.1:{peer.server_port}/v1'
        provider = dict(id='provider', routeID='route', name='Owned provider',
                        endpoint=endpoint, authentication='none', protocolName='chat')
        profile = dict(id='profile', providerID='provider', name='Owned model',
                       endpoint=endpoint, model='wire', authentication='none', protocolName='chat',
                       maxOutput=256, contextLimit=65536, contextBudget=8192)
        profiles = [profile]
        if mode == 'enabled':
            # 普通对话保留原 8192 配额。带工具的提醒和长回合需要容纳工具定义与已提交回执。
            # 仅预算用例显式限制轮数。默认回合应连续完成第 17 次模型请求。
            tools = dict(profile, id='open', name='Owned tools', model='wire-open', contextBudget=65536)
            profiles.extend([tools, dict(tools, id='limited', name='Owned limited', model='wire-limited',
                                         maxRounds=16)])
        call(store, workspace, 'config.save', revision=0, providers=[provider], models=profiles)
        config = call(store, vector, 'local.configure', enabled=True, port=peer.server_port, ipv6=False,
                      wireModel='owned-embeddings', requiresBearer=mode in ('protected', 'vault'),
                      version='r1', dimensions=2)
        if mode == 'vault':
            subprocess.run([os.environ['DUNLIN_TEST_EMBEDDING_VAULT_SEEDER'], str(directory), config['model']],
                           check=True, timeout=10)
        for name, text, coefficients in (
            ('semantic', '航灯照亮海港。', [1, 0]),
            ('lexical', 'The beacon lights the way.', [0, 1]),
        ):
            call(store, sdk.dc_knowledge_call, 'knowledge.add', id=name, name=name, scope='global',
                 scopeID='', text=text)
            job = call(store, vector, 'next')
            call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficients)
        if mode == 'enabled':
            call(store, workspace, 'projects.create', id='project', name='Owned project',
                 path=str(work), model='profile', policy='ask', instructions='', context=[])
            assert sdk.dc_add_chat(store, b'due-chat', b'Due', os.fsencode(work))
            call(store, workspace, 'chats.update', id='due-chat', field='model', value='open')
            call(store, workspace, 'schedule.create', chat='due-chat', title='check',
                 prompt='Inspect the beacon', timing=dict(kind='after', seconds=1))
    finally:
        sdk.dc_close(store)

    env = dict(os.environ, NO_PROXY='127.0.0.1,localhost')
    if mode != 'vault':
        env.pop('DBUS_SESSION_BUS_ADDRESS', None)
    base = [cli, '--desktop-data', str(data)]

    def command(*args):
        reply = subprocess.run(base + list(args), env=env, cwd=str(root), stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, timeout=10)
        assert reply.returncode == 0, (args, reply.stderr, reply.stdout)
        return json.loads(reply.stdout)['data']

    def until(check):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            assert process.poll() is None
            value = check()
            if value:
                return value
            time.sleep(.05)
        raise AssertionError('Command owner fixture timed out')

    def settled(task, budget=False):
        def status():
            record = command('status', task)
            terminal = ('completed', 'cancelled', 'failed', 'unknown')
            return record if record['state'] in terminal or (budget and record['state'] == 'waiting_budget') else None
        return until(status)

    flag = ['--local-knowledge'] if mode != 'disabled' else []
    process = subprocess.Popen(base + flag + ['owner'], env=env, cwd=str(root), stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE)
    try:
        readable, _, _ = select.select([process.stdout], [], [], 12)
        assert readable and process.stdout.readline() == b'Desktop Command owner ready.\n'
        wrong = subprocess.run(base + ['--local-knowledge', 'catalog'], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5)
        assert wrong.returncode != 0

        prompt = 'Check the beacon'
        task = command('start', 'route', 'wire', 'owned-request', prompt)['id']
        assert settled(task)['state'] == 'completed'
        followup = 'Review the beacon'
        if mode == 'enabled':
            follow = command('followup', task, 'owned-followup', followup)['id']
            assert settled(follow)['state'] == 'completed'
            reminder = '[Scheduled reminder] check\nInspect the beacon'
            until(lambda: len(peer.turns) == 3)
            assert {item[1]['input'] for item in peer.embeddings} == {prompt, followup, reminder}
            assert all(auth is None for auth, _ in peer.embeddings)
            expected = {'semantic:chunk:0', 'lexical:chunk:0'}
        elif mode == 'vault':
            assert len(peer.turns) == 1
            assert peer.embeddings == [('Bearer owned-test-embedding-key', dict(
                model='owned-embeddings', input=prompt, encoding_format='float'))]
            expected = {'semantic:chunk:0', 'lexical:chunk:0'}
        else:
            assert not peer.embeddings and len(peer.turns) == 1
            expected = set() if mode == 'disabled' else {'lexical:chunk:0'}
        for turn in peer.turns:
            user = [entry['content'] for entry in turn['messages'] if entry['role'] == 'user'][-1]
            refs = json.loads(user.splitlines()[-1])['references'] if expected else []
            assert {ref['id'] for ref in refs} == expected
            assert 'queryBinding' not in user
            if not expected:
                assert user == prompt

        if mode == 'enabled':
            before = len(peer.turns)
            continuation = 'Continue checking the beacon'
            paused = command('--terminal-approval', 'start', 'route', 'wire-limited', 'owned-budget',
                             continuation, 'project')['id']
            assert settled(paused, budget=True)['state'] == 'waiting_budget'
            assert len(peer.turns) == before + 16
            assert len(peer.embeddings) == 4 and peer.embeddings[-1][1]['input'] == continuation
            assert command('continue', paused, 'owned-resume')['id'] == paused
            assert settled(paused)['state'] == 'completed'
            assert len(peer.turns) == before + 17 and len(peer.embeddings) == 4
            resumed = [row['content'] for row in peer.turns[-1]['messages'] if row['role'] == 'user'][-1]
            assert {ref['id'] for ref in json.loads(resumed.splitlines()[-1])['references']} == expected
            assert all(item['model'] == 'wire-limited' for item in peer.turns[before:])
            expected_calls = [f'owned-read-{index}' for index in range(16)]
            assert [row['tool_call_id'] for row in peer.turns[-1]['messages']
                    if row['role'] == 'tool'] == expected_calls

            before = len(peer.turns)
            unbounded = command('--terminal-approval', 'start', 'route', 'wire-open', 'owned-open',
                                continuation, 'project')['id']
            assert settled(unbounded, budget=True)['state'] == 'completed'
            assert len(peer.turns) == before + 17 and len(peer.embeddings) == 5
            assert peer.embeddings[-1][1]['input'] == continuation
            assert all(item['model'] == 'wire-open' for item in peer.turns[before:])
            assert [row['tool_call_id'] for row in peer.turns[-1]['messages']
                    if row['role'] == 'tool'] == expected_calls
            print('PASS explicit 16-round pause and one continuation, default 17-round completion, no replay')

            before = len(peer.turns)
            peer.hold = True
            stopped = command('start', 'route', 'wire', 'owned-stopped', 'Stop the beacon')['id']
            assert peer.held.wait(8)
            command('cancel', stopped)
            assert settled(stopped)['state'] == 'cancelled'
            peer.release.set()
            assert len(peer.turns) == before
            with isolated_sqlite.connect(directory / 'conversations.sqlite') as db:
                state, = db.execute('SELECT state FROM chats WHERE id=?', (stopped,)).fetchone()
            assert state is None, 'cancelled preflight created a chat checkpoint'
        print(f'PASS Command owner {mode}: correct prompt, retrieval, and dispatch authority')
    finally:
        peer.release.set()
        if process.poll() is None:
            process.terminate()
        stdout, stderr = process.communicate(timeout=12)
        assert process.returncode == 0, (stdout, stderr)


if __name__ == '__main__':
    modes = ('vault',) if os.environ.get('DUNLIN_TEST_EMBEDDING_VAULT_SEEDER') else ('disabled', 'enabled', 'protected')
    for mode in modes:
        with tempfile.TemporaryDirectory(prefix='dunlin-cli-knowledge-') as directory:
            with FixtureServer(('127.0.0.1', 0), Peer) as peer:
                peer.turns, peer.embeddings, peer.hold = [], [], False
                peer.held, peer.release = threading.Event(), threading.Event()
                thread = threading.Thread(target=peer.serve_forever)
                thread.start()
                try:
                    exercise(Path(directory), peer, sys.argv[2], mode)
                finally:
                    peer.shutdown()
                    thread.join()
