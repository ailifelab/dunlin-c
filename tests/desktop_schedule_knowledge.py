"""Exercise due admission, optional embeddings, and actual reminder model input."""
import ctypes as C
import json
from pathlib import Path
import tempfile
import threading

from desktop_knowledge_agent_hybrid import (
    Cancelled, Credential, Event, Fixture, FixtureServer, Hooks, P, S, call, encode, raw_result, sdk,
)


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', Credential), ('save', P)]


class SchedulePeer(Fixture):
    def do_POST(self):
        if self.path == '/v1/embeddings' and self.server.held:
            self.rfile.read(int(self.headers['Content-Length']))
            self.server.arrived.set()
            self.server.release.wait(6)
            return
        super().do_POST()


tick = sdk.dc_schedule_tick_with_knowledge
tick.argtypes, tick.restype = [P, S, S, C.c_int64, P, S, C.POINTER(Vault)], P
libc = C.CDLL(None)
libc.strdup.argtypes, libc.strdup.restype = [S], P


def exercise(root, peer):
    state, work = root / 'state', root / 'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    store = sdk.dc_open(str(state).encode())
    assert store
    credential_models = []
    allow_credential = True
    cancel_on_lookup = False
    stopped = False

    @Credential
    def load(_, model, out):
        nonlocal stopped
        credential_models.append(model)
        if cancel_on_lookup:
            stopped = True
        if allow_credential:
            out[0] = libc.strdup(b'owned-embedding-token')
        return 1

    @Cancelled
    def cancelled(_):
        return stopped

    hooks = Hooks(None, Event(), None, C.cast(cancelled, P))
    vault = Vault(None, load, None)
    workspace, vector = sdk.dc_workspace_request, sdk.dc_knowledge_vector_call
    profile = 'owned-profile'
    endpoint = f'http://127.0.0.1:{peer.server_port}/v1'
    cfg = dict(base_url=endpoint, model='owned-text', protocol='chat', stream=False,
               desktop_profile_id=profile, desktop_auth='none', desktop_tools='noTools',
               desktop_knowledge=dict(memory=False, rag=True))
    title, prompt = 'Owned routine', 'Check the beacon'
    reminder = f'[Scheduled reminder] {title}\n{prompt}'

    def run(chat, now, settings=cfg):
        return json.loads(raw_result(tick(
            store, chat.encode(), encode(settings), now, C.byref(hooks), None, C.byref(vault))))

    def messages(chat):
        return json.loads(raw_result(sdk.dc_messages(store, chat.encode())))

    def captured(expected):
        text = [msg['content'] for msg in peer.turns[-1]['messages'] if msg['role'] == 'user'][-1]
        assert text.startswith(reminder), text
        assert 'owned-embedding-token' not in text and 'queryBinding' not in text and '"vector"' not in text
        refs = json.loads(text.splitlines()[-1])['references'] if text != reminder else []
        assert {row['id'] for row in refs} == expected, refs
        return refs

    try:
        assert sdk.dc_bind_identity(store, b'local')
        call(store, workspace, 'config.save', revision=0, providers=[], models=[
            dict(id=profile, name='Owned', model='owned-text', protocolName='chat', endpoint=endpoint,
                 maxOutput=512, authentication='none')])
        rows = {}
        for chat in ('hybrid', 'optout', 'no-token', 'cancel', 'cancel-wire', 'anonymous'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), str(work).encode())
            call(store, workspace, 'chats.update', id=chat, field='model', value=profile)
            rows[chat] = call(store, workspace, 'schedule.create', chat=chat, title=title,
                             prompt=prompt, timing=dict(kind='after', seconds=1))
        call(store, workspace, 'projects.create', id='other', name='Other', path=str(work),
             instructions='', model='', policy='noTools', context=[])

        def configure(protected):
            call(store, vector, 'local.configure', enabled=True, port=peer.server_port, ipv6=False,
                 wireModel='owned-embeddings', version='r1', dimensions=2, requiresBearer=protected)

        def index():
            for id, scope, scope_id, text, coordinates in (
                ('semantic', 'global', '', '航灯照亮海港。', [1, 0]),
                ('lexical', 'global', '', 'The beacon lights the way.', [0, 1]),
                ('private', 'project', 'other', 'Another project private material', [1, 0]),
            ):
                call(store, sdk.dc_knowledge_call, 'knowledge.add', id=id, scope=scope, scopeID=scope_id,
                     name=id, text=text)
                job = call(store, vector, 'next')
                assert job['node'] == id + ':chunk:0', job
                call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coordinates)

        configure(True)
        index()
        due = max(row['targetMs'] for row in rows.values()) + 1
        assert run('hybrid', rows['hybrid']['targetMs'] - 1)['error'] == 'schedule_not_due'
        assert run('hybrid', due, dict(cfg, desktop_profile_id='wrong'))['error'] == 'schedule_route_changed'
        assert run('hybrid', due, dict(cfg, desktop_knowledge=dict(rag=True)))['text'] == 'invalid_knowledge_policy'
        assert not credential_models and not peer.embeddings and not peer.turns
        result = run('hybrid', due)
        assert result['status'] == 'completed', result
        refs = captured({'semantic:chunk:0', 'lexical:chunk:0'})
        semantic = next(ref for ref in refs if ref['id'] == 'semantic:chunk:0')
        assert semantic['sourceLocation'] == dict(document='semantic', documentRevision=1, startByte=0,
                                                  endByte=len('航灯照亮海港。'.encode()))
        source = messages('hybrid')[0]
        assert source['content'] == reminder and source['source']['kind'] == 'schedule'
        assert run('hybrid', due)['error'] == 'schedule_not_due'
        assert peer.embeddings == [('Bearer owned-embedding-token', dict(
            model='owned-embeddings', input=reminder, encoding_format='float'))]

        assert run('optout', due, dict(cfg, desktop_knowledge=dict(memory=False, rag=False)))['status'] == 'completed'
        captured(set())
        allow_credential = False
        assert run('no-token', due)['status'] == 'completed'
        captured({'lexical:chunk:0'})
        assert len(credential_models) == 2 and len(peer.embeddings) == 1 and len(peer.turns) == 3

        allow_credential = cancel_on_lookup = True
        assert run('cancel', due) == dict(status='cancelled', error='schedule_cancelled')
        assert not messages('cancel')
        current, = call(store, workspace, 'schedule.list', chat='cancel')
        assert current['targetMs'] == rows['cancel']['targetMs']
        assert len(credential_models) == 3 and len(peer.embeddings) == 1 and len(peer.turns) == 3
        stopped = cancel_on_lookup = False
        assert run('cancel', due)['status'] == 'completed'
        captured({'semantic:chunk:0', 'lexical:chunk:0'})

        def stop_after_dispatch():
            nonlocal stopped
            if peer.arrived.wait(6):
                stopped = True

        peer.held = True
        cancel_after_send = threading.Thread(target=stop_after_dispatch)
        cancel_after_send.start()
        try:
            assert run('cancel-wire', due) == dict(status='cancelled', error='schedule_cancelled')
            assert peer.arrived.is_set() and not messages('cancel-wire')
            assert len(peer.turns) == 4
            current, = call(store, workspace, 'schedule.list', chat='cancel-wire')
            assert current['targetMs'] == rows['cancel-wire']['targetMs']
        finally:
            peer.release.set()
            cancel_after_send.join()
            stopped = peer.held = False

        configure(False)
        assert run('anonymous', due)['status'] == 'completed'
        assert len(credential_models) == 5 and len(peer.embeddings) == 3 and len(peer.turns) == 5
        assert peer.embeddings[-1][0] is None
        print('PASS due, wrong route, RAG opt-out, protected/anonymous inference, unavailable vault, '
              'exact source and cancellation without consuming the occurrence')
    finally:
        sdk.dc_close(store)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-schedule-knowledge-') as directory:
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
