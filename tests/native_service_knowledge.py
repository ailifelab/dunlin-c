"""Exercise live native Command service RAG with an isolated GUI and HTTP peer."""
import ctypes as C
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time

from cli_desktop_knowledge_owner import Peer
from desktop_fixture_sqlite import isolated_sqlite
from desktop_knowledge_agent_hybrid import P, S, raw_result
from native_schedule_knowledge import FixtureServer, call, sdk

START = 'Check the beacon'
FOLLOWUP = 'Review the beacon'
BUDGET = 'Continue checking the beacon'


def fixture(root, peer, mode):
    directory = root / 'data'
    directory.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(os.fsencode(directory))
    assert catalog
    try:
        owner, = (row for row in call(catalog, sdk.dc_identity_request, 'list') if row['selected'])
    finally:
        sdk.dc_identity_close(catalog)
    state = Path(owner['directory'])
    store = sdk.dc_open(os.fsencode(state))
    assert store and sdk.dc_bind_identity(store, owner['id'].encode())
    workspace, vector = sdk.dc_workspace_request, sdk.dc_knowledge_vector_call
    try:
        endpoint = 'http://127.0.0.1:{}/v1'.format(peer.server_port)
        provider = dict(id='provider', routeID='route', name='Owned provider', endpoint=endpoint,
                        authentication='none', protocolName='chat')
        model = dict(id='profile', providerID='provider', name='Owned profile', model='wire',
                     endpoint=endpoint, authentication='none', protocolName='chat',
                     maxOutput=256, contextLimit=65536, contextBudget=8192)
        revision = call(store, workspace, 'config.save', revision=0, providers=[provider],
                        models=[model])['revision']
        call(store, vector, 'local.configure', enabled=True, port=peer.server_port,
             ipv6=False, wireModel='native-service-embedding', version='r1', dimensions=2,
             requiresBearer=mode == 'protected')
        for project in ('project', 'private'):
            work = root / project
            work.mkdir(mode=0o700)
            (work / 'source.txt').write_text('OWNED_READ_ONLY_SOURCE')
            call(store, workspace, 'projects.create', id=project, name=project, path=str(work),
                 model='profile', policy='ask', instructions='', context=[])
        for name, project, content, coefficients in (
            ('semantic', 'project', '航灯照亮海港。', [1, 0]),
            ('lexical', 'project', START + '. ' + FOLLOWUP + '. ' + BUDGET + '.', [0, 1]),
            ('hidden', 'private', 'Check the beacon in another project.', [1, 0]),
        ):
            call(store, sdk.dc_knowledge_call, 'knowledge.add', id=name, scope='project',
                 scopeID=project, name=name, text=content)
            job = call(store, vector, 'next')
            assert job['node'] == name + ':chunk:0', job
            call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficients)
        for chat in ('owned-draft', 'sender'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(root / 'project'))
            call(store, workspace, 'chats.update', id=chat, field='project', value='project')
            call(store, workspace, 'chats.update', id=chat, field='model', value='profile')
        if mode == 'enabled':
            config = call(store, workspace, 'config.model', id='profile', revision=revision)
            config.update(stream=False, desktop_tools='noTools')
            sdk.dc_run.argtypes, sdk.dc_run.restype = [P, S, S, S, P], P
            prior = raw_result(sdk.dc_run(store, b'owned-draft', json.dumps(config).encode(),
                                          b'Prior native history', None))
            assert json.loads(prior)['status'] == 'completed', prior
            assert len(peer.turns) == 1 and not peer.embeddings
            peer.turns.clear()
            call(store, workspace, 'chats.update', id='owned-draft', field='draft', value=FOLLOWUP)
            call(store, workspace, 'agents.send', project='project', sender='sender',
                 receiver='owned-draft', id='followup-data', target='next-step', text='Pending sibling note')

            native = sdk.dc_run_native_message_with_knowledge
            native.argtypes, native.restype = [P, S, S, S, P, S, C.POINTER(C.c_int), P], P
            invalid = dict(config, desktop_native_round_budget=True, desktop_followup_basis='0' * 64,
                           desktop_knowledge=dict(memory=False, rag=True))
            committed = C.c_int(-1)
            rejected = raw_result(native(store, b'owned-draft', json.dumps(invalid).encode(),
                FOLLOWUP.encode(), None, b'', C.byref(committed), C.byref((P * 3)())))
            assert json.loads(rejected)['status'] == 'busy' and committed.value == 0
            assert not peer.turns and not peer.embeddings
    finally:
        sdk.dc_close(store)
    rag = mode != 'disabled'
    (state / 'settings.json').write_text(json.dumps(dict(profileID='profile',
        defaultProfileID='profile', theme='system', showReasoning=False,
        knowledge=dict(memory=False, rag=rag))))
    (state / 'linux-settings.ini').write_text('[interface]\nrag={}\ndefault-model=profile\n'.format(
        str(rag).lower()))
    return directory, state


def last_user(peer, index=-1):
    return [row['content'] for row in peer.turns[index]['messages'] if row['role'] == 'user'][-1]


def references(source):
    tail = source.splitlines()[-1]
    refs = json.loads(tail)['references'] if tail.startswith('{') else []
    for ref in refs:
        if ref['id'] == 'semantic:chunk:0':
            assert ref['sourceLocation'] == dict(document='semantic', documentRevision=1, startByte=0,
                                               endByte=len('航灯照亮海港。'.encode()))
    assert 'queryBinding' not in source
    return {ref['id'] for ref in refs}


