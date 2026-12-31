#!/usr/bin/env python3
"""Drive the pinned DSH and C Desktop MCP clients over one owned HTTP fixture."""
import ctypes
import http.server
import json
import socket
from socketserver import ThreadingMixIn
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sdk, reference, output, scratch = (Path(arg).resolve() for arg in sys.argv[1:5])
local_only = '--c-faults-only' in sys.argv[5:]
fault_probe = local_only or '--faults' in sys.argv[5:]
require_notice = '--expect-cancel-notice' in sys.argv[5:]
faults = ('cycle', 'budget', 'cancel', 'auth', 'disconnect')
cancel_arrived = threading.Event()
cancel_release = threading.Event()
errors = []
requests = []
cancel_request_ids = []
doc = 'fixture://owned/doc'
text = 'owned text 文档'
blob = 'AAE='
mime = 'application/octet-stream'
cases = [dict(id=f'{server}-{case}') for server in ('docs', 'mixed')
         for case in ('catalog', 'templates', 'read', 'missing', 'tools')]

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        if self.path == '/cancel-arrived':
            self.send_response(204 if cancel_arrived.is_set() else 404)
            self.end_headers()
            return
        self.send_error(405)

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            method = request['method']
            params = request.get('params', {})
            requests.append((self.path, method, params))
            rid = request.get('id')
            if rid is None:
                self.send_response(202)
                self.end_headers()
                return
            response = {'jsonrpc': '2.0', 'id': rid}
            if method == 'server/discover':
                response['error'] = {'code': -32601, 'message': 'method not found'}
            elif method == 'initialize':
                caps = {'resources': {}}
                if self.path == '/mixed':
                    caps['tools'] = {}
                value = dict(protocolVersion='2025-11-25', capabilities=caps,
                             serverInfo={'name': 'fixture', 'version': '1'})
            elif method == 'tools/list':
                assert self.path == '/mixed'
                value = {'tools': [{'name': 'echo', 'inputSchema': {'type': 'object'}}]}
            elif method in ('resources/list', 'resources/templates/list'):
                template = method == 'resources/templates/list'
                cursor = params.get('cursor')
                assert cursor in (None, 'next'), params
                key, field = ('resourceTemplates', 'uriTemplate') if template else ('resources', 'uri')
                tail = ('{id}' if not cursor else '{ref}') if template else ('doc' if not cursor else 'other')
                value = {key: [{'name': tail, field: 'fixture://owned/' + tail}]}
                if self.path == '/cycle':
                    visits = sum(path == self.path and kind == method for path, kind, _ in requests)
                    value = {'resources': [{'name': f'page-{visits}',
                                            'uri': f'fixture://owned/{visits}'}],
                             'nextCursor': 'next'}
                    if visits >= 6:
                        response['error'] = {'code': -32002, 'message': 'owned fixture page ceiling'}
                elif cursor is None:
                    value['nextCursor'] = 'next'
            else:
                assert method == 'resources/read', request
                if params['uri'] != doc:
                    response['error'] = {'code': -32002, 'message': 'resource missing'}
                value = {'contents': [{'uri': doc, 'text': text},
                                      {'uri': 'fixture://owned/blob', 'blob': blob, 'mimeType': mime}]}
                if self.path == '/auth':
                    self.send_response(401)
                    self.send_header('WWW-Authenticate', 'Bearer realm="owned-fixture"')
                    self.send_header('Content-Length', '0')
                    self.end_headers()
                    return
                if self.path == '/disconnect':
                    self.connection.shutdown(socket.SHUT_RDWR)
                    self.close_connection = True
                    return
                if self.path == '/budget':
                    value = {'contents': [{'uri': doc, 'text': 'x' * (512 * 1024)}]}
                if self.path == '/cancel':
                    release = cancel_release
                    cancel_request_ids.append(rid)
                    cancel_arrived.set()
                    release.wait(4)
            if 'error' not in response:
                response['result'] = value
            body = json.dumps(response).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as exc:
            errors.append(repr(exc))
            self.send_error(500)


