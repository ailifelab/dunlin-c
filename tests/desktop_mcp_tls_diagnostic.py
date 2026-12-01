"""MCP workspace requests against a TLS peer outside the host trust store."""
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
Load = C.CFUNCTYPE(C.c_int, P, S, S, C.POINTER(P))
Save = C.CFUNCTYPE(C.c_int, P, S, S, S)


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', Load), ('save', Save)]


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_free', [P], None),
    ('dc_mcp_set_vault', [P, C.POINTER(Vault)], None),
    ('dc_mcp_save_bearer', [P, S, S, S], C.c_int),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result
strdup = C.CDLL(None).strdup
strdup.argtypes, strdup.restype = [S], P
vault = {}
token = secrets.token_urlsafe(24).encode()


@Load
def load(_, identity, binding, output):
    if binding in vault:
        output[0] = strdup(vault[binding])
    return 1


@Save
def save(_, identity, binding, value):
    vault[binding] = value
    return 1


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.server.posts += 1
        self.server.authorization |= self.headers.get('Authorization') is not None
        self.send_response(self.server.status)
        self.send_header('Content-Length', '0')
        self.end_headers()


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    tls = None
    attempts = 0
    posts = 0
    authorization = False
    status = 401

    def get_request(self):
        channel, address = super().get_request()
        self.attempts += 1
        if self.tls:
            try:
                channel.settimeout(3)
                channel = self.tls.wrap_socket(channel, server_side=True)
            except OSError:
                channel.close()
                raise
        return channel, address


with tempfile.TemporaryDirectory(prefix='mcp-tls-diagnostic-') as root, \
        Server(('127.0.0.1', 0), Peer) as tls, Server(('127.0.0.1', 0), Peer) as http:
    tls.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.tls.load_cert_chain(*sys.argv[2:4])
    workers = [threading.Thread(target=peer.serve_forever, daemon=True) for peer in (http, tls)]
    for worker in workers:
        worker.start()
    store = sdk.dc_open(os.fsencode(root))
    assert store
    hooks = Vault(None, load, save)
    sdk.dc_mcp_set_vault(store, C.byref(hooks))

    def request(op, **fields):
        raw = sdk.dc_workspace_request(store, json.dumps(dict(op=op, **fields)).encode())
        assert raw
        try:
            payload = C.string_at(raw)
            assert token not in payload
            return json.loads(payload)
        finally:
            sdk.dc_free(raw)

    def configure(endpoint, authentication):
        old = request('mcp.list')
        assert old['ok'], old
        server = dict(serverName='owned', transport='streamable-http', enabled=True,
                      url=endpoint, authentication=authentication, toolCallTimeoutMs=3000)
        assert request('mcp.save', revision=old['data']['revision'], servers=[server])['ok']

    try:
        endpoint = 'https://127.0.0.1:{}/mcp'.format(tls.server_port)
        configure(endpoint, 'bearer')
        assert request('mcp.probe')['error'] == 'mcp_credential_unavailable'
        assert tls.attempts == 0
        assert sdk.dc_mcp_save_bearer(store, b'owned', endpoint.encode(), token)
        for op, fields in (
            ('mcp.probe', {}),
            ('mcp.resources.list', {'serverName': 'owned'}),
            ('mcp.resources.templates', {'serverName': 'owned'}),
            ('mcp.resources.read', {'serverName': 'owned', 'uri': 'fixture://owned/doc'}),
        ):
            before = tls.attempts
            reply = request(op, **fields)
            assert tls.attempts == before + 1 and tls.posts == 0 and not tls.authorization
            assert not reply['ok'] and reply['error'] == 'mcp_tls_verification_failed', (op, reply)
            if op == 'mcp.probe':
                assert reply['diagnostic']['phase'] == 'initialize'
                assert reply['diagnostic']['code'] == reply['error']
        configure('http://127.0.0.1:{}/mcp'.format(http.server_port), 'none')
        for status in (401, 403):
            http.status = status
            assert request('mcp.probe')['error'] == 'mcp_auth_required'
        assert http.posts == 2 and not http.authorization
    finally:
        sdk.dc_close(store)
        for peer in (http, tls):
            peer.shutdown()
        for worker in workers:
            worker.join()

print('PASS TLS verification diagnosis through probe and resource operations, no HTTP or bearer sent; missing vault and HTTP 401/403 distinct')
