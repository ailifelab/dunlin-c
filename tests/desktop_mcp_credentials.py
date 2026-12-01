"""Owned HTTPS peer and injected vault for desktop MCP credential admission."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import secrets
import socketserver
import ssl
import sys
import tempfile
import threading

P, S = C.c_void_p, C.c_char_p
sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
cert, key = sys.argv[2:4]
LOAD = C.CFUNCTYPE(C.c_int, P, S, S, C.POINTER(P))
SAVE = C.CFUNCTYPE(C.c_int, P, S, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', LOAD), ('save', SAVE)]

class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', APPROVE), ('cancelled', P)]


for name, args, result in (
    ('dc_open', [S], P), ('dc_open_agent_worker', [P], P), ('dc_close', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_free', [P], None),
    ('dc_mcp_set_vault', [P, C.POINTER(Vault)], None),
    ('dc_mcp_save_bearer', [P, S, S, S], C.c_int),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, C.POINTER(Hooks)], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result
strdup = C.CDLL(None).strdup
strdup.argtypes, strdup.restype = [S], P
valid = secrets.token_urlsafe(24).encode()
rejected = secrets.token_urlsafe(24).encode()
requests, stored, lookups = [], {}, []
model_steps, approved, model_errors = [], [], []
foreign_endpoint = ''
doc = 'fixture://owned/secure'


@LOAD
def load(_, identity, binding, result):
    lookups.append((identity, binding))
    value = stored.get(binding)
    if value is not None:
        result[0] = strdup(value)
    return 1


@SAVE
def save(_, identity, binding, value):
    if value is None:
        stored.pop(binding, None)
    else:
        stored[binding] = value
    return 1


class Peer(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        authorization = self.headers.get('Authorization', '').encode()
        expected = b'Bearer ' + valid
        method = request['method']
        requests.append((self.server.server_port, self.path, method, bool(authorization), authorization == expected))
        if self.path == '/redirect':
            self.send_response(307)
            self.send_header('Location', foreign_endpoint + '/public')
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if self.path == '/secure' and authorization != expected:
            self.send_response(401)
            self.send_header('WWW-Authenticate', 'Bearer realm="owned"')
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if 'id' not in request:
            self.send_response(202)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if method == 'initialize':
            result = dict(protocolVersion='2025-11-25', capabilities={'resources': {}},
                          serverInfo=dict(name='owned', version='1'))
        elif method == 'resources/read' and request['params'] == {'uri': doc}:
            result = {'contents': [dict(uri=doc, text='owned protected document')]}
        else:
            self.send_error(422)
            return
        payload = json.dumps(dict(jsonrpc='2.0', id=request['id'], result=result)).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            raw = self.rfile.read(int(self.headers['Content-Length']))
            assert valid not in raw and rejected not in raw and not self.headers.get('Authorization')
            request = json.loads(raw)
            assert self.path == '/v1/chat/completions'
            if request['messages'][-1]['role'] == 'tool':
                assert json.loads(request['messages'][-1]['content']) == {
                    'serverName': 'docs', 'contents': [{'uri': doc, 'text': 'owned protected document'}]}
                message = dict(role='assistant', content='Observed protected resource')
                finish = 'stop'
            else:
                name, = [entry['function']['name'] for entry in request['tools']
                         if entry['function']['name'].startswith('mcp__resource_read_')]
                message = dict(role='assistant', content=None, tool_calls=[dict(
                    id='fixture-authenticated-read', type='function',
                    function=dict(name=name, arguments=json.dumps({'uri': doc})))])
                finish = 'tool_calls'
            model_steps.append(finish)
            payload = json.dumps({'choices': [dict(index=0, message=message, finish_reason=finish)]}).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            model_errors.append(type(error).__name__)
            self.send_error(500)


@APPROVE
def approve_read(_, name, arguments):
    args = json.loads(arguments)
    approved.append((name, args))
    return name.startswith(b'mcp__resource_read_') and args == {'uri': doc}


def start(server):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return 'https://127.0.0.1:' + str(server.server_port)


def operation(store, op, **kwargs):
    request = json.dumps(dict(op=op, **kwargs)).encode()
    raw = sdk.dc_workspace_request(store, request)
    assert raw
    try:
        encoded = C.string_at(raw)
        assert valid not in encoded and rejected not in encoded
        return json.loads(encoded)
    finally:
        sdk.dc_free(raw)


def configure(store, name, url, auth):
    settings = operation(store, 'mcp.list')['data']
    return operation(store, 'mcp.save', revision=settings['revision'], servers=[
        dict(serverName=name, url=url, authentication=auth, enabled=True,
             transport='streamable-http', toolCallTimeoutMs=3000)])


def read(store, name='docs'):
    return operation(store, 'mcp.resources.read', serverName=name, uri=doc)


def set_token(store, name, url, secret):
    return sdk.dc_mcp_save_bearer(store, name.encode(), url.encode(), secret)


with tempfile.TemporaryDirectory(prefix='dunlin-mcp-vault-') as temporary, \
        Server(('127.0.0.1', 0), Peer) as primary, Server(('127.0.0.1', 0), Peer) as foreign, \
        Server(('127.0.0.1', 0), Model) as model:
    direct_endpoint = start(primary)
    foreign_endpoint = start(foreign)
    threading.Thread(target=model.serve_forever, daemon=True).start()
    target = direct_endpoint + '/secure'
    first = Path(temporary) / 'first'
    second = Path(temporary) / 'second'
    for directory in (first, second):
        directory.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(first))
    other = sdk.dc_open(os.fsencode(second))
    assert store and other
    vault = Vault(None, load, save)
    try:
        assert not configure(store, 'docs', target.replace('https:', 'http:'), 'bearer')['ok']
        assert not set_token(store, 'docs', target, valid)
        assert configure(store, 'docs', target, 'bearer')['ok']
        unavailable = operation(store, 'mcp.probe')
        diagnostic = unavailable['diagnostic']
        assert not unavailable['ok'] and unavailable['error'] == 'mcp_credential_unavailable'
        assert diagnostic['code'] == diagnostic['error'] == unavailable['error']
        assert diagnostic['serverName'] == 'docs' and diagnostic['phase'] == 'initialize'
        assert read(store)['error'] == 'mcp_credential_unavailable' and not requests
        sdk.dc_mcp_set_vault(store, C.byref(vault))
        sdk.dc_mcp_set_vault(other, C.byref(vault))
        assert read(store)['error'] == 'mcp_credential_unavailable' and not requests
        assert not set_token(store, 'docs', foreign_endpoint + '/secure', valid)
        assert not set_token(store, 'docs', target, b'invalid\r\nOther: value')
        assert not stored
        assert set_token(store, 'docs', target, rejected)
        assert read(store)['error'] == 'mcp_auth_required', requests
        assert set_token(store, 'docs', target, valid)
        assert operation(store, 'mcp.probe')['ok']
        result = read(store)
        assert result['ok'] and result['data'] == [dict(uri=doc, text='owned protected document')], (result, requests)
        project = Path(temporary) / 'project'
        project.mkdir(mode=0o700)
        assert sdk.dc_add_chat(store, b'chat', b'Fixture', os.fsencode(project))
        profile = dict(base_url='http://127.0.0.1:{}/v1'.format(model.server_port), model='fixture',
                       protocol='chat', stream=False, desktop_tools='ask')
        hooks = Hooks(None, None, approve_read, None)
        began = len(requests)
        raw = sdk.dc_run(store, b'chat', json.dumps(profile).encode(), b'Read the protected fixture', C.byref(hooks))
        assert raw
        try:
            result = json.loads(C.string_at(raw))
        finally:
            sdk.dc_free(raw)
        assert result['status'] == 'completed' and result['text'] == 'Observed protected resource', (result, model_errors)
        assert model_steps == ['tool_calls', 'stop'] and len(approved) == 1
        assert len([row for row in requests[began:] if row[2] == 'resources/read' and row[-1]]) == 1
        worker = sdk.dc_open_agent_worker(store)
        assert worker
        try:
            assert read(worker)['ok']
        finally:
            sdk.dc_close(worker)
        saved_key, = stored
        before = len(requests)
        assert configure(other, 'docs', target, 'bearer')['ok']
        assert read(other)['error'] == 'mcp_credential_unavailable' and len(requests) == before
        assert lookups[-1][0] == os.fsencode(second) and lookups[-1][1] != saved_key
        assert configure(store, 'docs', foreign_endpoint + '/secure', 'bearer')['ok']
        assert read(store)['error'] == 'mcp_credential_unavailable' and len(requests) == before
        assert configure(store, 'docs', direct_endpoint + '/public', 'none')['ok']
        before_lookups = len(lookups)
        assert read(store)['ok'] and len(lookups) == before_lookups
        public = [row for row in requests if row[1] == '/public']
        assert public and all(not row[3] for row in public)
        redirect = direct_endpoint + '/redirect'
        assert configure(store, 'docs', redirect, 'bearer')['ok']
        assert set_token(store, 'docs', redirect, valid)
        count = len(requests)
        assert not read(store)['ok']
        assert len(requests) == count + 1 and requests[-1] == (primary.server_port, '/redirect', 'initialize', True, True)
        assert set_token(store, 'docs', redirect, None)
        assert configure(store, 'docs', target, 'bearer')['ok']
        assert set_token(store, 'docs', target, None)
        assert read(store)['error'] == 'mcp_credential_unavailable' and not stored
    finally:
        sdk.dc_close(other)
        sdk.dc_close(store)
        for service in (primary, foreign, model):
            service.shutdown()
    for directory in (first, second):
        for path in directory.glob('*.sqlite*'):
            contents = path.read_bytes()
            assert valid not in contents and rejected not in contents and saved_key not in contents
    print('PASS HTTPS bearer admission, protected workspace and approved Agent reads, rejected token, worker reuse, endpoint/identity isolation, no redirect, deletion, and no persisted fixture secret')
