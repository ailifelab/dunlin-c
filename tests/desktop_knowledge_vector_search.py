"""Versioned similarity search through the trusted Desktop C API."""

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


def request(store, op, *, api=sdk.dc_knowledge_vector_call, error=None, **fields):
    raw = api(store, json.dumps(dict(op=op, **fields)).encode())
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


def knowledge(store, op, **fields):
    return request(store, op, api=sdk.dc_knowledge_call, **fields)


def project(store, project_id, path):
    return request(store, 'projects.create', api=sdk.dc_workspace_request,
                   id=project_id, name=project_id, path=str(path), instructions='',
                   model='', policy='noTools', context=[])


def publish(store, node, coefficients=None):
    work = request(store, 'next')
    assert work['node'] == node and work['remove'] == (coefficients is None), work
    fields = {} if coefficients is None else {'vector': coefficients}
    request(store, 'commit', job=work['job'], ticket=work['ticket'], **fields)


def add(store, name, coefficients, *, scope='global', scope_id='', content=None):
    doc = knowledge(store, 'knowledge.add', id=name, name=name, scope=scope,
                    scopeID=scope_id, text=content or f'fixture text for {name}')
    publish(store, name+':chunk:0', coefficients)
    return doc


def ids(result):
    return [row['id'] for row in result['rows']]


def search(store, **fields):
    base = dict(model='fixture/semantic@1', generation=1, vector=[1, 0],
                scope='global', scopeID='')
    return request(store, 'search', **dict(base, **fields))


