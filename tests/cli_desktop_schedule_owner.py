"""Exercise the explicit Command owner against private persisted schedule state."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from desktop_plan_review import ModelServer, tool
from desktop_skill_draft_management import SDK, wire


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            messages = body['messages']
            last = messages[-1]
            user = next(row['content'] for row in reversed(messages) if row['role'] == 'user')
            assert '[Scheduled reminder]' in user and 'Owned original chat' in user, user
            assert body['model'] == 'owned-schedule-model', body['model']
            assert not self.headers.get('Authorization')
            target = 'denied' if '[Scheduled reminder] denied' in user else 'original'
            self.server.calls.append((target, last['role']))
            if self.server.mode != 'completed':
                self.server.started.set()
                self.server.release.wait(12)
            outgoing = dict(role='assistant', content='OWNED_SCHEDULE_RESULT')
            finish = 'stop'
            if target == 'denied' and last['role'] == 'user':
                outgoing['content'] = None
                outgoing['tool_calls'] = [tool('write_file',
                    dict(path='scheduled-write.txt', text='Never approved', expected_sha256='new'),
                    'owned-denied-write')]
                finish = 'tool_calls'
            response = dict(index=0, finish_reason=finish)
            if body.get('stream'):
                for index, call in enumerate(outgoing.get('tool_calls', [])):
                    call['index'] = index
                response['delta'] = outgoing
                raw = b'data: ' + wire(dict(choices=[response])) + b'\n\ndata: [DONE]\n\n'
                mime = 'text/event-stream'
            else:
                response['message'] = outgoing
                raw = wire(dict(choices=[response]))
                mime = 'application/json'
            self.send_response(200)
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError):
            if self.server.mode == 'completed':
                raise
        except Exception as error:
            self.server.errors.append(error)
            raise


def seed(sdk, data, work, endpoint, mode):
    sdk.lib.dc_identity_open.argtypes = [C.c_char_p]
    sdk.lib.dc_identity_open.restype = C.c_void_p
    sdk.lib.dc_identity_close.argtypes = [C.c_void_p]
    identity = sdk.lib.dc_identity_open(os.fsencode(data))
    assert identity
    db = sdk.lib.dc_open(os.fsencode(data))
    assert db
    try:
        profile = dict(id='owner-profile', name='Owner fixture', model='owned-schedule-model',
                       endpoint=endpoint, authentication='none', protocolName='chat', maxOutput=256)
        protected = dict(profile, id='missing-profile-credential', name='Unavailable vault fixture',
                         authentication='bearer', credentialID='owned-schedule-test-nonexistent',
                         credentialRevision=1)
        sdk.get(db, 'config.save', revision=0, providers=[], models=[profile, protected])
        chats = ('a-unavailable', 'denied', 'draft-chat', 'original') if mode == 'completed' else ('original',)
        for chat in chats:
            assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
            model = protected['id'] if chat == 'a-unavailable' else profile['id']
            sdk.get(db, 'chats.update', id=chat, field='model', value=model)
            sdk.get(db, 'schedule.create', chat=chat, title=chat, prompt='Owned original chat',
                    timing=dict(kind='after', seconds=1))
        if mode == 'completed':
            sdk.get(db, 'permissions.set', chat='denied', mode='full-access')
            sdk.get(db, 'chats.update', id='draft-chat', field='draft', value='Keep this draft')
    finally:
        sdk.lib.dc_close(db)
        sdk.lib.dc_identity_close(identity)


def exercise(cli, sdk, mode):
    with tempfile.TemporaryDirectory(prefix='dunlin-headless-schedule-') as temp, ModelServer(('127.0.0.1', 0), Model) as peer:
        root = Path(temp)
        data, work = root/'data', root/'work'
        data.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        peer.mode, peer.calls, peer.errors = mode, [], []
        peer.started, peer.release = threading.Event(), threading.Event()
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        env = dict(os.environ)
        for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
            env.pop(key, None)
        command = [cli, '--desktop-data', str(data), 'owner']
        owner = None

        def receipt(chat='original'):
            sql = isolated_sqlite.connect(data/'conversations.sqlite')
            try:
                return sql.execute('SELECT state,source_sequence FROM session_schedule_receipts '
                                   'WHERE session=?', (chat,)).fetchall()
            finally:
                sql.close()

        def until(predicate):
            until_time = time.monotonic() + 8
            while time.monotonic() < until_time:
                assert owner.poll() is None, owner.communicate()
                assert not peer.errors, peer.errors
                if predicate():
                    return
                time.sleep(.05)
            raise AssertionError('Headless owner did not dispatch or settle the due schedule: ' + mode)

        def start():
            nonlocal owner
            owner = subprocess.Popen(command, env=env, cwd=str(root),
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            readable, _, _ = select.select([owner.stdout], [], [], 12)
            assert readable and owner.stdout.readline() == b'Desktop Command owner ready.\n'

        def stop(sig):
            owner.send_signal(sig)
            stdout, stderr = owner.communicate(timeout=12)
            assert owner.returncode == (-sig if sig == signal.SIGKILL else 0), (stdout, stderr)

        try:
            endpoint = 'http://127.0.0.1:{}/v1'.format(peer.server_port)
            seed(sdk, data, work, endpoint, mode)
            start()
            if mode == 'completed':
                until(lambda: receipt() == [(2, 0)] and receipt('denied') == [(3, 0)])
                time.sleep(1.2)
                assert peer.calls == [('denied', 'user'), ('original', 'user')], peer.calls
                stop(signal.SIGTERM)
                state = 2
            else:
                until(peer.started.is_set)
                stop(signal.SIGTERM if mode == 'stopped' else signal.SIGKILL)
                peer.release.set()
                state = 4 if mode == 'stopped' else 5
                start()
                until(lambda: any(status == state for status, _ in receipt()))
                time.sleep(1.3)
                assert peer.calls == [('original', 'user')], peer.calls
                stop(signal.SIGTERM)
            db = sdk.lib.dc_open(os.fsencode(data))
            assert db
            try:
                source = [x for x in sdk.take(sdk.lib.dc_messages(db, b'original'))
                          if (x.get('source') or {}).get('kind') == 'schedule']
                assert len(source) == 1 and source[0]['role'] == 'user', source
                assert receipt() == [(state, 0)], receipt()
                assert not sdk.get(db, 'schedule.list', chat='original')
                if mode == 'completed':
                    assert not (work/'scheduled-write.txt').exists()
                    assert not sdk.take(sdk.lib.dc_messages(db, b'a-unavailable'))
                    assert len(sdk.get(db, 'schedule.list', chat='a-unavailable')) == 1
                    assert not sdk.take(sdk.lib.dc_messages(db, b'draft-chat'))
                    assert sdk.get(db, 'chats.metadata', id='draft-chat')['draft'] == 'Keep this draft'
            finally:
                sdk.lib.dc_close(db)
            print('PASS Command schedule {}: exact original-chat source, durable receipt, no replay'.format(mode))
        finally:
            peer.release.set()
            if owner is not None and owner.poll() is None:
                owner.kill()
                owner.communicate(timeout=5)
            peer.shutdown()
            thread.join()


if __name__ == '__main__':
    executable, library = (str(Path(arg).resolve()) for arg in sys.argv[1:3])
    for scenario in ('completed', 'stopped', 'interrupted'):
        exercise(executable, SDK(library), scenario)
