"""Trusted vector work, canonical source revalidation and atomic publication."""

import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import time

from desktop_fixture_sqlite import connect as fixture_connect

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], C.c_int), ('dc_knowledge_call', [P, S], P),
    ('dc_knowledge_vector_call', [P, S], P), ('dc_workspace_request', [P, S], P),
    ('dc_add_chat', [P, S, S, S], C.c_int),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

with tempfile.TemporaryDirectory(prefix='dunlin-knowledge-vector-') as tmp:
    root = Path(tmp)
    data, other, work = root/'data', root/'other', root/'work'
    for directory in (data, other, work):
        directory.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(data))
    assert store

    def request(op, *, api=sdk.dc_knowledge_vector_call, opened=None, error=None, **fields):
        raw = api(opened or store, json.dumps(dict(op=op, **fields)).encode())
        assert raw
        try:
            response = json.loads(C.string_at(raw))
        finally:
            sdk.dc_free(raw)
        if error:
            assert response == {'ok': False, 'error': error}, (op, response)
        else:
            assert response['ok'], (op, response)
        return response.get('data')

    def knowledge(op, **fields):
        return request(op, api=sdk.dc_knowledge_call, **fields)

    def sql(statement, fields=()):
        with fixture_connect(str(data/'conversations.sqlite')) as connection:
            return connection.execute(statement, fields).fetchall()

    def read(node='doc:chunk:0', scope='global', scope_id='', **fields):
        return request('read', node=node, scope=scope, scopeID=scope_id, **fields)

    def settle(job, **fields):
        return request('commit', job=job['job'], ticket=job['ticket'], **fields)

    document = dict(id='doc', name='Source', text='A separate current source',
                    scope='global', scopeID='')
    model = dict(model='fixture/model@1', dimensions=2)
    coefficients = [0.3, -0.8]
    try:
        request('next', error='identity_not_bound')
        assert sdk.dc_bind_identity(store, b'principal')
        request('next', error='vector_model_not_configured')
        assert request('usage') == dict(bytes=0, quota=64*1024*1024, overQuota=False)
        request('quota', bytes=0, error='invalid_vector_quota')
        request('configure', api=sdk.dc_workspace_request, **model, error='unsupported_operation')
        request('configure', **dict(model, dimensions=4097), error='invalid_vector_model')
        first_model = request('configure', **model)
        assert first_model['generation'] == 1
        assert request('configure', **model) == first_model

        doc = knowledge('knowledge.add', **document)
        job = request('next')
        assert job['text'] == document['text'] and job['node'] == 'doc:chunk:0' and not job['remove']
        read(error='vector_not_found')
        for invalid in ([1], [1, '0'], [0, 0]):
            settle(job, vector=invalid, error='invalid_vector')
        malformed = json.dumps(dict(op='commit', job=job['job'], ticket=job['ticket']))
        malformed = malformed[:-1] + ',"vector":[1e309,1]}'
        raw = sdk.dc_knowledge_vector_call(store, malformed.encode())
        assert raw
        try:
            assert not json.loads(C.string_at(raw))['ok']
        finally:
            sdk.dc_free(raw)
        assert request('next') == job

        separate = sdk.dc_open(os.fsencode(other))
        assert separate
        try:
            assert sdk.dc_bind_identity(separate, b'principal')
            request('configure', opened=separate, **model)
            knowledge('knowledge.add', opened=separate, **document)
            independent = request('next', opened=separate)
            assert independent['job'] == job['job'] and independent['text'] == job['text']
            settle(job, opened=separate, vector=coefficients, error='stale_vector_job')
        finally:
            sdk.dc_close(separate)

        knowledge('knowledge.index.pause', value=True)
        request('next', error='knowledge_index_paused')
        settle(job, vector=coefficients, error='knowledge_index_paused')
        knowledge('knowledge.index.pause', value=False)
        sql("CREATE TRIGGER owned_fail_ack BEFORE DELETE ON knowledge_index_outbox"
            " BEGIN SELECT RAISE(ABORT,'fixture rejects acknowledgement'); END")
        settle(job, vector=coefficients, error='storage_error')
        assert request('next') == job and sql('SELECT count(*) FROM knowledge_vectors') == [(0,)]
        sql('DROP TRIGGER owned_fail_ack')

        # Mutate only the canonical document revision. The same queue job must
        # now produce a different ticket, even though its chunk and bytes agree.
        sql("UPDATE graph_nodes SET revision=revision+1 WHERE id='doc'")
        settle(job, vector=coefficients, error='stale_vector_job')
        current = request('next')
        assert current['job'] == job['job'] and current['ticket'] != job['ticket']
        assert request('quota', bytes=1) == dict(bytes=0, quota=1, overQuota=False)
        settle(current, vector=coefficients, error='vector_quota_exceeded')
        assert request('next') == current and sql('SELECT count(*) FROM knowledge_vectors') == [(0,)]
        assert request('usage') == dict(bytes=0, quota=1, overQuota=False)
        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(data))
        assert store and request('next') == current
        assert request('usage') == dict(bytes=0,quota=1,overQuota=False)
        request('quota', bytes=256)
        settle(current, vector=coefficients)
        settle(current, vector=coefficients, error='stale_vector_job')
        assert read()['vector'] == coefficients and request('next') == {}
        assert request('usage')['bytes'] == sql('SELECT length(CAST(coefficients AS BLOB)) FROM knowledge_vectors')[0][0]

        project = request('projects.create', api=sdk.dc_workspace_request,
                          id='scope', name='Scope', path=str(work), instructions='', model='',
                          policy='noTools', context=[])
        doc = knowledge('knowledge.move', id='doc', revision=doc['revision']+1, scope='project', scopeID='scope')
        read(error='vector_not_found')
        read(scope='project', scope_id='scope', error='vector_not_found')
        pending = request('next')
        previous_payload = sql('SELECT coefficients FROM knowledge_vectors')
        assert request('quota',bytes=1)['overQuota']
        settle(pending, vector=coefficients, error='vector_quota_exceeded')
        assert request('next') == pending and sql('SELECT coefficients FROM knowledge_vectors') == previous_payload
        request('quota',bytes=256)
        settle(pending, vector=coefficients)
        read(error='vector_not_found')
        assert read(scope='project', scope_id='scope')['vector'] == coefficients
        request('projects.remove', api=sdk.dc_workspace_request, id='scope', mode='keep',
                revision=project['revision'])
        read(scope='project', scope_id='scope', error='invalid_vector_scope')
        removed = request('next')
        assert removed['remove'] and 'text' not in removed

        second_model = request('configure', model='fixture/model@2', dimensions=3)
        assert second_model['generation'] == 2
        settle(removed, error='stale_vector_job')
        assert sql('SELECT count(*) FROM knowledge_vectors') == [(0,)]
        assert request('usage')['bytes'] == 0
        cleanup = request('next')
        assert cleanup['job'] == removed['job'] and cleanup['remove']
        settle(cleanup, vector=[1, 2, 3], error='invalid_vector')
        settle(cleanup)
        assert request('next') == {}

        assert sdk.dc_add_chat(store, b'chat', b'Source', os.fsencode(work))
        source='original conversation'
        sql("UPDATE chats SET state=? WHERE id='chat'",
            (json.dumps({'active':False,'messages':[{'role':'user','content':source}]}),))
        memory = knowledge('memory.create', id='memory', subject='principal', kind='fact',
                           scope='global', scopeID='', text='An explicitly stored source',
                           sourceChat='chat', sourceSequence=0,
                           sourceHash=hashlib.sha256(source.encode()).hexdigest())
        assert request('next')['remove']
        knowledge('memory.update', id='memory', revision=memory['revision'], status='confirmed')
        active = request('next')
        assert active['text'] == 'An explicitly stored source'
        knowledge('memory.source.policy', chat='chat', enabled=False)
        settle(active, vector=[1, 2, 3], error='stale_vector_job')
        remove = request('next')
        assert remove['remove'] and 'text' not in remove
        settle(remove)
        read(node='memory',error='vector_not_found')
        knowledge('memory.source.policy', chat='chat', enabled=True)
        settle(request('next'), vector=[1, 2, 3])
        assert read(node='memory')['vector'] == [1, 2, 3]
        assert knowledge('knowledge.search', query='explicitly', scope='global', scopeID='')[0]['id']=='memory'

        # A clock-driven expiry must hide a vector even when no graph write or
        # outbox trigger ran after publication.
        expires = int(time.time())+4
        ephemeral = knowledge('memory.create', id='ephemeral', subject='principal', kind='fact',
                              scope='global', scopeID='', text='Temporary memory', expiresAt=expires)
        knowledge('memory.update', id='ephemeral', revision=ephemeral['revision'], status='confirmed')
        settle(request('next'), vector=[1, 2, 3])
        assert read(node='ephemeral')['vector'] == [1, 2, 3]
        time.sleep(max(0,expires-time.time()+0.1))
        assert request('next') == {}
        read(node='ephemeral',error='vector_not_found')
        assert request('quota',bytes=7) == dict(bytes=14,quota=7,overQuota=True)
        request('sweep',limit=65,error='invalid_vector_sweep_limit')
        knowledge('knowledge.index.pause',value=True)
        first = request('sweep',limit=1)
        assert first['visited']==1 and first['removed']==0 and first['after']>0
        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(data))
        assert store and request('usage')['overQuota']
        request('quota',bytes=21)
        knowledge('knowledge.index.pause',value=False)
        newer = knowledge('memory.create', id='newer', subject='principal', kind='fact',
                          scope='global', scopeID='', text='Added during the cleanup pass')
        knowledge('memory.update', id='newer', revision=newer['revision'], status='confirmed')
        settle(request('next'), vector=[1,2,3])
        knowledge('knowledge.index.pause',value=True)
        assert request('quota',bytes=14) == dict(bytes=21,quota=14,overQuota=True)
        sql("CREATE TRIGGER owned_fail_sweep BEFORE DELETE ON knowledge_vectors WHEN OLD.node='ephemeral'"
            " BEGIN SELECT RAISE(ABORT,'fixture rejects deletion'); END")
        request('sweep',limit=1,error='storage_error')
        assert request('usage')['bytes'] == 21
        sql('DROP TRIGGER owned_fail_sweep')
        second = request('sweep',limit=1)
        assert second['visited']==1 and second['removed']==1 and second['after']>first['after']
        assert request('sweep',limit=1) == dict(visited=0,removed=0,after=0)
        assert request('usage') == dict(bytes=14,quota=14,overQuota=False)
        assert read(node='memory')['vector'] == [1,2,3]
        assert read(node='newer')['vector'] == [1,2,3]
    finally:
        sdk.dc_close(store)

print('PASS model/store binding, scope and expiry, atomic rollback and stale vector work rejection')
print('PASS durable payload quota, bounded expiry cleanup and cleanup rollback while paused')
