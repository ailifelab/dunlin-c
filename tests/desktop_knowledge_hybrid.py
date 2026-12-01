"""The store-bound native hybrid query route and canonical source provenance."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import connect as fixture_connect

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], C.c_int), ('dc_knowledge_call', [P, S], P),
    ('dc_knowledge_vector_call', [P, S], P), ('dc_workspace_request', [P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def call(store, op, *, api=sdk.dc_knowledge_vector_call, error=None, **fields):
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
    return call(store, op, api=sdk.dc_knowledge_call, **fields)


def configure(store):
    return call(store, 'local.configure', enabled=True, port=4321, ipv6=False,
                wireModel='fixture', version='r1', dimensions=2)


def add(store, name, content, vectors, scope='global', scope_id=''):
    knowledge(store, 'knowledge.add', id=name, name=name, text=content,
              scope=scope, scopeID=scope_id)
    for index, vector in enumerate(vectors):
        job = call(store, 'next')
        assert job['node'] == f'{name}:chunk:{index}', job
        call(store, 'commit', job=job['job'], ticket=job['ticket'], vector=vector)


def ids(result):
    return [row['id'] for row in result['rows']]


def exercise(store, other, root):
    query = dict(query='beacon', kind='chunk', scope='global', scopeID='', related=True)
    disabled = call(store, 'local.query.settings', **query)
    assert disabled == {'enabled': False}, disabled
    call(store, 'local.query.settings', api=sdk.dc_workspace_request,
         error='unsupported_operation', **query)
    call(store, 'local.query', api=sdk.dc_workspace_request,
         error='unsupported_operation', **query)
    call(store, 'local.query.settings', error='invalid_knowledge_query', **dict(query, scope='other'))
    call(store, 'local.query.settings', error='invalid_knowledge_query', **dict(query, query=''))
    call(store, 'local.query', error='invalid_knowledge_query', cursor='', **query)

    config = configure(store)
    assert configure(other)['epoch'] == config['epoch']
    add(store, 'term', 'A beacon that records wind', [[0, 1]])
    add(store, 'both', 'A beacon records temperature', [[0.9, 0.1]])
    semantic_text = 'A harbor lamp monitors temperature. ' + ' ' * 2012 + 'Unindexed neighbor.'
    add(store, 'meaning', semantic_text, [[1, 0], [0, 1]])
    work = root/'work'
    work.mkdir()
    project = call(store, 'projects.create', api=sdk.dc_workspace_request, id='private',
                   name='Private', path=str(work), instructions='', model='', policy='noTools', context=[])
    add(store, 'private', 'Another beacon', [[1, 0]], scope='project', scope_id='private')
    prepared = call(store, 'local.query.settings', **query)
    assert prepared['port'] == 4321 and prepared['epoch'] == config['epoch'] and prepared['enabled']
    release = {key: prepared[key] for key in ('queryBinding', 'epoch', 'model', 'generation')}
    with_vectors = dict(query, **release, vector=[1, 0])
    result = call(store, 'local.query', **with_vectors)
    assert ids(result) == ['both:chunk:0', 'meaning:chunk:0', 'term:chunk:0'], result
    assert result == call(store, 'local.query', **with_vectors)
    assert result['semantic'] == 'used'
    assert not result['vectorPartial'] and not result['lexicalPartial'] and not result['indexing']
    assert result['rows'][0]['match'] == 'both'
    assert result['rows'][1]['match'] == 'semantic' and result['rows'][2]['match'] == 'lexical'
    row = result['rows'][1]
    source = knowledge(store, 'knowledge.source',
                       **{key: row[key] for key in ('id', 'revision', 'sourceHash', 'scope', 'scopeID')})
    assert source['text'] == row['body']['text']
    assert row['sourceLocation'] == {key: source[key] for key in row['sourceLocation']}
    assert len(result['related']) == 1 and result['related'][0]['relatedTo'] == row['id']
    assert result['related'][0]['id'] == 'meaning:chunk:1'

    fallback = call(store, 'local.query', **query)
    assert fallback['semantic'] == 'not_requested' and ids(fallback) == ['both:chunk:0', 'term:chunk:0']
    assert not fallback['related']
    for vector in (None, [0, 0], [1], ['1', 0]):
        invalid = call(store, 'local.query', **dict(with_vectors, vector=vector))
        assert invalid['semantic'] == 'invalid' and ids(invalid) == ids(fallback)
    for fields in (dict(query='temperature'), dict(kind='memory'), dict(related=False),
                   dict(scope='project', scopeID='private'), dict(generation=-1), dict(epoch=-1)):
        assert call(store, 'local.query', **dict(with_vectors, **fields))['semantic'] == 'stale', fields
    assert call(other, 'local.query', **with_vectors)['semantic'] == 'stale'
    knowledge(store, 'knowledge.index.pause', value=True)
    assert call(store, 'local.query.settings', **query) == {'enabled': False}
    assert call(store, 'local.query', **with_vectors)['semantic'] == 'stale'
    knowledge(store, 'knowledge.index.pause', value=False)
    assert call(store, 'local.query', **with_vectors)['semantic'] == 'stale'

    prepared = call(store, 'local.query.settings', **query)
    fresh = dict(with_vectors, epoch=prepared['epoch'], queryBinding=prepared['queryBinding'])
    assert ids(call(store, 'local.query', **fresh)) == ids(result)
    with fixture_connect(str(root/'one'/'conversations.sqlite')) as db:
        db.execute("UPDATE graph_nodes SET revision=revision+1 WHERE id='meaning'")
    assert ids(call(store, 'local.query', **fresh)) == ids(fallback)
    knowledge(store, 'knowledge.move', id='meaning', revision=2, scope='project', scopeID='private')
    assert ids(call(store, 'local.query', **fresh)) == ids(fallback)
    scoped = dict(query, scope='project', scopeID='private')
    scoped_settings = call(store, 'local.query.settings', **scoped)
    scoped_vector = {key: scoped_settings[key] for key in ('queryBinding', 'epoch', 'model', 'generation')}
    assert 'private:chunk:0' in ids(call(store, 'local.query', **scoped, **scoped_vector, vector=[1, 0]))
    call(store, 'projects.remove', api=sdk.dc_workspace_request, id='private', mode='keep',
         revision=project['revision'])
    call(store, 'local.query', error='invalid_knowledge_query', **scoped, **scoped_vector, vector=[1, 0])
    call(store, 'local.configure', enabled=False)
    assert call(store, 'local.query', **fresh)['semantic'] == 'stale'
    assert ids(knowledge(store, 'knowledge.search.page', **query)) == ids(fallback)
    print('PASS native query binding, ranking, exact citations, graph expansion, isolation and fallback')

    bounded = dict(query, query='repeated', related=False)
    configure(other)
    for index in range(25):
        add(other, f'row-{index:02}', 'repeated words', [[1, 0]])
    settings = call(other, 'local.query.settings', **bounded)
    data = call(other, 'local.query', **bounded, vector=[1, 0],
                **{key: settings[key] for key in ('queryBinding', 'epoch', 'model', 'generation')})
    assert len(ids(data)) == len(set(ids(data))) == 20
    assert data['lexicalPartial'] and data['resultPartial'] and not data['vectorPartial']
    page = knowledge(other, 'knowledge.search.page', **bounded)
    assert len(ids(page)) == 20 and len(ids(knowledge(other, 'knowledge.search.page',
                                                     **bounded, cursor=page['next']))) == 5
    print('PASS bounded fusion and independent stable lexical paging')


def exercise_function_words(store):
    configure(store)
    function_word_query = dict(query='Where is a PASSAGE?', kind='chunk',
                               scope='global', scopeID='', related=False)
    add(store, 'relevant', 'Take the emergency stairs', [[1, 0]])
    add(store, 'function-word-only', 'A soft towel', [[0.8, 0.6]])
    original = ids(knowledge(store, 'knowledge.search.page', **function_word_query))
    assert original[0] == 'function-word-only:chunk:0', original
    query_settings = call(store, 'local.query.settings', **function_word_query)
    binding = {key: query_settings[key] for key in ('queryBinding', 'epoch', 'model', 'generation')}
    fused = call(store, 'local.query', **function_word_query, **binding, vector=[1, 0])
    assert ids(fused)[0] == 'relevant:chunk:0', fused
    assert next(row for row in fused['rows'] if row['id'] == 'function-word-only:chunk:0')['match'] == 'semantic'
    fallback = call(store, 'local.query', **function_word_query, **binding, vector=[0, 0])
    assert fallback['semantic'] == 'invalid' and ids(fallback) == original, fallback
    print('PASS function-word-only evidence gives no lexical boost in fusion and fallback retains it')


with tempfile.TemporaryDirectory(prefix='dunlin-hybrid-query-') as tmp:
    root = Path(tmp)
    stores = []
    try:
        for name in ('one', 'two', 'three'):
            path = root/name
            path.mkdir(mode=0o700)
            store = sdk.dc_open(os.fsencode(path))
            assert store
            stores.append(store)
            assert sdk.dc_bind_identity(store, b'principal')
        exercise(*stores[:2], root)
        exercise_function_words(stores[2])
    finally:
        for store in stores:
            sdk.dc_close(store)
