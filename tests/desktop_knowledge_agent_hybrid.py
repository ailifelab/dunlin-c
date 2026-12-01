"""Authorize loopback embeddings and inspect citations on the actual Agent model wire."""
import ctypes as C
import http.server
import json
import os
import subprocess
from socketserver import ThreadingMixIn
from pathlib import Path
import sys
import tempfile
import threading

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
Request = C.CFUNCTYPE(P, P, C.c_int, S)
Release = C.CFUNCTYPE(None, P, P)
Cancelled = C.CFUNCTYPE(C.c_int, P)
Credential = C.CFUNCTYPE(C.c_int, P, S, C.POINTER(P))
Event = C.CFUNCTYPE(None, P, S, S)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', P), ('cancelled', P)]


class Callbacks(C.Structure):
    _fields_ = [('request', Request), ('release', Release), ('embed', P), ('cancelled', Cancelled)]


for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], C.c_int), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_knowledge_call', [P, S], P), ('dc_knowledge_vector_call', [P, S], P),
    ('dc_workspace_request', [P, S], P), ('dc_messages', [P, S], P),
    ('dc_run_message_with_knowledge', [P, S, S, S, P, S, S, P, P, S], P),
    ('dc_local_index_prepare_agent', [C.POINTER(Callbacks), P, S, S, Credential], P),
    ('dc_knowledge_snapshot_valid_for_chat', [P, S, P], C.c_int),
    ('json_tokener_parse', [S], P), ('json_object_put', [P], C.c_int),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def raw_result(ptr):
    assert ptr
    try:
        return C.string_at(ptr)
    finally:
        sdk.dc_free(ptr)


def call(store, api, op, **values):
    result = json.loads(raw_result(api(store, encode(dict(op=op, **values)))))
    assert result['ok'], (op, result)
    return result.get('data')