class FixtureServer(ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def dunlin(endpoint, isolated, default_budget=False):
    lib = ctypes.CDLL(str(sdk))
    ptr, string = ctypes.c_void_p, ctypes.c_char_p
    for name, args, result in (
        ('dc_open', [string], ptr), ('dc_close', [ptr], None), ('dc_free', [ptr], None),
        ('dc_workspace_request', [ptr, string], ptr),
    ):
        function = getattr(lib, name)
        function.argtypes, function.restype = args, result
    db = lib.dc_open(bytes(isolated))
    assert db
    trace = []

    def send(operation, **args):
        result = lib.dc_workspace_request(db, json.dumps(dict(op=operation, **args)).encode())
        assert result
        try:
            return json.loads(ctypes.string_at(result))
        finally:
            lib.dc_free(result)

    def record(id, accepted, **fields):
        trace.append(dict(id=id, accepted=accepted, **fields))

    try:
        for server in (('budget',) if default_budget else ('docs', 'mixed')):
            settings = send('mcp.list')
            assert settings['ok']
            config = dict(serverName=server, enabled=True, transport='streamable-http',
                          url=f'{endpoint}/{server}', toolCallTimeoutMs=3000)
            saved = send('mcp.save', revision=settings['data']['revision'], servers=[config])
            assert saved['ok'], saved
            if default_budget:
                # 用真实桌面默认限额读取同一份资源，保留小限额拒绝用例。
                result = send('mcp.resources.read', serverName=server, uri=doc)
                assert result['ok'], result.get('error')
                item, = result['data']
                assert item['text'] == 'x' * (512 * 1024)
                record(server, True, textBytes=len(item['text'].encode()))
                continue
            start = len(requests)
            for operation, id, key in [('list', 'catalog', 'uri'), ('templates', 'templates', 'uriTemplate')]:
                result = send('mcp.resources.' + operation, serverName=server)
                assert result['ok'], result
                record(f'{server}-{id}', True, uris=[row[key] for row in result['data']])
            result = send('mcp.resources.read', serverName=server, uri=doc)
            assert result['ok'], result
            textual, binary = result['data']
            record(f'{server}-read', True, text=textual['text'], blob=binary['blob'], mime=binary['mimeType'])
            refused = send('mcp.resources.read', serverName=server, uri='fixture://owned/missing')
            assert not refused['ok'] and refused['error'] == 'mcp_resource_rejected', refused
            record(f'{server}-missing', False)
            # A probe exercises the tool negotiation without calling a remote tool.
            before = len(requests)
            probe = send('mcp.probe')
            assert probe['ok'], probe
            queried = any(method == 'tools/list' for _, method, _ in requests[before:])
            assert queried == (server == 'mixed')
            assert any(row['alias'] == 'mcp__mixed__echo' for row in probe['data']) == queried
            record(f'{server}-tools', queried)
            assert all(path == '/' + server for path, _, _ in requests[start:])
        return trace
    finally:
        lib.dc_close(db)


def assert_pagination(wire):
    for path in ('/docs', '/mixed'):
        for operation in ('resources/list', 'resources/templates/list'):
            assert [params.get('cursor') for target, method, params in wire
                    if target == path and method == operation] == [None, 'next']


def dunlin_faults(endpoint):
    lib = ctypes.CDLL(str(sdk))
    ptr, string, size = ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t
    now_callback = ctypes.CFUNCTYPE(ctypes.c_uint64, ptr)
    cancel_callback = ctypes.CFUNCTYPE(ctypes.c_int, ptr)

    class Control(ctypes.Structure):
        _fields_ = [('user', ptr), ('now', now_callback), ('cancel', cancel_callback),
                    ('deadline', ctypes.c_uint64)]

    class IO(ctypes.Structure):
        _fields_ = [(field, ptr) for field in ('user', 'send', 'receive', 'close')]

    class Limits(ctypes.Structure):
        _fields_ = [(field, size) for field in ('message', 'total', 'tools', 'pages')]

    for name, args, result in (
        ('dc_mcp_http_io_limits', [string, ptr, size, size, ctypes.POINTER(IO)], ctypes.c_int),
        ('dc_mcp_open', [ctypes.POINTER(IO), ctypes.POINTER(Limits)], ptr),
        ('dc_mcp_close', [ptr], None),
        ('dc_mcp_initialize', [ptr, ctypes.POINTER(Control)], ctypes.c_int),
        ('dc_mcp_resources', [ptr, ctypes.POINTER(Control), ctypes.POINTER(ptr)], ctypes.c_int),
        ('dc_mcp_read_resource', [ptr, string, ctypes.POINTER(Control), ctypes.POINTER(ptr)], ctypes.c_int),
    ):
        function = getattr(lib, name)
        function.argtypes, function.restype = args, result
    now = now_callback(lambda _: int(time.monotonic() * 1000))
    trace = []
    for case in faults:
        cancel = cancel_callback(lambda _: case == 'cancel' and cancel_arrived.is_set())
        control = Control(None, now, cancel, now(None) + 3000)
        io = IO()
        limits = Limits(32768, 65536, 32, 8)
        assert lib.dc_mcp_http_io_limits(f'{endpoint}/{case}'.encode(), None, limits.message, limits.total, ctypes.byref(io))
        client = lib.dc_mcp_open(ctypes.byref(io), ctypes.byref(limits))
        assert client
        try:
            assert lib.dc_mcp_initialize(client, ctypes.byref(control)) == 0
            result = ptr()
            if case == 'cycle':
                status = lib.dc_mcp_resources(client, ctypes.byref(control), ctypes.byref(result))
            else:
                status = lib.dc_mcp_read_resource(client, doc.encode(), ctypes.byref(control), ctypes.byref(result))
            assert not result, (case, status)
            trace.append(dict(id=case, accepted=status == 0, status=status))
        finally:
            lib.dc_mcp_close(client)
    return trace


def assert_faults(upstream, current, reference_wire, dunlin_wire):
    assert [row['status'] for row in current] == [2, 9, 6, 10, 4]
    observations = [(dunlin_wire, 2, cancel_request_ids[-1], require_notice)]
    assert len(cancel_request_ids) == (1 if local_only else 2)
    if not local_only:
        assert [row['id'] for row in upstream] == list(faults)
        assert [row['accepted'] for row in upstream] == [False, True, False, False, False]
        assert upstream[0]['error'] == 'owned fixture page ceiling'
        assert upstream[1]['textBytes'] == 512 * 1024
        assert 'AbortError' in upstream[2]['error']
        observations.append((reference_wire, 6, cancel_request_ids[0], True))
    for wire, expected_pages, request_id, notice_required in observations:
        assert [params.get('cursor') for path, method, params in wire
                if (path, method) == ('/cycle', 'resources/list')] == [None] + ['next'] * (expected_pages - 1)
        for case in faults[1:]:
            reads = [params for path, method, params in wire
                     if (path, method) == ('/' + case, 'resources/read')]
            assert [params['uri'] for params in reads] == [doc], (case, reads)
        notices = [params['requestId'] for path, method, params in wire
                   if (path, method) == ('/cancel', 'notifications/cancelled')]
        if notice_required:
            assert notices == [request_id], (notices, request_id)


with FixtureServer(('127.0.0.1', 0), Peer) as server:
    runner = threading.Thread(target=server.serve_forever, daemon=True)
    runner.start()
    endpoint = f'http://127.0.0.1:{server.server_port}'
    try:
        command = ['node', str(Path(__file__).with_name('dsh_mcp_resources_trace.mjs')), str(reference), endpoint]
        if fault_probe:
            command.append('--faults')
        upstream = []
        if not local_only:
            node = subprocess.run(command, check=True, universal_newlines=True,
                                  stdout=subprocess.PIPE, timeout=25)
            upstream = [json.loads(line) for line in node.stdout.splitlines()]
        upstream_wire = requests.copy()
        requests.clear()
        if fault_probe:
            cancel_release.set()
            cancel_arrived.clear()
            cancel_release = threading.Event()
            current = dunlin_faults(endpoint)
            cancel_release.set()
            selected = [dict(id=case) for case in faults]
        else:
            assert_pagination(upstream_wire)
            with tempfile.TemporaryDirectory(prefix='mcp-store-', dir=scratch) as directory:
                current = dunlin(endpoint, Path(directory))
            assert_pagination(requests)
            selected = cases
        assert not errors, errors
        artifacts = [('inputs', selected), ('actual', current)]
        if not local_only:
            artifacts.append(('reference', upstream))
        for name, rows in artifacts:
            path = output.with_name(output.name + '-' + name + '.jsonl')
            path.write_text(''.join(json.dumps(row, ensure_ascii=False) + '\n' for row in rows))
        output.with_name(output.name + '-wire.json').write_text(json.dumps(
            {'reference': upstream_wire, 'actual': requests}, ensure_ascii=False, indent=2) + '\n')
        assert [row['id'] for row in current] == [row['id'] for row in selected]
        if not local_only:
            assert [row['id'] for row in upstream] == [row['id'] for row in selected]
        if fault_probe:
            assert_faults(upstream, current, upstream_wire, requests)
            if not local_only:
                requests.clear()
                with tempfile.TemporaryDirectory(prefix='mcp-default-', dir=scratch) as directory:
                    observed = dunlin(endpoint, Path(directory), default_budget=True)
                assert observed == [upstream[1]], observed
                assert [params['uri'] for _, name, params in requests if name == 'resources/read'] == [doc]
                assert not errors, errors
                for name, value in [('default', observed), ('default-wire', requests)]:
                    output.with_name(output.name + '-' + name + '.json').write_text(json.dumps(value) + '\n')
        else:
            assert upstream == current, (upstream, current)
    finally:
        cancel_release.set()
        server.shutdown()
        runner.join()
if fault_probe:
    scope = 'C HTTP' if local_only else 'pinned DSH and C HTTP'
    print(f'Checked {scope} resource fault observations.')
else:
    print('PASS pinned DSH and Dunlin resource-only and mixed discovery, resource and template pages, exact typed reads and rejected URI')
