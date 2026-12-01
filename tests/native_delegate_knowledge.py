"""Start a real native project worker and inspect its model request."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_delegate_knowledge import FixtureServer, call, encode, job_for, last_user, seed, sdk
from desktop_fixture_sqlite import isolated_sqlite
from native_schedule_knowledge import Peer, raw_result


def exercise(root, peer, app, platform):
    identity = sdk.dc_identity_open(os.fsencode(root))
    assert identity
    try:
        owner, = (row for row in call(identity, sdk.dc_identity_request, 'list') if row['selected'])
    finally:
        sdk.dc_identity_close(identity)
    directory = Path(owner['directory'])
    work = root.parent / 'work'
    work.mkdir()
    store = sdk.dc_open(os.fsencode(directory))
    assert store and sdk.dc_bind_identity(store, owner['id'].encode())
    workspace = sdk.dc_workspace_request
    instruction = 'Investigate the beacon'
    try:
        profile, revision = seed(store, work, peer.server_port, False)
        job = job_for(store, 'native-child', instruction, profile, revision)
        assert job['state'] == 'queued'
    finally:
        sdk.dc_close(store)
    (directory / 'linux-settings.ini').write_text('[interface]\nrag=true\n')
    environment = dict(os.environ, GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')

    with (root / 'app.log').open('w+') as log:
        process = subprocess.Popen([app, '--data-dir', str(root)], env=environment, stdout=log, stderr=log)
        try:
            if platform == 'mac':
                assert process.wait(timeout=35) == 0
            else:
                assert platform == 'gtk'
                from desktop_catalog_native_fixture import GtkCatalogControls
                controls = GtkCatalogControls(process)
                controls.click('Agent 协作')
                controls.click('运行项目队列')
                with isolated_sqlite.connect(directory / 'conversations.sqlite') as db:
                    deadline = time.monotonic() + 15
                    while db.execute('SELECT state FROM agent_jobs WHERE id=?',
                                     ('native-child',)).fetchall() != [('succeeded',)]:
                        assert process.poll() is None and time.monotonic() < deadline
                        time.sleep(.1)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=8)
            log.seek(0)
            print(log.read(), end='')

    assert peer.embeddings == [(None, dict(model='project-embedding', input=instruction,
                                           encoding_format='float'))], peer.embeddings
    assert len(peer.turns) == 1 and peer.turns[0]['model'] == 'owned-wire', peer.turns
    content = last_user(peer)
    assert content.startswith(instruction)
    refs = json.loads(content.splitlines()[-1])['references']
    assert {row['id'] for row in refs} == {'semantic:chunk:0', 'lexical:chunk:0'}, refs
    store = sdk.dc_open(os.fsencode(directory))
    assert store
    try:
        persisted = json.loads(raw_result(sdk.dc_messages(store, job['chat'].encode())))
        assert persisted[0]['content'] == instruction
        assert all('queryBinding' not in entry['content'] for entry in persisted)
    finally:
        sdk.dc_close(store)
    print(f'PASS {platform} project queue reached the real worker, scoped the citations and kept the original prompt')


if __name__ == '__main__':
    executable, backend = sys.argv[2:]
    with tempfile.TemporaryDirectory(prefix='dunlin-native-delegate-knowledge-') as path:
        root = Path(path) / 'fixture'
        root.mkdir(mode=0o700)
        with FixtureServer(('127.0.0.1', 0), Peer) as peer:
            peer.turns, peer.embeddings = [], []
            thread = threading.Thread(target=peer.serve_forever)
            thread.start()
            try:
                exercise(root, peer, executable, backend)
            finally:
                peer.shutdown()
                thread.join()