def exercise(root, peer, executable, mode):
    directory, state = fixture(root, peer, mode)
    home = root / 'home'
    home.mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home),
               XDG_CONFIG_HOME=str(root / 'config'), XDG_CACHE_HOME=str(root / 'cache'),
               XDG_DATA_HOME=str(root / 'external-data'))
    log = (root / 'app.log').open('w+')
    proc = subprocess.Popen([str(executable), '--data-dir', str(directory), '--mcp-server'],
                            env=env, stdout=log, stderr=log, stdin=subprocess.DEVNULL)
    stream = connection = None
    sequence = 0

    def until(check, seconds=25):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            assert proc.poll() is None, 'native application exited'
            result = check()
            if result:
                return result
            time.sleep(.08)
        raise AssertionError('Native service fixture timed out')

    def rpc(op, **args):
        nonlocal sequence
        sequence += 1
        payload = dict(jsonrpc='2.0', id=sequence, method='dunlin/command/' + op, params=args)
        stream.write(json.dumps(payload).encode() + b'\n')
        stream.flush()
        return json.loads(stream.readline())

    def execute(op, **args):
        response = rpc(op, **args)
        assert response.get('result', {}).get('ok'), (op, response)
        return response['result']['data']

    def settled(task, state_expected):
        states = (state_expected, 'completed', 'cancelled', 'failed', 'unknown', 'interrupted')
        def status():
            row = execute('status', task_id=task)
            return row if row['state'] in states else None
        row = until(status)
        assert row['state'] == state_expected, row
        return row

    def dispatch(request, prompt, **extra):
        return execute('start', provider='route', model='wire', request_id=request, prompt=prompt,
                       project_id='project', **extra)['id']

    def embedding(prompt):
        return None, dict(model='native-service-embedding', input=prompt, encoding_format='float')

    try:
        descriptor = state / 'command-server.json'
        until(descriptor.exists)
        record = json.loads(descriptor.read_text())
        connection = socket.socket(socket.AF_UNIX)
        connection.settimeout(6)
        connection.connect(record['socket'])
        stream = connection.makefile('rwb')
        until(lambda: rpc('catalog').get('result', {}).get('ok'))
        rejected = rpc('start', provider='route', model='wire', request_id='override', prompt=START,
                       project_id='project', desktop_knowledge=dict(memory=True, rag=True))
        assert 'error' in rejected or not rejected.get('result', {}).get('ok'), rejected
        assert not peer.embeddings and not peer.turns

        record = settled(dispatch('fresh', START), 'completed')
        assert record['bound_model_id'] == 'profile' and record['bound_project_id'] == 'project'
        expected = {'semantic:chunk:0', 'lexical:chunk:0'}
        if mode == 'enabled':
            assert peer.embeddings == [embedding(START)], peer.embeddings
            assert references(last_user(peer)) == expected
        else:
            assert not peer.embeddings
            assert references(last_user(peer)) == (set() if mode == 'disabled' else {'lexical:chunk:0'})
        assert len(peer.turns) == 1

        if mode == 'enabled':
            followup = execute('followup', chat_id='owned-draft', prompt=FOLLOWUP,
                               request_id='followup')['id']
            row = settled(followup, 'completed')
            assert row['chat_id'] == 'owned-draft'
            assert len(peer.turns) == 2 and peer.embeddings == [embedding(START), embedding(FOLLOWUP)]
            assert 'Pending sibling note' in last_user(peer)
            assert references(last_user(peer)) == expected
            history = [row['content'] for row in peer.turns[-1]['messages'] if row['role'] == 'user']
            assert history[0] == 'Prior native history' and len(history) == 2
            with isolated_sqlite.connect(state / 'conversations.sqlite') as database:
                assert database.execute('SELECT draft FROM chat_properties WHERE chat=?',
                    ('owned-draft',)).fetchone() == (FOLLOWUP,)
                assert database.execute('SELECT ack_sequence IS NOT NULL FROM agent_mailbox_messages '
                    'WHERE message_id=?', ('followup-data',)).fetchone() == (1,)

            budget = dispatch('budget', BUDGET, approval='terminal')
            assert settled(budget, 'waiting_budget')['chat_id']
            assert len(peer.turns) == 18 and peer.embeddings[-1] == embedding(BUDGET)
            assert execute('continue', task_id=budget, request_id='explicit-resume')['id'] == budget
            settled(budget, 'completed')
            assert len(peer.turns) == 19 and len(peer.embeddings) == 3
            assert references(last_user(peer)) == expected

            peer.hold = True
            stopped = dispatch('stopped', 'Stop the beacon')
            assert peer.held.wait(9)
            execute('cancel', task_id=stopped)
            record = settled(stopped, 'cancelled')
            assert record['chat_id'] and len(peer.turns) == 19
            with isolated_sqlite.connect(state / 'conversations.sqlite') as database:
                assert database.execute('SELECT state FROM chats WHERE id=?',
                    (record['chat_id'],)).fetchone() == (None,)
        print('PASS native Command GUI {} prompt, references and service authority'.format(mode))
    finally:
        peer.release.set()
        if stream:
            stream.close()
        if connection:
            connection.close()
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=4)
        log.seek(0)
        print(log.read(), end='')
        log.close()


if __name__ == '__main__':
    executable = Path(sys.argv[2]).resolve()
    for mode in ('disabled', 'protected', 'enabled'):
        with tempfile.TemporaryDirectory(prefix='dunlin-gui-knowledge-') as temporary:
            with FixtureServer(('127.0.0.1', 0), Peer) as peer:
                peer.turns, peer.embeddings, peer.hold = [], [], False
                peer.held, peer.release = threading.Event(), threading.Event()
                thread = threading.Thread(target=peer.serve_forever)
                thread.start()
                try:
                    exercise(Path(temporary), peer, executable, mode)
                finally:
                    peer.shutdown()
                    thread.join()
