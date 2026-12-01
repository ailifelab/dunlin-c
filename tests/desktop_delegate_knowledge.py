"""Inspect local embedding and model dispatch on the project Agent worker."""
import ctypes as C
import json
from pathlib import Path
import tempfile
import threading

from desktop_knowledge_agent_hybrid import Cancelled, Event, Hooks, P, S, call, encode, raw_result, sdk
from desktop_schedule_knowledge import FixtureServer, SchedulePeer, Vault, libc, Credential

for name, args, result in (
    ('dc_open_agent_worker', [P], P), ('dc_agent_mail_request', [P, S], P),
    ('dc_agent_execute_with_knowledge', [P, S, S, S, P, P, C.POINTER(Vault)], P),
):
    api = getattr(sdk, name)
    api.argtypes, api.restype = args, result


def seed(store, work, port, protected):
    workspace, vector = sdk.dc_workspace_request, sdk.dc_knowledge_vector_call
    endpoint = f'http://127.0.0.1:{port}/v1'
    profile = 'owned-model'
    revision = call(store, workspace, 'config.save', revision=0, providers=[], models=[
        dict(id=profile, name='Owned', model='owned-wire', protocolName='chat', endpoint=endpoint,
             maxOutput=512, authentication='none')])['revision']
    for project in ('owned', 'private'):
        directory = work / project
        directory.mkdir()
        call(store, workspace, 'projects.create', id=project, name=project, path=str(directory),
             instructions='', model=profile, policy='noTools', context=[])
    call(store, vector, 'local.configure', enabled=True, port=port, ipv6=False,
         wireModel='project-embedding', version='r1', dimensions=2, requiresBearer=protected)
    for id, project, text, coefficients in (
        ('semantic', 'owned', '航灯照亮海港。', [1, 0]),
        ('lexical', 'owned', 'A beacon lights the passage.', [0, 1]),
        ('private', 'private', 'Private data outside the worker project.', [1, 0]),
    ):
        call(store, sdk.dc_knowledge_call, 'knowledge.add', id=id, scope='project', scopeID=project,
             name=id, text=text)
        job = call(store, vector, 'next')
        assert job['node'] == id + ':chunk:0', job
        call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficients)
    return profile, revision


def job_for(store, id, task, profile, revision, parent=''):
    rows = call(store, sdk.dc_workspace_request, 'agents.create', id=id, project='owned', task=task,
                model=profile, revision=revision, parent=parent)
    return next(row for row in rows if row['id'] == id)


def last_user(peer):
    return [entry['content'] for entry in peer.turns[-1]['messages'] if entry['role'] == 'user'][-1]


def exercise(root, peer):
    state, work = root / 'state', root / 'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    store = sdk.dc_open(str(state).encode())
    assert store and sdk.dc_bind_identity(store, b'local')
    lookups = []
    load_key = True
    stopped = False

    @Credential
    def load(_, model, token):
        lookups.append(model)
        if load_key:
            token[0] = libc.strdup(b'owned-local-token')
        return 1

    @Cancelled
    def cancelled(_):
        return stopped

    hooks = Hooks(None, Event(), None, C.cast(cancelled, P))
    vault = Vault(None, load, None)
    workspace = sdk.dc_workspace_request
    instruction, mail = 'Investigate the beacon', 'Unrelated sibling mailbox text'
    worker = None
    try:
        profile, revision = seed(store, work, peer.server_port, True)
        parent = job_for(store, 'parent', 'Queued parent', profile, revision)
        call(store, workspace, 'agents.join', project='owned', chat=parent['chat'])
        children, mail_ids = {}, {}
        for id in ('hybrid', 'cancel', 'off', 'missing'):
            child = job_for(store, id, instruction, profile, revision, 'parent')
            children[id] = child['chat']
            receipt = call(store, workspace, 'agents.send', project='owned', sender=parent['chat'],
                           receiver=child['chat'], id='mail-' + id, text=mail, target='next-turn')
            mail_ids[id] = receipt['sequence']
        cfg = call(store, workspace, 'config.model', id=profile, revision=revision)
        cfg.update(stream=False, desktop_tools='noTools', desktop_knowledge=dict(memory=False, rag=True))
        worker = sdk.dc_open_agent_worker(store)
        assert worker

        def run(id, settings=cfg):
            return json.loads(raw_result(sdk.dc_agent_execute_with_knowledge(
                worker, id.encode(), encode(settings), b'', C.byref(hooks), None, C.byref(vault))))

        def inbox(id):
            records = call(store, workspace, 'agents.messages', project='owned')
            return next(row['state'] for row in records if row['id'] == mail_ids[id])

        def captured(expected):
            text = last_user(peer)
            assert text.startswith(instruction) and mail in text
            assert 'owned-local-token' not in text and 'queryBinding' not in text
            final_line = text.splitlines()[-1]
            refs = json.loads(final_line)['references'] if final_line.startswith('{') else []
            assert {row['id'] for row in refs} == expected, refs
            return refs

        wrong = dict(cfg, desktop_profile_id='wrong')
        assert run('hybrid', wrong)['status'] == 'failed'
        assert not peer.turns and not peer.embeddings and not lookups
        result = run('hybrid')
        assert result['status'] == 'completed', result
        refs = captured({'semantic:chunk:0', 'lexical:chunk:0'})
        hit = next(ref for ref in refs if ref['id'] == 'semantic:chunk:0')
        assert hit['sourceLocation'] == dict(document='semantic', documentRevision=1,
                                           startByte=0, endByte=len('航灯照亮海港。'.encode()))
        assert peer.embeddings == [('Bearer owned-local-token', dict(
            model='project-embedding', input=instruction, encoding_format='float'))]
        assert inbox('hybrid') == 'consumed'
        assert run('hybrid')['status'] == 'failed'
        assert len(peer.turns) == len(peer.embeddings) == len(lookups) == 1

        def stop_on_request():
            nonlocal stopped
            if peer.arrived.wait(6):
                stopped = True

        peer.held = True
        thread = threading.Thread(target=stop_on_request)
        thread.start()
        try:
            assert run('cancel')['status'] == 'cancelled'
            assert peer.arrived.is_set() and len(peer.turns) == 1 and inbox('cancel') == 'pending'
            assert json.loads(raw_result(sdk.dc_messages(store, children['cancel'].encode()))) == []
        finally:
            peer.release.set()
            thread.join()
            peer.held = stopped = False

        assert run('off', dict(cfg, desktop_knowledge=dict(memory=False, rag=False)))['status'] == 'completed'
        captured(set())
        load_key = False
        assert run('missing')['status'] == 'completed'
        captured({'lexical:chunk:0'})
        assert len(peer.turns) == len(lookups) == 3 and len(peer.embeddings) == 1
        print('PASS claimed project job used exact task-only embedding and visible sources; mail was '
              'delivered only to the model, cancellation released it, and missing inference stayed lexical')
    finally:
        if worker:
            sdk.dc_close(worker)
        sdk.dc_close(store)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-agent-knowledge-') as directory:
        with FixtureServer(('127.0.0.1', 0), SchedulePeer) as peer:
            peer.turns, peer.embeddings, peer.held = [], [], False
            peer.arrived, peer.release = threading.Event(), threading.Event()
            thread = threading.Thread(target=peer.serve_forever)
            thread.start()
            try:
                exercise(Path(directory), peer)
            finally:
                peer.shutdown()
                thread.join()
