"""Transactional semantic work enrollment through the Desktop knowledge API."""

import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import connect as fixture_connect

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], C.c_int), ('dc_knowledge_call', [P, S], P),
    ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_delete_chat', [P, S], C.c_int),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result

with tempfile.TemporaryDirectory(prefix='dunlin-knowledge-outbox-') as temp:
    root = Path(temp)
    data, work = root/'data', root/'work'
    data.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(data))
    assert store

    def request(op, *, api=sdk.dc_knowledge_call, error=None, **fields):
        raw = api(store, json.dumps(dict(op=op, **fields)).encode())
        assert raw
        try:
            body = json.loads(C.string_at(raw))
        finally:
            sdk.dc_free(raw)
        if error:
            assert body == {'ok': False, 'error': error}, body
        else:
            assert body['ok'], body
        return body.get('data')

    def measure(op='status', **fields):
        return request('knowledge.index.' + op, **fields)

    def jobs():
        with fixture_connect(str(data/'conversations.sqlite')) as sql:
            return dict(sql.execute('SELECT node,job FROM knowledge_index_outbox ORDER BY job').fetchall())

    def exec_sql(statement, values=()):
        with fixture_connect(str(data/'conversations.sqlite')) as sql:
            sql.execute(statement, values)

    def document(id, **fields):
        return request('knowledge.add', id=id, name=id, text='outboxmarker ' + id,
                       **dict(dict(scope='global', scopeID=''), **fields))

    def results(scope='global', scope_id=''):
        return request('knowledge.search', query='outboxmarker', scope=scope, scopeID=scope_id)

    try:
        measure(error='identity_not_bound')
        assert sdk.dc_bind_identity(store, b'alice')
        initial = dict(enabled=False, paused=False, scanAfter=0, scanUntil=0, pending=0, hasMorePending=False)
        assert measure() == initial
        assert measure('seed', limit=1) == initial
        for name in ('before', 'older', 'oldest'):
            document(name)
        assert len(results()) == 3 and not jobs()

        assert measure('rebuild')['scanUntil'] == 6
        assert measure('seed', limit=1)['scanAfter'] == 1 and not jobs()
        first = measure('seed', limit=1)
        assert first['scanAfter'] == 2 and first['pending'] == 1, first
        assert set(jobs()) == {'before:chunk:0'}
        measure('pause', error='invalid_pause_value', value=1)
        measure('seed', error='invalid_index_batch_limit', limit=65)
        measure('seed', error='invalid_index_batch_limit', limit='2')
        measure('pause', value=True)
        document('later')
        paused = measure('seed', limit=64)
        assert paused['paused'] and paused['scanAfter'] == 2 and paused['scanUntil'] == 6
        assert paused['pending'] == 2 and len(results()) == 4

        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(data))
        assert store and measure() == paused
        measure('pause', value=False)
        after = measure('seed', limit=2)
        assert after['scanAfter'] == 4 and after['pending'] == 3, after
        after = measure('seed', limit=2)
        assert after['scanAfter'] == after['scanUntil'] == 6 and after['pending'] == 4
        assert measure('seed') == after

        project = request('projects.create', api=sdk.dc_workspace_request, id='private',
                          name='Private', path=str(work), instructions='', model='', policy='noTools', context=[])
        moved = request('knowledge.move', id='before', revision=1, scope='project', scopeID='private')
        move_jobs = jobs()
        assert len(results()) == 3 and len(results('project', 'private')) == 4

        exec_sql("CREATE TRIGGER owned_reject_outbox BEFORE INSERT ON knowledge_index_outbox"
                 " WHEN NEW.node='before:chunk:0' BEGIN SELECT RAISE(ABORT,'owned outbox failure'); END")
        request('knowledge.move', id='before', revision=moved['revision'], scope='global', scopeID='',
                error='storage_error')
        assert jobs() == move_jobs
        assert request('graph.get', id='before')['scope'] == 'project'
        assert len(results()) == 3 and len(results('project', 'private')) == 4
        measure('rebuild')
        before_fault = measure()
        measure('seed', limit=2, error='storage_error')
        assert measure() == before_fault and jobs() == move_jobs
        exec_sql('DROP TRIGGER owned_reject_outbox')
        assert measure('seed', limit=2)['scanAfter'] == 2

        request('projects.remove', api=sdk.dc_workspace_request, id='private',
                revision=project['revision'], mode='keep')
        removed_scope_job = jobs()['before:chunk:0']
        assert removed_scope_job > move_jobs['before:chunk:0']
        request('knowledge.search', query='outboxmarker', scope='project', scopeID='private',
                error='invalid_knowledge_query')
        request('projects.create', api=sdk.dc_workspace_request, id='private',
                name='Private', path=str(work), instructions='', model='', policy='noTools', context=[])
        assert jobs()['before:chunk:0'] > removed_scope_job
        assert len(results('project', 'private')) == 4
        request('knowledge.remove', id='before', revision=moved['revision'])
        assert jobs()['before:chunk:0'] and len(results()) == 3

        assert sdk.dc_add_chat(store, b'chat', b'Source', os.fsencode(work))
        content = 'original source bytes'
        exec_sql("UPDATE chats SET state=? WHERE id='chat'",
                 (json.dumps({'active': False, 'messages': [{'role': 'user', 'content': content}]}),))
        memory = request('memory.create', id='fromchat', subject='alice', kind='fact',
                         scope='global', scopeID='', text='outboxmarker recorded memory',
                         sourceChat='chat', sourceSequence=0, sourceHash=hashlib.sha256(content.encode()).hexdigest())
        created_job = jobs()['fromchat']
        request('memory.update', id='fromchat', revision=memory['revision'], status='confirmed')
        confirmed_job = jobs()['fromchat']
        assert confirmed_job > created_job and len(results()) == 4
        request('memory.source.policy', chat='chat', enabled=False)
        paused_job = jobs()['fromchat']
        assert paused_job > confirmed_job and len(results()) == 3
        request('memory.source.policy', chat='chat', enabled=True)
        resumed_job = jobs()['fromchat']
        assert resumed_job > paused_job and len(results()) == 4
        assert sdk.dc_delete_chat(store, b'chat')
        assert jobs()['fromchat'] > resumed_job and len(results()) == 3
        request('graph.get', id='fromchat', error='knowledge_not_found')

        for index in range(65):
            document('bulk-{}'.format(index))
        coverage = measure()
        assert coverage['pending'] == 64 and coverage['hasMorePending']
        assert all(node.endswith(':chunk:0') or node == 'fromchat' for node in jobs())

        # Restore the pre-outbox schema in the owned fixture and open normally.
        # Existing knowledge, identity and lexical index tables remain in place.
        sdk.dc_close(store)
        store = None
        with fixture_connect(str(data/'conversations.sqlite')) as sql:
            drops = sql.execute("SELECT name FROM sqlite_master WHERE type='trigger'"
                                " AND name GLOB 'knowledge_index_*'").fetchall()
            assert drops
            for (name,) in drops:
                sql.execute('DROP TRIGGER "' + name.replace('"', '""') + '"')
            sql.execute('DROP TABLE knowledge_index_outbox')
            sql.execute('DROP TABLE knowledge_index_control')
        store = sdk.dc_open(os.fsencode(data))
        assert store and measure() == initial and len(results()) == 20
        assert measure('rebuild')['enabled'] and measure('seed', limit=2)['pending'] == 0
    finally:
        sdk.dc_close(store)

print('PASS opt-in and pause persistence, bounded restart, rollback, source and scope invalidation, lexical compatibility')
