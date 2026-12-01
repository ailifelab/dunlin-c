"""Verify authorized goal continuations on the SDK and on the model wire."""
import ctypes as C
import json
from pathlib import Path
import tempfile
import threading

from desktop_knowledge_agent_hybrid import (
    Cancelled, Credential, Event, FixtureServer, Hooks, P, S, call, encode, raw_result, sdk,
)
from desktop_schedule_knowledge import SchedulePeer, Vault, libc


def exercise(root, peer):
    state, work = root / 'state', root / 'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    store = sdk.dc_open(str(state).encode())
    assert store
    endpoint = f'http://127.0.0.1:{peer.server_port}/v1'
    settings = dict(base_url=endpoint, model='owned-goal', protocol='chat', stream=False,
                    desktop_tools='noTools', desktop_knowledge=dict(memory=False, rag=True))
    objective = 'Inspect the beacon'
    expected_prompt = (
        'Continue the existing goal in round 1 of 2. Use get_goal for its current revision. '
        'Complete only with evidence. If the same concrete blocker prevents progress, '
        'report it through update_goal.\n\n' + objective
    )
    stopped = threading.Event()
    credential_models = []
    token_available = True

    @Credential
    def credential(_, model, out):
        credential_models.append(model)
        if token_available:
            out[0] = libc.strdup(b'owned-embedding-token')
        return 1

    @Cancelled
    def cancelled(_):
        return stopped.is_set()

    hooks = Hooks(None, Event(), None, C.cast(cancelled, P))
    vault = Vault(None, credential, None)
    run = sdk.dc_goal_continue_with_knowledge
    run.argtypes, run.restype = [P, S, S, S, C.c_int64, P, S, C.POINTER(Vault)], P
    legacy = sdk.dc_goal_continue_with_secret
    legacy.argtypes, legacy.restype = run.argtypes[:-1], P
    chat_run = sdk.dc_run_with_secret
    chat_run.argtypes, chat_run.restype = [P, S, S, S, P, S], P

    def request(op, **values):
        return call(store, sdk.dc_workspace_request, op, **values)

    def drive(chat, goal, cfg=settings, with_vault=True):
        args = (store, chat.encode(), encode(cfg), goal['id'].encode(),
                goal['revision'], C.byref(hooks), None)
        result = run(*args, C.byref(vault)) if with_vault else legacy(*args)
        return json.loads(raw_result(result))

    def captured(expected):
        messages = peer.turns[-1]['messages']
        user = [m['content'] for m in messages if m['role'] == 'user'][-1]
        assert user.startswith(expected_prompt), user
        refs = json.loads(user.splitlines()[-1])['references'] if user != expected_prompt else []
        assert {ref['id'] for ref in refs} == expected, refs
        assert 'owned-embedding-token' not in user and 'queryBinding' not in user
        return refs

    try:
        assert sdk.dc_bind_identity(store, b'local')
        goals = {}
        for chat in ('enabled', 'disabled', 'unavailable', 'stopped', 'legacy'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), str(work).encode())
            if chat == 'enabled':
                prior = chat_run(store, chat.encode(), encode(settings), b'Private conversation marker', None, None)
                assert json.loads(raw_result(prior))['status'] == 'completed'
            goals[chat] = request('goal.create', chat=chat, objective=objective, maxGoalRounds=2)
        peer.turns.clear()
        vector = sdk.dc_knowledge_vector_call
        call(store, vector, 'local.configure', enabled=True, port=peer.server_port, ipv6=False,
             wireModel='owned-embeddings', version='r1', dimensions=2, requiresBearer=True)
        for name, content, coordinates in (
            ('semantic', '航灯照亮海港。', [1, 0]),
            ('lexical', 'The beacon lights the way.', [0, 1]),
        ):
            call(store, sdk.dc_knowledge_call, 'knowledge.add', id=name, scope='global',
                 scopeID='', name=name, text=content)
            job = call(store, vector, 'next')
            call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coordinates)

        goal = goals['enabled']
        assert drive('enabled', dict(goal, revision=goal['revision']+1))['error'] == 'goal_stale_revision'
        request('chats.update', id='enabled', field='draft', value='User input takes precedence')
        assert drive('enabled', goal)['error'] == 'goal_yield_to_input'
        assert not credential_models and not peer.embeddings and not peer.turns
        request('chats.update', id='enabled', field='draft', value='')
        assert drive('enabled', goal)['status'] == 'completed'
        refs = captured({'semantic:chunk:0', 'lexical:chunk:0'})
        source = next(ref['sourceLocation'] for ref in refs if ref['id'] == 'semantic:chunk:0')
        assert source == dict(document='semantic', documentRevision=1, startByte=0,
                              endByte=len('航灯照亮海港。'.encode()))
        assert peer.embeddings == [('Bearer owned-embedding-token',
                                   dict(model='owned-embeddings', input=expected_prompt, encoding_format='float'))]
        assert len(request('goal.rounds', chat='enabled')) == 1

        disabled = dict(settings, desktop_knowledge=dict(memory=False, rag=False))
        assert drive('disabled', goals['disabled'], disabled)['status'] == 'completed'
        captured(set())
        token_available = False
        assert drive('unavailable', goals['unavailable'])['status'] == 'completed'
        captured({'lexical:chunk:0'})
        assert drive('legacy', goals['legacy'], with_vault=False)['status'] == 'completed'
        captured({'lexical:chunk:0'})
        assert len(peer.turns) == 4 and len(peer.embeddings) == 1 and len(credential_models) == 2

        token_available = True
        stopped.set()
        assert drive('stopped', goals['stopped']) == dict(status='cancelled', error='goal_cancelled')
        assert len(credential_models) == 2
        stopped.clear()

        def stop_after_request():
            if peer.arrived.wait(6):
                stopped.set()

        peer.held = True
        waiter = threading.Thread(target=stop_after_request)
        waiter.start()
        try:
            assert drive('stopped', goals['stopped']) == dict(status='cancelled', error='goal_cancelled')
            assert peer.arrived.is_set() and len(peer.turns) == 4
            assert not request('goal.rounds', chat='stopped')
            assert not json.loads(raw_result(sdk.dc_messages(store, b'stopped')))
            assert request('goal.get', chat='stopped') == goals['stopped']
        finally:
            peer.release.set()
            waiter.join()
            stopped.clear()
            peer.held = False

        assert drive('stopped', goals['stopped'])['status'] == 'completed'
        captured({'semantic:chunk:0', 'lexical:chunk:0'})
        assert len(request('goal.rounds', chat='stopped')) == 1
        print('PASS exact goal offer, private history exclusion, stale revision and draft yield, opt-out, '
              'legacy and missing-token fallback, cancellation with no consumed round, and exact source')
    finally:
        sdk.dc_close(store)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-goal-knowledge-') as directory:
        with FixtureServer(('127.0.0.1', 0), SchedulePeer) as peer:
            peer.turns, peer.embeddings = [], []
            peer.held = False
            peer.arrived, peer.release = threading.Event(), threading.Event()
            thread = threading.Thread(target=peer.serve_forever)
            thread.start()
            try:
                exercise(Path(directory), peer)
            finally:
                peer.shutdown()
                thread.join()