class FixtureServer(ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Fixture(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if self.path == '/v1/embeddings':
            self.server.embeddings.append((self.headers.get('Authorization'), payload))
            result = {'object': 'list', 'model': payload['model'],
                      'data': [{'object': 'embedding', 'index': 0, 'embedding': [1.0, 0.0]}]}
        else:
            self.server.turns.append(payload)
            result = {'choices': [{'index': 0, 'message': {'role': 'assistant', 'content': 'fixture answer'},
                                   'finish_reason': 'stop'}]}
        data = encode(result)
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def exercise(root, server):
    vector, knowledge, workspace = sdk.dc_knowledge_vector_call, sdk.dc_knowledge_call, sdk.dc_workspace_request
    for directory in ('state', 'other-state', 'work', 'inside', 'outside'):
        (root / directory).mkdir(mode=0o700)
    store = sdk.dc_open(str(root / 'state').encode())
    other = sdk.dc_open(str(root / 'other-state').encode())
    assert store and other
    token = C.create_string_buffer(b'fixture-local-token')
    model_lookups = []
    auth_available = True
    cancelled_flag = False

    @Request
    def route(context, trusted, wire):
        assert trusted
        req = json.loads(wire)
        assert req['op'] == 'agent.query.settings'
        return vector(context, wire)

    @Release
    def release(_, raw):
        sdk.dc_free(raw)

    @Cancelled
    def cancelled(_):
        return int(cancelled_flag)

    @Credential
    def credential(_, model, out):
        model_lookups.append(model)
        if auth_available:
            out[0] = C.addressof(token)
        return 1

    host = Callbacks(route, release, None, cancelled)

    def prepare(db, prompt, chat=b'primary'):
        ptr = sdk.dc_local_index_prepare_agent(C.byref(host), db, chat, prompt.encode(), credential)
        return raw_result(ptr) if ptr else None

    cfg = {'base_url': f'http://127.0.0.1:{server.server_port}/v1', 'model': 'fixture-chat',
           'protocol': 'chat', 'stream': False, 'max_tokens': 128, 'desktop_tools': 'noTools',
           'desktop_knowledge': {'memory': True, 'rag': True}}

    def send(db, prompt, packet=None, chat=b'primary'):
        return json.loads(raw_result(sdk.dc_run_message_with_knowledge(
            db, chat, encode(cfg), prompt.encode() if prompt else None, None, None, None, None, None, packet)))

    def turn(db, prompt, packet=None, chat=b'primary'):
        result = send(db, prompt, packet, chat)
        assert result['status'] == 'completed', result
        text = next(m['content'] for m in reversed(server.turns[-1]['messages'])
                    if m['role'] == 'user')
        assert text.startswith(prompt), text
        assert 'queryBinding' not in text and 'fixture-local-token' not in text and '"vector"' not in text
        refs = json.loads(text.splitlines()[-1])['references'] if '\n' in text else []
        return {r['id']: r for r in refs}

    def add(db, id, scope, scope_id, content, coefficient):
        call(db, knowledge, 'knowledge.add', id=id, scope=scope, scopeID=scope_id, name=id, text=content)
        job = call(db, vector, 'next')
        assert job['node'] == id + ':chunk:0', job
        call(db, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficient)

    def move(db, chat, project):
        call(db, workspace, 'chats.update', id=chat, field='project', value=project)

    try:
        for db in (store, other):
            assert sdk.dc_bind_identity(db, b'alice')
            assert sdk.dc_add_chat(db, b'primary', b'Primary', str(root / 'work').encode())
            assert sdk.dc_add_chat(db, b'sibling', b'Sibling', str(root / 'work').encode())
            for project in ('inside', 'outside'):
                call(db, workspace, 'projects.create', id=project, name=project, path=str(root / project),
                     instructions='', model='', policy='noTools', context=[])
            move(db, 'primary', 'inside')
        assert prepare(store, 'beacon guidance') is None
        assert not server.embeddings and not model_lookups
        for db in (store, other):
            call(db, vector, 'local.configure', enabled=True, port=server.server_port, ipv6=False,
                 wireModel='fixture-embedding', version='r1', dimensions=2, requiresBearer=True)
        add(store, 'term', 'global', '', 'A beacon reports a visible hazard.', [0, 1])
        add(store, 'relevant', 'project', 'inside', '航灯照亮海港。', [1, 0])
        add(store, 'private', 'project', 'outside', 'An unrelated private harbor lamp.', [1, 0])
        add(other, 'another', 'project', 'inside', 'Another owner store semantic source.', [1, 0])
        memory = call(store, knowledge, 'memory.create', id='memory', text='Remember fixture preference.',
                      subject='alice', kind='fact', scope='chat', scopeID='primary')
        call(store, knowledge, 'memory.update', id='memory', revision=memory['revision'], status='confirmed')
        p = 'beacon guidance'
        packet = prepare(store, p)
        assert packet and set(json.loads(packet)) == {'model', 'generation', 'epoch', 'queryBinding', 'vector'}
        assert server.embeddings == [('Bearer fixture-local-token', {'model': 'fixture-embedding', 'input': p,
                                                                     'encoding_format': 'float'})]
        assert len(model_lookups) == 1
        refs = turn(store, p, packet)
        assert set(refs) == {'term:chunk:0', 'relevant:chunk:0', 'memory'}, refs
        hit = refs['relevant:chunk:0']
        assert hit['sourceLocation'] == dict(document='relevant', documentRevision=1,
                                             startByte=0, endByte=len(hit['text'].encode()))
        messages = json.loads(raw_result(sdk.dc_messages(store, b'primary')))
        assert messages[0]['content'] == p and len(messages) == 2
        assert set(turn(store, p, packet, b'sibling')) == {'term:chunk:0'}
        assert not turn(other, p, packet)
        assert set(turn(store, 'Another beacon question', packet)) == {'term:chunk:0', 'memory'}
        cfg['desktop_knowledge']['rag'] = False
        assert set(turn(store, p, packet)) == {'memory'}
        cfg['desktop_knowledge']['rag'] = True
        snapshot = sdk.json_tokener_parse(encode({'owner': 'alice', 'references': [hit]}))
        assert snapshot
        try:
            assert sdk.dc_knowledge_snapshot_valid_for_chat(store, b'primary', snapshot)
            assert not sdk.dc_knowledge_snapshot_valid_for_chat(store, b'sibling', snapshot)
            move(store, 'primary', 'outside')
            assert not sdk.dc_knowledge_snapshot_valid_for_chat(store, b'primary', snapshot)
            assert set(turn(store, p, packet)) == {'term:chunk:0', 'memory'}
            move(store, 'primary', 'inside')
        finally:
            sdk.json_object_put(snapshot)
        auth_available = False
        assert not prepare(store, p) and len(server.embeddings) == 1
        auth_available = True
        cancelled_flag = True
        assert not prepare(store, p) and len(server.embeddings) == 1
        cancelled_flag = False
        def interrupt(prompt, packet):
            nonlocal store
            sdk.dc_close(store)
            store = None
            process = subprocess.run([sys.executable, '-B', __file__, sys.argv[1], '--interrupt'],
                input=encode(dict(state=str(root / 'state'), config=cfg, prompt=prompt, packet=json.loads(packet))),
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert process.returncode == 73, (process.returncode, process.stdout, process.stderr)
            store = sdk.dc_open(str(root / 'state').encode())
            assert store

        resume_prompt = 'beacon recovery'
        resume_packet = prepare(store, resume_prompt)
        assert resume_packet
        start = len(server.turns)
        interrupt(resume_prompt, resume_packet)
        assert not prepare(store, resume_prompt), 'active chat performed an embedding preflight'
        assert len(server.embeddings) == 2
        resumed = send(store, None)
        assert resumed['status'] == 'completed' and len(server.turns) == start + 1, resumed
        assert '航灯照亮海港。' in json.dumps(server.turns[-1], ensure_ascii=False)

        denied_packet = prepare(store, resume_prompt)
        assert denied_packet
        interrupt(resume_prompt, denied_packet)
        count = len(server.turns)
        rows = call(store, knowledge, 'knowledge.list', scope='project', scopeID='inside')['rows']
        doc = next(row for row in rows if row['id'] == 'relevant')
        call(store, knowledge, 'knowledge.remove', id='relevant', revision=doc['revision'])
        denied = send(store, None)
        assert denied['status'] == 'failed' and len(server.turns) == count, denied

        call(store, knowledge, 'knowledge.index.pause', value=True)
        assert set(turn(store, p, packet, b'sibling')) == {'term:chunk:0'}
        assert not prepare(store, p, b'sibling') and len(server.embeddings) == 3
        public = json.loads(raw_result(workspace(store, encode(dict(op='agent.query.settings', chat='primary', query=p)))))
        assert public == {'ok': False, 'error': 'unsupported_operation'}, public
        print('PASS actual Agent model request, project/chat/store/prompt/paused fences, RAG off, cancellation, credential and source proofs, hard-stop recovery reuses and revalidates sources')
    finally:
        sdk.dc_close(other)
        if store:
            sdk.dc_close(store)


if __name__ == '__main__':
    if sys.argv[2:] == ['--interrupt']:
        task = json.load(sys.stdin)
        db = sdk.dc_open(os.fsencode(task['state']))
        assert db

        @Event
        def exit_on_commit(_, topic, __):
            if topic == b'chat.commit':
                os._exit(73)

        hooks = Hooks(None, exit_on_commit, None, None)
        reply = sdk.dc_run_message_with_knowledge(db, b'primary', encode(task['config']),
            task['prompt'].encode(), C.byref(hooks), None, None, None, None, encode(task['packet']))
        raise AssertionError(raw_result(reply))


    with tempfile.TemporaryDirectory(prefix='dunlin-agent-hybrid-') as temporary:
        with FixtureServer(('127.0.0.1', 0), Fixture) as server:
            server.embeddings, server.turns = [], []
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                exercise(Path(temporary), server)
            finally:
                server.shutdown()
                worker.join()
