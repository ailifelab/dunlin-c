"""Run the schedule catalog AX regression against an owned Xcode Debug bundle."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import plistlib
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from desktop_skill_draft_management import SDK


class ModelPeer(BaseHTTPRequestHandler):
    def do_POST(self):
        self.server.posts.append(self.path)
        self.send_error(500)


@contextmanager
def app_process(executable, root):
    env = dict(os.environ, HOME=str(root/'home'), CFFIXED_USER_HOME=str(root/'home'),
               TMPDIR=str(root/'tmp'))
    with subprocess.Popen([executable, '--data-dir', str(root/'data')], env=env) as app:
        try:
            yield app
        finally:
            if app.poll() is None:
                app.terminate()
                try:
                    app.wait(timeout=6)
                except subprocess.TimeoutExpired:
                    app.kill()
                    app.wait(timeout=6)


def exercise(bundle, actions, scratch, model_peer):
    contents = bundle/'Contents'
    info = plistlib.loads((contents/'Info.plist').read_bytes())
    assert bundle.name == 'Dunlin Schedule Catalog Fixture.app'
    assert info['CFBundleIdentifier'] == 'org.dunlin.desktop.schedule-catalog-fixture'
    executable = contents/'MacOS'/info['CFBundleExecutable']
    sdk = SDK(str(executable.with_name(executable.name + '.debug.dylib')))
    with tempfile.TemporaryDirectory(prefix='schedule-catalog-owned-', dir=scratch) as directory:
        root = Path(directory)
        for name in ('data', 'work', 'home', 'tmp'):
            (root/name).mkdir(mode=0o700)
        data = os.fsencode(root/'data')
        identity = sdk.lib.dc_identity_open(data)
        assert identity
        sdk.lib.dc_identity_close(identity)
        owner = sdk.lib.dc_open(data)
        assert owner
        chat = 'catalog'
        try:
            assert sdk.lib.dc_add_chat(owner, b'catalog', b'Owned Schedule Catalog', os.fsencode(root/'work'))
            model = dict(id='fixture', name='Fixture', model='fixture', protocolName='chat',
                         endpoint=f'http://127.0.0.1:{model_peer.server_port}/v1',
                         maxOutput=256, authentication='none')
            sdk.get(owner, 'config.save', revision=0, providers=[], models=[model])
            sdk.get(owner, 'chats.update', id=chat, field='model', value='fixture')
            target = int(time.time()) * 1000 + 86400000
            rows = [sdk.get(owner, 'schedule.create', chat=chat, title='Owned pagination first page',
                            prompt='Private fixture future reminder', timing=dict(kind='at', utcMs=target))
                    for _ in range(65)]
            last = max(rows, key=lambda row: row['id'])
            last = sdk.get(owner, 'schedule.update', chat=chat, id=last['id'], revision=last['revision'],
                           targetMs=target, title='Owned pagination later row')
        finally:
            sdk.lib.dc_close(owner)

        def ax(app, clue, action, *args):
            for _ in range(65):
                assert app.poll() is None, app.returncode
                result = subprocess.run([actions, str(app.pid), clue, action, *args],
                                        capture_output=True, text=True, timeout=6)
                if result.returncode == 0:
                    print(f'AX {action} {clue}', flush=True)
                    return
                time.sleep(.10)
            details = subprocess.run([actions, str(app.pid), 'schedule.open', 'dump'],
                                     capture_output=True, text=True, timeout=6)
            raise AssertionError((clue, action, result.stderr, details.stdout))

        def open_panel(app):
            ax(app, 'chat.row.catalog', 'press')
            ax(app, 'schedule.open', 'press')
            ax(app, 'Owned pagination first page', 'exists')

        with app_process(executable, root) as app:
            open_panel(app)
            ax(app, 'schedule.nextPage', 'press')
            ax(app, 'Owned pagination later row', 'exists')
            ax(app, 'schedule.previousPage', 'press')
            ax(app, 'Owned pagination first page', 'exists')
            ax(app, 'schedule.nextPage', 'press')
            ax(app, 'Owned pagination later row', 'exists')
            ax(app, 'schedule.edit', 'press')
            ax(app, 'schedule.title', 'set', 'Owned pagination edited row')
            ax(app, 'schedule.save', 'press')
            ax(app, 'Owned pagination edited row', 'exists')
        with app_process(executable, root) as app:
            open_panel(app)
            ax(app, 'schedule.nextPage', 'press')
            ax(app, 'Owned pagination edited row', 'exists')
            ax(app, 'schedule.cancel', 'press')
            ax(app, 'schedule.confirmCancel', 'press')
            ax(app, 'Owned pagination first page', 'exists')
            ax(app, 'schedule.close', 'press')
            ax(app, 'schedule.open', 'press')
            ax(app, 'Owned pagination first page', 'exists')

        owner = sdk.lib.dc_open(data)
        assert owner
        try:
            final = sdk.get(owner, 'schedule.get', chat=chat, id=last['id'])
            assert final['title'] == 'Owned pagination edited row' and final['state'] == 'cancelled'
            assert final['targetMs'] == target and final['revision'] == last['revision'] + 2
            assert sdk.get(owner, 'schedule.listPage', chat=chat) == {
                'items': sorted((row for row in rows if row['id'] != last['id']), key=lambda row: row['id'])}
            assert sdk.take(sdk.lib.dc_messages(owner, b'catalog')) == []
        finally:
            sdk.lib.dc_close(owner)
        with sqlite3.connect((root/'data'/'conversations.sqlite').as_uri()+'?mode=ro', uri=True) as db:
            assert db.execute('SELECT COUNT(*) FROM session_schedule_receipts').fetchone() == (0,)
        assert model_peer.posts == [], model_peer.posts
        print('PASS next and previous pages, second-page edit across app restart, cancellation and no dispatch')


if __name__ == '__main__':
    bundle, actions, scratch = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
    with ThreadingHTTPServer(('127.0.0.1', 0), ModelPeer) as peer:
        peer.posts = []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(bundle, actions, scratch, peer)
        finally:
            peer.shutdown()
            thread.join()