def search_scopes(store, data, work, other_work):
    assert search(store)['rows'] == [] and not search(store)['indexing']
    search(store, api=sdk.dc_workspace_request, error='unsupported_operation')
    for pattern in ([0, 0], [1], ['1', 0], [True, 1]):
        search(store, vector=pattern, error='invalid_vector')
    for version in (0, True, 2**63 - 1):
        search(store, generation=version, error='stale_vector_model')
    search(store, generation=2**64 - 1, error='invalid_knowledge_json')
    search(store, limit=21, error='invalid_vector_search_options')
    search(store, kind='document', error='invalid_vector_search_options')
    search(store, scope='project', scopeID='absent', error='invalid_vector_scope')
    search(store, scope='global', scopeID='project', error='invalid_vector_scope')

    content = '前缀 · canonical source'
    add(store, 'z-tie', [1e-300, 0])
    first = add(store, 'a-tie', [1e300, 0], content=content)
    add(store, 'mid', [0.8, 0.6])
    add(store, 'orthogonal', [0, 1])
    add(store, 'negative', [-1, 0])
    result = search(store, vector=[1e300, 0])
    names = ['a-tie:chunk:0', 'z-tie:chunk:0', 'mid:chunk:0']
    assert ids(result) == names and not result['partial'] and not result['indexing'], result
    assert search(store, vector=[1e-300, 0]) == result
    assert ids(search(store, limit=1)) == names[:1]
    assert all(row['score'] == 1 for row in result['rows'][:2])
    assert abs(result['rows'][2]['score'] - 0.8) < 1e-12
    row = result['rows'][0]
    source = knowledge(store, 'knowledge.source',
                       **{key: row[key] for key in ('id', 'revision', 'sourceHash', 'scope', 'scopeID')})
    assert row['text'] == source['text'] == content
    assert row['sourceLocation'] == dict(document='a-tie', documentRevision=first['revision'],
                                         startByte=0, endByte=len(content.encode()))
    assert any(hit['id'] == row['id'] for hit in knowledge(store, 'knowledge.search',
                                                          query='canonical', scope='global', scopeID=''))
    print('PASS numeric bounds, stable ties, exact UTF-8 citations and lexical search')

    project_result = project(store, 'project', work)
    project(store, 'other-project', other_work)
    add(store, 'project-doc', [1, 0], scope='project', scope_id='project')
    add(store, 'private-doc', [1, 0], scope='project', scope_id='other-project')
    assert sdk.dc_add_chat(store, b'chat', b'Chat', os.fsencode(work))
    assert sdk.dc_add_chat(store, b'other-chat', b'Other', os.fsencode(other_work))
    conversation = 'fixture conversation reference'
    with fixture_connect(str(data/'conversations.sqlite')) as db:
        db.execute("UPDATE chats SET state=? WHERE id='chat'",
                   (json.dumps({'active':False,'messages':[{'role':'user','content':conversation}]}),))
    memory = knowledge(store, 'memory.create', id='chat-memory', subject='principal', kind='fact',
                       scope='chat', scopeID='chat', text='Confirmed chat memory',
                       sourceChat='chat', sourceSequence=0,
                       sourceHash=hashlib.sha256(conversation.encode()).hexdigest())
    knowledge(store, 'memory.update', id='chat-memory', revision=memory['revision'], status='confirmed')
    publish(store, 'chat-memory', [1, 0])
    assert ids(search(store)) == names
    scoped = dict(scope='project', scopeID='project')
    chat = dict(scope='chat', scopeID='chat', kind='memory')
    assert set(ids(search(store, **scoped))) == set(names+['project-doc:chunk:0'])
    assert set(ids(search(store, scope='project', scopeID='other-project'))) == set(names+['private-doc:chunk:0'])
    assert ids(search(store, **chat)) == ['chat-memory']
    assert ids(search(store, scope='chat', scopeID='other-chat')) == names
    assert ids(search(store, **dict(chat, kind='chunk'))) == names
    knowledge(store, 'memory.source.policy', chat='chat', enabled=False)
    assert not ids(search(store, **chat)) and search(store, **chat)['indexing']
    publish(store, 'chat-memory')
    knowledge(store, 'memory.source.policy', chat='chat', enabled=True)
    publish(store, 'chat-memory', [1, 0])
    assert ids(search(store, **chat)) == ['chat-memory']

    expires = int(time.time())+4
    item = knowledge(store, 'memory.create', id='expiry', subject='principal', kind='fact',
                     scope='chat', scopeID='chat', text='Ephemeral', expiresAt=expires)
    knowledge(store, 'memory.update', id='expiry', revision=item['revision'], status='confirmed')
    publish(store, 'expiry', [1, 0])
    assert ids(search(store, **chat)) == ['chat-memory', 'expiry']
    time.sleep(max(0, expires-time.time()+0.1))
    assert ids(search(store, **chat)) == ['chat-memory'] and not search(store, **chat)['indexing']
    print('PASS project and chat scopes, source policy and clock-driven expiry')

    knowledge(store, 'knowledge.move', id='a-tie', revision=first['revision'], **scoped)
    assert ids(search(store)) == names[1:]
    assert 'a-tie:chunk:0' not in ids(search(store, **scoped))
    assert search(store, **scoped)['indexing']
    publish(store, 'a-tie:chunk:0', [1, 0])
    assert 'a-tie:chunk:0' in ids(search(store, **scoped))
    with fixture_connect(str(data/'conversations.sqlite')) as db:
        db.execute("UPDATE graph_nodes SET revision=revision+1 WHERE id='a-tie'")
    assert 'a-tie:chunk:0' not in ids(search(store, **scoped))
    assert not search(store, **scoped)['indexing']
    request(store, 'projects.remove', api=sdk.dc_workspace_request, id='project', mode='keep',
            revision=project_result['revision'])
    search(store, **scoped, error='invalid_vector_scope')
    new_model = request(store, 'configure', model='fixture/semantic@2', dimensions=3)
    search(store, error='stale_vector_model')
    result = search(store, model=new_model['model'], generation=new_model['generation'], vector=[1,0,0])
    assert result['rows'] == [] and result['indexing']
    print('PASS queued moves, canonical revision, deleted scope and model generation')


def search_bound(store, work):
    project(store, 'project', work)
    add(store, 'old-strongest', [1, 0])
    for number in range(257):
        add(store, f'project-{number:03d}', [1, 1], scope='project', scope_id='project')
    globally = search(store)
    assert ids(globally) == ['old-strongest:chunk:0'] and not globally['partial']
    result = search(store, scope='project', scopeID='project', limit=2)
    assert ids(result) == ['project-001:chunk:0', 'project-002:chunk:0'], result
    assert result['partial'] and not result['indexing']
    print('PASS scope filters before candidate limit, with coverage reported separately')


with tempfile.TemporaryDirectory(prefix='dunlin-vector-search-') as tmp:
    root = Path(tmp)
    work, other_work = root/'workspace', root/'other-workspace'
    for directory in (work, other_work):
        directory.mkdir(mode=0o700)
    for name in ('main', 'separate', 'bounds'):
        data = root/name
        data.mkdir(mode=0o700)
        store = sdk.dc_open(os.fsencode(data))
        assert store
        try:
            principal = b'another-principal' if name == 'separate' else b'principal'
            assert sdk.dc_bind_identity(store, principal)
            request(store, 'configure', model='fixture/semantic@1', dimensions=2)
            if name == 'main':
                search_scopes(store, data, work, other_work)
            elif name == 'bounds':
                search_bound(store, work)
            else:
                assert search(store)['rows'] == []
                print('PASS independent identity and store')
        finally:
            sdk.dc_close(store)
