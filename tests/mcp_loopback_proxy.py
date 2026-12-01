#!/usr/bin/env python3
"""Exercise literal loopback and remote HTTPS with owned proxy settings."""
from contextlib import contextmanager
import ctypes as C
import http.server
import json
import os
import socket
import socketserver
import sys
import threading
import time


class IO(C.Structure):
    _fields_ = [(name, C.c_void_p) for name in ('user', 'send', 'receive', 'close')]


Now = C.CFUNCTYPE(C.c_uint64, C.c_void_p)
Cancelled = C.CFUNCTYPE(C.c_int, C.c_void_p)


class Control(C.Structure):
    _fields_ = [('user', C.c_void_p), ('now', Now), ('cancel', Cancelled),
                ('deadline', C.c_uint64)]


lib = C.CDLL(sys.argv[1])
lib.dc_mcp_http_io.argtypes = [C.c_char_p, C.POINTER(C.c_char_p), C.POINTER(IO)]
lib.dc_mcp_http_io.restype = C.c_int
lib.dc_mcp_open.argtypes = [C.POINTER(IO), C.c_void_p]
lib.dc_mcp_open.restype = C.c_void_p
lib.dc_mcp_initialize.argtypes = [C.c_void_p, C.POINTER(Control)]
lib.dc_mcp_initialize.restype = C.c_int
lib.dc_mcp_resources.argtypes = [C.c_void_p, C.POINTER(Control), C.POINTER(C.c_void_p)]
lib.dc_mcp_resources.restype = C.c_int
lib.dc_mcp_close.argtypes = [C.c_void_p]
lib.dc_mcp_close.restype = None
system = C.CDLL(None)
system.free.argtypes = [C.c_void_p]
system.free.restype = None
now = Now(lambda _: int(time.monotonic() * 1000))


class QuietHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass


class Proxy(QuietHandler):
    def respond(self):
        self.server.observed.append(self.command)
        self.send_error(502)

    do_POST = respond
    do_CONNECT = respond


class Resource(QuietHandler):
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        method = request['method']
        self.server.observed.append(method)
        if method == 'notifications/initialized':
            if self.path == '/reject':
                self.send_error(400)
                return
            self.server.initializing.set()
            # Run this POST and the next request on independent server threads.
            # A client which pipelines them can reach resources before readiness.
            time.sleep(0.3)
            self.send_response(202)
            self.send_header('Content-Length', '0')
            self.server.initialized.set()
            self.end_headers()
            return
        if method == 'initialize':
            result = {'protocolVersion': '2025-11-25', 'capabilities': {'resources': {}},
                      'serverInfo': {'name': 'owned', 'version': '1'}}
        elif method == 'resources/list':
            if not self.server.initialized.is_set():
                self.server.early_request = True
                self.send_error(409)
                return
            result = {'resources': [{'uri': 'owned:loopback', 'name': 'Owned'}]}
        else:
            self.send_error(400)
            return
        reply = json.dumps({'jsonrpc': '2.0', 'id': request['id'], 'result': result}).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class IPv6Server(Server):
    address_family = socket.AF_INET6


@contextmanager
def peer(server_class, address, handler):
    with server_class((address, 0), handler) as instance:
        instance.observed = []
        instance.initializing = threading.Event()
        instance.initialized = threading.Event()
        instance.early_request = False
        worker = threading.Thread(target=instance.serve_forever, daemon=True)
        worker.start()
        try:
            yield instance
        finally:
            instance.shutdown()
            worker.join()


def request_resources(url, timeout=5000, cancel=None):
    io = IO()
    assert lib.dc_mcp_http_io(url.encode(), None, C.byref(io))
    client = lib.dc_mcp_open(C.byref(io), None)
    assert client
    result = C.c_void_p()
    callback = Cancelled(lambda _: cancel is not None and cancel.is_set())
    control = Control(None, now, callback, now(None) + timeout)
    try:
        status = lib.dc_mcp_initialize(client, C.byref(control))
        if status == 0:
            status = lib.dc_mcp_resources(client, C.byref(control), C.byref(result))
        return status, json.loads(C.string_at(result)) if result else None
    finally:
        if result:
            system.free(result)
        lib.dc_mcp_close(client)


with peer(Server, '127.0.0.1', Proxy) as proxy:
    proxy_url = f'http://127.0.0.1:{proxy.server_port}'
    for name in ('http_proxy', 'https_proxy', 'all_proxy', 'HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY'):
        os.environ[name] = proxy_url
    os.environ['no_proxy'] = os.environ['NO_PROXY'] = ''
    for server_type, bind, host in (
        (Server, '127.0.0.1', '127.0.0.1'),
        (IPv6Server, '::1', '[::1]'),
    ):
        with peer(server_type, bind, Resource) as server:
            status, rows = request_resources(f'http://{host}:{server.server_port}/mcp')
            assert status == 0 and rows == [{'uri': 'owned:loopback', 'name': 'Owned'}], (
                host, status, rows, server.observed, server.early_request, proxy.observed)
            assert server.observed == ['initialize', 'notifications/initialized', 'resources/list']
            assert proxy.observed == [], (host, proxy.observed)
    for path, timeout, cancel_when_notified, expected in (
        ('reject', 5000, False, 4), ('timeout', 200, False, 5), ('cancel', 5000, True, 6),
    ):
        with peer(Server, '127.0.0.1', Resource) as server:
            cancellation = server.initializing if cancel_when_notified else None
            status, rows = request_resources(f'http://127.0.0.1:{server.server_port}/{path}',
                                             timeout, cancellation)
            assert status == expected and rows is None, (path, status, rows)
            assert server.observed == ['initialize', 'notifications/initialized'], server.observed
            assert not server.early_request and not proxy.observed
    status, rows = request_resources('https://mcp-fixture.invalid/mcp')
    assert status != 0 and rows is None
    assert proxy.observed == ['CONNECT'], proxy.observed

print('PASS literal IPv4 and IPv6 MCP resources stay direct; nonloopback HTTPS still uses the configured proxy')
print('PASS delayed initialization acknowledgement gates resources; rejection, deadline and cancellation prevent requests')
