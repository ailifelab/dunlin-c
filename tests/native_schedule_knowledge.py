"""Observe the native reminder timer, loopback embedding request, model projection and receipt."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_knowledge_agent_hybrid import Fixture, FixtureServer, P, S, call, encode, raw_result, sdk

for name, args, result in (
    ('dc_identity_open', [S], P), ('dc_identity_close', [P], None), ('dc_identity_request', [P, S], P),
):
    api = getattr(sdk, name)
    api.argtypes, api.restype = args, result


class Peer(Fixture):
    def do_POST(self):
        if self.path == '/v1/embeddings':
            return super().do_POST()
        req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.turns.append(req)
        reply = dict(choices=[dict(index=0, delta=dict(role='assistant', content='Native reminder reply'),
                                   finish_reason='stop')])
        data = b'data: ' + encode(reply) + b'\n\ndata: [DONE]\n\n'
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def exercise(root, peer, app, platform, rag):
    identity = sdk.dc_identity_open(os.fsencode(root))
    assert identity
    try:
        owner, = (row for row in call(identity, sdk.dc_identity_request, 'list') if row['selected'])
    finally:
        sdk.dc_identity_close(identity)
    directory = Path(owner['directory'])
    work = root / 'work'
    work.mkdir()
    store = sdk.dc_open(os.fsencode(directory))
    assert store and sdk.dc_bind_identity(store, owner['id'].encode())
    workspace, vector = sdk.dc_workspace_request, sdk.dc_knowledge_vector_call
    title, prompt = 'Owned routine', 'Check the beacon'
    reminder = f'[Scheduled reminder] {title}\n{prompt}'
    try:
        call(store, workspace, 'config.save', revision=0, providers=[], models=[
            dict(id='owned-profile', name='Owned', model='wire-model', protocolName='chat',
                 endpoint=f'http://127.0.0.1:{peer.server_port}/v1', authentication='none', maxOutput=256)])
        call(store, vector, 'local.configure', enabled=True, port=peer.server_port, ipv6=False,
             wireModel='owned-embeddings', requiresBearer=False, version='r1', dimensions=2)
        call(store, sdk.dc_knowledge_call, 'knowledge.add', id='semantic', name='Harbor',
             scope='global', scopeID='', text='航灯照亮海港。')
        job = call(store, vector, 'next')
        call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=[1, 0])
        for chat in ('cold', 'visible'):
            assert sdk.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
            call(store, workspace, 'chats.update', id=chat, field='model', value='owned-profile')
        call(store, workspace, 'chats.update', id='visible', field='draft', value='Keep original draft')
        for chat in ('cold', 'visible'):
            call(store, workspace, 'schedule.create', chat=chat, title=title, prompt=prompt,
                 timing=dict(kind='after', seconds=3))
    finally:
        sdk.dc_close(store)

    (directory / 'linux-settings.ini').write_text(f'[interface]\nrag={str(rag).lower()}\n')
    env = dict(os.environ, DUNLIN_SCHEDULE_KNOWLEDGE_RAG=str(int(rag)), GDK_BACKEND='x11')
    with (root / 'app.log').open('w+') as log:
        process = subprocess.Popen([app, '--data-dir', str(root)], env=env, stdout=log, stderr=log)
        try:
            if platform == 'mac':
                assert process.wait(timeout=28) == 0
            else:
                assert platform == 'gtk'
                with isolated_sqlite.connect(directory / 'conversations.sqlite') as db:
                    deadline = time.monotonic() + 24
                    while db.execute('SELECT state FROM session_schedule_receipts WHERE session=?',
                                     ('cold',)).fetchall() != [(2,)]:
                        assert process.poll() is None and time.monotonic() < deadline
                        time.sleep(0.1)
                time.sleep(1.2)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=8)
            log.seek(0)
            print(log.read(), end='')

    assert len(peer.turns) == 1 and peer.turns[0]['model'] == 'wire-model', peer.turns
    content, = (entry['content'] for entry in peer.turns[0]['messages'] if entry['role'] == 'user')
    if rag:
        assert peer.embeddings == [(None, dict(model='owned-embeddings', input=reminder,
                                               encoding_format='float'))], peer.embeddings
        ref, = json.loads(content.splitlines()[-1])['references']
        assert ref['text'] == '航灯照亮海港。' and ref['sourceLocation']['document'] == 'semantic', ref
        assert content.startswith(reminder + '\n')
    else:
        assert not peer.embeddings and content == reminder, (peer.embeddings, content)
    store = sdk.dc_open(os.fsencode(directory))
    assert store
    try:
        messages = json.loads(raw_result(sdk.dc_messages(store, b'cold')))
        assert messages[0]['source']['kind'] == 'schedule' and messages[0]['content'] == reminder
        assert messages[-1]['content'] == 'Native reminder reply'
        assert json.loads(raw_result(sdk.dc_messages(store, b'visible'))) == []
        assert call(store, workspace, 'chats.metadata', id='visible')['draft'] == 'Keep original draft'
        print(f'PASS {platform} timer used current RAG={rag}, preserved the other draft, and settled once')
    finally:
        sdk.dc_close(store)


if __name__ == '__main__':
    executable, platform = sys.argv[2:]
    for enabled in (True, False):
        with tempfile.TemporaryDirectory(prefix='dunlin-native-schedule-knowledge-') as path:
            root = Path(path) / 'fixture'
            root.mkdir(mode=0o700)
            with FixtureServer(('127.0.0.1', 0), Peer) as peer:
                peer.turns, peer.embeddings = [], []
                thread = threading.Thread(target=peer.serve_forever)
                thread.start()
                try:
                    exercise(root, peer, executable, platform, enabled)
                finally:
                    peer.shutdown()
                    thread.join()
