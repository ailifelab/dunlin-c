"""Bounded related context through exact lexical hits and the model request."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import sys
import tempfile
import threading

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, parameters, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], C.c_int), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_knowledge_call', [P, S], P), ('dc_workspace_request', [P, S], P),
    ('dc_run', [P, S, S, S, P], P),
    ('dc_knowledge_snapshot_valid', [P, P], C.c_int), ('json_tokener_parse', [S], P),
    ('json_object_put', [P], C.c_int),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = parameters, result


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def result(raw):
    assert raw
    try:
        value = json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)
    return value


requests = []


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        payload = encode(dict(choices=[dict(index=0, finish_reason='stop',
                                            message=dict(role='assistant', content='fixture reply'))]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


with tempfile.TemporaryDirectory(prefix='dunlin-rag-graph-') as tmp, http.server.HTTPServer(
        ('127.0.0.1', 0), Peer) as peer:
    worker = threading.Thread(target=peer.serve_forever, daemon=True)
    worker.start()
    root = Path(tmp)
    state, work, other = root/'state', root/'work', root/'other'
    for path in (state, work, other):
        path.mkdir(mode=0o700)
    db = sdk.dc_open(os.fsencode(state))
    assert db and sdk.dc_bind_identity(db, b'fixture')

    def call(function, op, **fields):
        reply = result(function(db, encode(dict(op=op, **fields))))
        assert reply['ok'], (op, reply)
        return reply.get('data')

    def knowledge(op, **fields):
        return call(sdk.dc_knowledge_call, op, **fields)

    def search(query, scope='global', scope_id='', related=True):
        return knowledge('knowledge.search', scope=scope, scopeID=scope_id, query=query,
                         related=related)

    try:
        for name, directory in (('public', work), ('foreign', other)):
            call(sdk.dc_workspace_request, 'projects.create', id=name, name=name, path=str(directory),
                 instructions='', model='', policy='noTools', context=[])
        assert sdk.dc_add_chat(db, b'chat', b'owned', os.fsencode(work))

        content = 'saturnmarker ' + 'x ' * 1020 + 'ADJACENT_FOLLOW_UP ' + 'y ' * 1300
        doc = knowledge('knowledge.add', id='base', name='Visible source', text=content,
                        scope='global', scopeID='')
        knowledge('knowledge.add', id='private', name='Other project', text='PRIVATE_GRAPH_TEXT',
                  scope='project', scopeID='foreign')
        knowledge('knowledge.add', id='unrelated', name='Other document', text='UNRELATED_GRAPH_TEXT',
                  scope='global', scopeID='')
        with sqlite3.connect(str(state/'conversations.sqlite')) as sql:
            sql.execute("INSERT INTO graph_edges(source,type,target,owner,created) VALUES"
                        "('private:chunk:0','partOf','base','fixture',1),"
                        "('unrelated:chunk:0','partOf','base','fixture',1)")
        direct = search('saturnmarker', related=False)
        assert [hit['id'] for hit in direct] == ['base:chunk:0'], direct
        hit, sibling = search('saturnmarker')
        assert hit == direct[0]
        assert sibling['id'] == 'base:chunk:1' and sibling['relatedTo'] == hit['id'], sibling
        assert sibling['sourceLocation']['document'] == 'base'
        span = sibling['sourceLocation']
        original = content.encode()[span['startByte']:span['endByte']].decode()
        assert sibling['body']['text'] == original and 'ADJACENT_FOLLOW_UP' in original
        assert search('noindexedtermhere') == []
        assert search('PRIVATE_GRAPH_TEXT') == []

        config = dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                      model='owned', protocol='chat', stream=False, desktop_tools='noTools',
                      desktop_knowledge={'memory': False, 'rag': True})
        for prompt in ('saturnmarker', 'noindexedtermhere'):
            assert result(sdk.dc_run(db, b'chat', encode(config), prompt.encode(), None))['status']=='completed'
        projected = requests[0]['messages'][-1]['content']
        material = json.loads(projected.splitlines()[-1])
        refs = material['references']
        assert [r['id'] for r in refs] == [hit['id'], sibling['id']]
        assert refs[1]['relatedTo'] == refs[0]['id'] and refs[1]['sourceLocation'] == span
        assert len(encode(refs)) <= 8192
        def valid(selection):
            payload = sdk.json_tokener_parse(encode(dict(owner='fixture', references=selection)))
            assert payload
            try:
                return bool(sdk.dc_knowledge_snapshot_valid(db, payload))
            finally:
                sdk.json_object_put(payload)
        assert valid(refs) and not valid(refs[1:])
        assert 'PRIVATE_GRAPH_TEXT' not in projected and 'UNRELATED_GRAPH_TEXT' not in projected
        assert 'ADJACENT_FOLLOW_UP' not in json.dumps(requests[1])

        moved = knowledge('knowledge.move', id=doc['id'], revision=doc['revision'],
                          scope='project', scopeID='foreign')
        assert moved['revision'] > doc['revision'] and search('saturnmarker') == []
        assert [row['id'] for row in search('saturnmarker','project','foreign')] == [hit['id'], sibling['id']]
        for number in range(22):
            knowledge('knowledge.add', id='limit-'+str(number), name='Bound fixture',
                      text='boundedmarker visible '+str(number), scope='global', scopeID='')
        saturated = search('boundedmarker')
        assert len(saturated) == 20 and all('relatedTo' not in row for row in saturated)
        assert result(sdk.dc_run(db, b'chat', encode(config), b'boundedmarker', None))['status']=='completed'
        bounded = json.loads(requests[-1]['messages'][-1]['content'].splitlines()[-1])
        assert len(bounded['references']) == 4 and bounded['partial']

        criteria = dict(query='boundedmarker', scope='global', scopeID='', kind='chunk', related=True)
        first = knowledge('knowledge.search.page', **criteria)
        second = knowledge('knowledge.search.page', **criteria, cursor=first['next'])
        found = first['rows'] + second['rows']
        assert len(first['rows']) == 20 and len(second['rows']) == 2 and 'next' not in second
        assert [row['id'] for row in found] == ['limit-{}:chunk:0'.format(n) for n in reversed(range(22))]
        assert not first['related'] and not second['related']
        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(state))
        assert db
        continued = encode(dict(op='knowledge.search.page', **criteria, cursor=first['next']))
        assert result(sdk.dc_knowledge_call(db, continued)) == {'ok': True, 'data': second}
        independent = root/'independent'
        independent.mkdir(mode=0o700)
        separate = sdk.dc_open(os.fsencode(independent))
        assert separate
        try:
            assert sdk.dc_bind_identity(separate, b'fixture')
            wrong_store = result(sdk.dc_knowledge_call(separate, continued))
            assert wrong_store == {'ok': False, 'error': 'invalid_search_cursor'}, wrong_store
        finally:
            sdk.dc_close(separate)
        supplemental = knowledge('knowledge.search.page', **dict(criteria, query='saturnmarker',
                                  scope='project', scopeID='foreign'))
        assert [row['id'] for row in supplemental['rows']] == ['base:chunk:0']
        assert [row['id'] for row in supplemental['related']] == ['base:chunk:1']

        def bad_page(expected, **fields):
            reply = result(sdk.dc_knowledge_call(db, encode(dict(op='knowledge.search.page', **fields))))
            assert not reply['ok'] and reply['error'] == expected, reply

        for changes in (dict(query='unrelated'), dict(kind='memory'), dict(related=False),
                        dict(scope='project', scopeID='foreign')):
            bad_page('invalid_search_cursor', **dict(criteria, cursor=first['next'], **changes))
        bad_page('invalid_search_cursor', **dict(criteria, cursor=first['next'][:-1] + 'X'))
        knowledge('knowledge.reindex', id='limit-0', revision=1)
        bad_page('stale_search_cursor', **dict(criteria, cursor=first['next']))
        refreshed = knowledge('knowledge.search.page', **criteria)
        knowledge('knowledge.move', id='limit-1', revision=1, scope='project', scopeID='foreign')
        bad_page('stale_search_cursor', **dict(criteria, cursor=refreshed['next']))
        relisted = knowledge('knowledge.search.page', **criteria)
        remaining = knowledge('knowledge.search.page', **criteria, cursor=relisted['next'])
        assert [row['id'] for row in remaining['rows']] == ['limit-0:chunk:0']

        for n in range(23):
            item = knowledge('memory.create', id='page-memory-' + str(n), text='boundedmarker memory',
                             subject='fixture', kind='fact', scope='global', scopeID='',
                             expiresAt=1 if n == 22 else 0)
            knowledge('memory.update', id=item['id'], revision=item['revision'], status='confirmed')
        memories = dict(criteria, kind='memory', related=False)
        page = knowledge('knowledge.search.page', **memories)
        end = knowledge('knowledge.search.page', **memories, cursor=page['next'])
        assert [row['id'] for row in page['rows'] + end['rows']] == [
            'page-memory-' + str(n) for n in reversed(range(22))]
        assert not page['related'] and not end['related'] and 'next' not in end

        # Identical bytes and scope do not make two documents interchangeable.
        # Carry legacy cross-document edges into each maintenance operation.
        content = 'maintenancemarker ' + 'visible ' * 300
        target = knowledge('knowledge.add', id='target', name='Maintenance target',
                           text=content, scope='global', scopeID='')
        knowledge('knowledge.add', id='twin', name='Independent same-content source',
                  text=content, scope='global', scopeID='')
        graph_file = state/'conversations.sqlite'
        with sqlite3.connect(str(graph_file)) as sql:
            sql.execute("INSERT INTO graph_edges(source,type,target,owner,created) VALUES"
                        "('twin:chunk:0','partOf','target','fixture',1),"
                        "('private:chunk:0','partOf','target','fixture',1)")
            sql.execute("DELETE FROM knowledge_fts WHERE node IN ('target:chunk:0','twin:chunk:0')")

        def index_count(chunk):
            with sqlite3.connect(str(graph_file)) as sql:
                return sql.execute("SELECT count(*) FROM knowledge_fts WHERE node=?", (chunk,)).fetchone()[0]

        def node_metadata(chunk):
            return knowledge('graph.get', id=chunk)

        untouched = {chunk: node_metadata(chunk) for chunk in ('twin:chunk:0', 'private:chunk:0')}
        knowledge('knowledge.reindex', id=target['id'], revision=target['revision'])
        assert index_count('target:chunk:0') == 1
        assert index_count('twin:chunk:0') == 0, 'Reindex restored an unrelated document chunk'

        with sqlite3.connect(str(graph_file)) as sql:
            sql.execute("CREATE TRIGGER reject_chunk_move BEFORE UPDATE OF scope_id ON graph_nodes "
                        "WHEN NEW.id='target:chunk:1' "
                        "BEGIN SELECT RAISE(ABORT,'fixture transaction failure'); END")
        failed = result(sdk.dc_knowledge_call(db, encode(dict(
            op='knowledge.move', id=target['id'], revision=target['revision'],
            scope='project', scopeID='public'))))
        assert not failed['ok'] and failed['error'] == 'storage_error', failed
        assert node_metadata('target') == target and node_metadata('target:chunk:0')['scope'] == 'global'
        assert index_count('target:chunk:0') == 1
        with sqlite3.connect(str(graph_file)) as sql:
            sql.execute('DROP TRIGGER reject_chunk_move')

        target = knowledge('knowledge.move', id=target['id'], revision=target['revision'],
                           scope='project', scopeID='public')
        assert node_metadata('target:chunk:0')['scopeID'] == 'public'
        assert all(node_metadata(chunk) == row for chunk, row in untouched.items())
        assert any(row['id'] == 'target:chunk:0' for row in search('maintenancemarker','project','public'))
        assert all(not row['id'].startswith('target:') for row in search('maintenancemarker'))

        # Test deletion with another same-scope edge present, so scope checks alone cannot pass.
        knowledge('knowledge.move', id='twin', revision=1, scope='project', scopeID='public')
        knowledge('knowledge.reindex', id='twin', revision=2)
        twin = node_metadata('twin:chunk:0')
        knowledge('knowledge.remove', id=target['id'], revision=target['revision'])
        assert index_count('target:chunk:0') == 0
        assert index_count('twin:chunk:0') == 1 and node_metadata('twin:chunk:0') == twin
        assert node_metadata('private:chunk:0') == untouched['private:chunk:0']

        # The middle hit has equidistant neighbors. Prefer the following
        # fragment and fall back to the preceding one if its link is absent.
        text = 'x ' * 1350 + 'middleneighborprobe ' + 'y ' * 1510
        ordered = knowledge('knowledge.add', id='ordered', name='Three neighboring chunks',
                            text=text, scope='global', scopeID='')
        seed, following = search('middleneighborprobe')
        assert seed['id'] == 'ordered:chunk:1'
        assert following['id'] == 'ordered:chunk:2' and following['relatedTo'] == seed['id']
        seed_offset = seed['sourceLocation']['startByte']
        assert following['sourceLocation']['startByte'] - seed_offset == 1792
        with sqlite3.connect(str(graph_file)) as sql:
            sql.execute("DELETE FROM graph_edges WHERE source='ordered:chunk:2' "
                        "AND type='partOf' AND target='ordered'")
        same_seed, preceding = search('middleneighborprobe')
        assert same_seed == seed and preceding['id'] == 'ordered:chunk:0'
        assert seed_offset - preceding['sourceLocation']['startByte'] == 1792
        with sqlite3.connect(str(graph_file)) as sql:
            sql.execute("INSERT INTO graph_edges(source,type,target,owner,created) VALUES "
                        "('ordered:chunk:2','partOf','ordered','fixture',1)")
        assert search('middleneighborprobe') == [seed, following]
        ordered = knowledge('knowledge.move', id=ordered['id'], revision=ordered['revision'],
                            scope='project', scopeID='foreign')
        assert search('middleneighborprobe') == []
        project_seed, project_neighbor = search('middleneighborprobe', 'project', 'foreign')
        assert project_seed['id'] == seed['id'] and project_neighbor['id'] == following['id']
        location = project_neighbor['sourceLocation']
        assert location['documentRevision'] == ordered['revision']
        assert project_neighbor['body']['text'].encode() == text.encode()[location['startByte']:location['endByte']]
        knowledge('knowledge.remove', id=ordered['id'], revision=ordered['revision'])
        assert search('middleneighborprobe', 'project', 'foreign') == []
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        worker.join()

print('PASS direct seed, bounded verified neighbor, forged links, scope, and real request projection')
print('PASS document maintenance uses canonical source; stale links and transaction failure leave foreign chunks untouched')
print('PASS stable search pages, reopen continuity, independent store binding, linked evidence and stale cursors')
