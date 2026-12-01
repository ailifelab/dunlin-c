"""Verify a user-selected ordinary chat fork through the Desktop SDK."""
import ctypes
from contextlib import closing
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading


def encode(value):
    return json.dumps(value).encode()


def transcript(rows):
    return [(row['role'], row.get('content')) for row in rows]


lib = ctypes.CDLL(str(Path(sys.argv[1]).resolve()))
pointer, string = ctypes.c_void_p, ctypes.c_char_p
for name, args, result in (
    ('dc_open', [string], pointer),
    ('dc_close', [pointer], None),
    ('dc_free', [pointer], None),
    ('dc_add_chat', [pointer, string, string, string], ctypes.c_int),
    ('dc_run', [pointer, string, string, string, pointer], pointer),
    ('dc_attachment_stage', [pointer, string, string, string, string, ctypes.c_int,
                             pointer, ctypes.c_size_t], pointer),
    ('dc_run_message_with_secret', [pointer, string, string, string, pointer, string, string,
                                    ctypes.POINTER(ctypes.c_int)], pointer),
    ('dc_agent_execute', [pointer, string, string, string, pointer], pointer),
    ('dc_workspace_request', [pointer, string], pointer),
    ('dc_messages', [pointer, string], pointer),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def unwrap(raw):
    assert raw
    try:
        return json.loads(ctypes.string_at(raw))
    finally:
        lib.dc_free(raw)


requests = []


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        requests.append(request)
        answer = {'role': 'assistant', 'content': 'Owned model response'}
        body = encode({'choices': [{'index': 0, 'message': answer, 'finish_reason': 'stop'}]})
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix='dunlin-general-agent-') as tmp:
    with http.server.HTTPServer(('127.0.0.1', 0), Peer) as peer:
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        root = Path(tmp)
        state, workspace = root/'state', root/'ordinary-chat-root'
        state.mkdir(mode=0o700)
        workspace.mkdir(mode=0o700)
        (workspace/'private.txt').write_text('PRIVATE_FILE_OUTSIDE_SCOPE')
        db = lib.dc_open(os.fsencode(state))
        assert db

        def request(op, **values):
            return unwrap(lib.dc_workspace_request(db, encode(dict(op=op, **values))))

        def accepted(op, **values):
            response = request(op, **values)
            assert response['ok'], (op, response)
            return response.get('data')

        def model(name):
            return dict(id=name, name=name, model='owned-'+name, protocolName='chat',
                        endpoint='http://127.0.0.1:{}/v1'.format(peer.server_port),
                        maxOutput=256, authentication='none')

        try:
            revision = accepted('config.save', revision=0, models=[model('a'), model('b')],
                                providers=[])['revision']
            for chat in ('source', 'unrelated', 'empty'):
                assert lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(workspace))
            config = accepted('config.model', id='a', revision=revision)
            config.update(stream=False, desktop_tools='noTools')
            attachment = b'OWNED_SOURCE_ATTACHMENT'
            staged = unwrap(lib.dc_attachment_stage(db, b'source', None, b'context.txt', b'file',
                                                    2, attachment, len(attachment)))
            assert staged['ok'], staged
            result = unwrap(lib.dc_run_message_with_secret(db, b'source', encode(config),
                b'Owned retained history', None, b'', staged['data']['id'].encode(), None))
            assert result['status'] == 'completed'
            assert unwrap(lib.dc_run(db, b'unrelated', encode(config), b'Distinct unrelated history',
                                     None))['status'] == 'completed'
            source = unwrap(lib.dc_messages(db, b'source'))
            args = dict(project='', forkChat='source', model='b', task='Independent branch task',
                        revision=revision)
            reply = request('agents.create', id='personal', **args)
            assert reply['ok'], reply
            [job] = reply['data']
            assert (job['id'], job['forkSource'], job['project'], job['state'], job['policy']) == (
                'personal', 'source', '', 'queued', 'noTools')
            assert job['ordinary'] is True
            assert not request('agents.create', id='bad-empty', **dict(args, forkChat='empty'))['ok']
            assert not request('agents.create', id='bad-model', **dict(args, revision=revision+1))['ok']
            assert not request('agents.create', id='bad-chat', **dict(args, chat='unrelated'))['ok']
            assert not request('agents.create', id='bad-parent', **dict(args, parent='personal'))['ok']
            assert not request('agents.send', project='personal', sender='unrelated',
                               receiver=job['chat'], id='bad-mail', text='Must stay unrelated')['ok']
            forked = unwrap(lib.dc_messages(db, job['chat'].encode()))
            assert transcript(forked) == transcript(source), (forked, source)
            # The SDK and Python can use distinct SQLite libraries. Do not let
            # both manage POSIX locks on the same database within this process.
            lib.dc_close(db)
            db = None
            with closing(sqlite3.connect(str(state/'conversations.sqlite'))) as sql, sql:
                parent_assets = sql.execute("SELECT id,sha FROM attachment_messages WHERE owner='source'").fetchall()
                assert len(parent_assets) == 1
                assert sql.execute("SELECT id,sha FROM attachment_messages WHERE owner=?",
                                   (job['chat'],)).fetchall() == parent_assets
                sql.execute("CREATE TRIGGER fail_ordinary BEFORE INSERT ON agent_ordinary_jobs"
                            " WHEN NEW.job='atomic-fail' BEGIN SELECT RAISE(ABORT,'owned failure'); END")
            db = lib.dc_open(os.fsencode(state))
            assert db
            assert not request('agents.create', id='atomic-fail', **args)['ok']
            lib.dc_close(db)
            db = None
            with closing(sqlite3.connect(str(state/'conversations.sqlite'))) as sql, sql:
                for table, column in (('chats', 'id'), ('extension_forks', 'chat'),
                                      ('agent_jobs', 'chat')):
                    assert sql.execute('SELECT count(*) FROM '+table+' WHERE '+column+'=?',
                                       ('agent-atomic-fail',)).fetchone() == (0,)
                sql.execute('DROP TRIGGER fail_ordinary')
            db = lib.dc_open(os.fsencode(state))
            assert db
            accepted('agents.create', id='queued-cancel', **args)
            accepted('agents.cancel', id='queued-cancel')
            accepted('agents.create', id='moved', **args)
            project = root/'distinct-project'
            project.mkdir()
            accepted('projects.create', id='personal', name='Collision project', path=str(project),
                     instructions='', model='a', policy='ask', context=[])
            assert accepted('agents.list', project='personal') == []
            accepted('chats.update', id='agent-moved', field='project', value='personal')
            assert not request('agents.create', id='bad-project', **dict(args, forkChat='agent-moved'))['ok']
            lib.dc_close(db)
            db = lib.dc_open(os.fsencode(state))
            assert db
            config = accepted('config.model', id='b', revision=revision)
            config.update(stream=False, desktop_tools='ask')
            for denied in (b'moved', b'queued-cancel'):
                assert unwrap(lib.dc_agent_execute(db, denied, encode(config), b'', None))['status'] == 'failed'
            assert len(requests) == 2
            assert unwrap(lib.dc_agent_execute(db, b'personal', encode(config), b'', None))['status'] == 'completed'
            outgoing = requests[-1]
            assert outgoing['model'] == 'owned-b'
            assert not outgoing.get('tools'), outgoing
            user = [m['content'] for m in outgoing['messages'] if m['role'] == 'user']
            assert len(user) == 2 and user[1] == 'Independent branch task', user
            assert 'Owned retained history' in user[0] and attachment.decode() in user[0], user
            assert unwrap(lib.dc_messages(db, b'source')) == source
            assert unwrap(lib.dc_agent_execute(db, b'personal', encode(config), b'', None))['status'] == 'failed'
            assert len(requests) == 3 and not (workspace/'side-effect.txt').exists()

            followup = dict(sourceJob='personal', revision=revision, task='Continue original branch')
            accepted('chats.update', id=job['chat'], field='draft', value='Keep the unsent draft')
            rows = accepted('agents.continue', id='followup-one', **followup)
            current = next(row for row in rows if row['id'] == 'followup-one')
            assert current['chat'] == job['chat'] and current['model'] == 'b'
            assert current['ordinary'] and current['forkSource'] == 'source'
            assert current['state'] == 'queued' and current['policy'] == 'noTools'
            assert not request('agents.continue', id='followup-two', **followup)['ok']
            assert not request('agents.continue', id='followup-one', **dict(followup, task='Different'))['ok']
            assert not request('agents.continue', id='from-queued',
                               **dict(followup, sourceJob='followup-one'))['ok']
            assert len(requests) == 3
            lib.dc_close(db)
            db = lib.dc_open(os.fsencode(state))
            assert db
            assert unwrap(lib.dc_agent_execute(db, b'followup-one', encode(config), b'', None))['status'] == 'completed'
            assert len(requests) == 4 and not requests[-1].get('tools')
            user = [m['content'] for m in requests[-1]['messages'] if m['role'] == 'user']
            assert user[-2:] == ['Independent branch task', 'Continue original branch'], user
            assert 'Owned retained history' in user[0]
            assert unwrap(lib.dc_messages(db, b'source')) == source
            assert accepted('chats.metadata', id=job['chat'])['draft'] == 'Keep the unsent draft'
            assert unwrap(lib.dc_agent_execute(db, b'followup-one', encode(config), b'', None))['status'] == 'failed'

            followup['sourceJob'] = 'followup-one'
            assert not request('agents.continue', id='bad-revision',
                               **dict(followup, revision=revision+1))['ok']
            lib.dc_close(db)
            db = None
            # Simulate a persisted checkpoint with an unresolved effect.
            with closing(sqlite3.connect(str(state/'conversations.sqlite'))) as sql, sql:
                sql.create_function('dunlin_attachment_writer_v1', 0, lambda: 1)
                sql.create_function('dunlin_workspace_writer_v1', 0, lambda: 1)
                saved, = sql.execute("SELECT state FROM chats WHERE id=?", (job['chat'],)).fetchone()
                pending = json.loads(saved)
                pending['pending'] = {'call_id': 'unresolved-test-effect'}
                sql.execute("UPDATE chats SET state=? WHERE id=?", (json.dumps(pending), job['chat']))
            db = lib.dc_open(os.fsencode(state))
            assert db
            assert not request('agents.continue', id='unresolved', **followup)['ok']
            assert len(requests) == 4
            lib.dc_close(db)
            db = None
            with closing(sqlite3.connect(str(state/'conversations.sqlite'))) as sql, sql:
                sql.create_function('dunlin_attachment_writer_v1', 0, lambda: 1)
                sql.create_function('dunlin_workspace_writer_v1', 0, lambda: 1)
                sql.execute("UPDATE chats SET state=? WHERE id=?", (saved, job['chat']))
                sql.execute("CREATE TRIGGER fail_continuation BEFORE INSERT ON agent_ordinary_continuations"
                            " BEGIN SELECT RAISE(ABORT,'owned continuation failure'); END")
            db = lib.dc_open(os.fsencode(state))
            assert db
            assert not request('agents.continue', id='atomic-continue', **followup)['ok']
            lib.dc_close(db)
            db = None
            with closing(sqlite3.connect(str(state/'conversations.sqlite'))) as sql, sql:
                for table, column in (('agent_jobs', 'id'), ('agent_ordinary_jobs', 'job')):
                    assert not sql.execute("SELECT 1 FROM "+table+" WHERE "+column+"='atomic-continue'").fetchone()
                sql.execute('DROP TRIGGER fail_continuation')
            db = lib.dc_open(os.fsencode(state))
            assert db
            accepted('agents.continue', id='stale-history', **followup)
            assert unwrap(lib.dc_run(db, job['chat'].encode(), encode(config),
                                     b'Intervening direct request', None))['status'] == 'completed'
            assert len(requests) == 5
            assert unwrap(lib.dc_agent_execute(db, b'stale-history', encode(config), b'', None))['status'] != 'completed'
            assert next(row for row in accepted('agents.list') if row['id'] == 'stale-history')['state'] == 'failed'
            assert len(requests) == 5
            accepted('agents.continue', id='stale-settings', **followup)
            revision = accepted('config.save', revision=revision, models=[model('a'), model('b')], providers=[])['revision']
            config = accepted('config.model', id='b', revision=revision)
            assert unwrap(lib.dc_agent_execute(db, b'stale-settings', encode(config), b'', None))['status'] == 'failed'
            assert next(row for row in accepted('agents.list') if row['id'] == 'stale-settings')['state'] == 'failed'
            assert len(requests) == 5
        finally:
            lib.dc_close(db)
            peer.shutdown()
            worker.join()

print('PASS ordinary fork and durable same-chat continuation, selected model, no tools and no replay')
