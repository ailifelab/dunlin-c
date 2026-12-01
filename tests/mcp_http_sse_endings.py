#!/usr/bin/env python3
"""Resource-only Streamable HTTP replay for SSE line boundaries."""
import ctypes as C
import http.server
import json
from pathlib import Path
from socketserver import ThreadingMixIn
import subprocess
import sys
import threading
import time

URI = 'fixture://owned/doc'
CONTENTS = [{'uri': URI, 'text': 'owned resource 文档'}]
ENDINGS = {'lf': b'\n', 'cr': b'\r', 'crlf': b'\r\n', 'truncated': b'\r\n'}
BOM = b'\xef\xbb\xbf'
REJECTED = ('truncated', 'late-bom', 'double-bom')


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if 'id' not in request:
            self.send_response(202)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if request['method'] == 'initialize':
            result = dict(protocolVersion='2025-11-25', capabilities={'resources': {}},
                          serverInfo={'name': 'fixture', 'version': '1'})
        else:
            assert request['method'] == 'resources/read' and request['params'] == {'uri': URI}
            result = {'contents': CONTENTS}

        payload = json.dumps(dict(jsonrpc='2.0', id=request['id'], result=result),
                             ensure_ascii=False).encode()
        mode = self.path[1:]
        content_type = 'application/json'
        if mode != 'json':
            content_type = 'text/event-stream'
            eol = ENDINGS.get(mode[4:] if mode.startswith('bom-') else mode, b'\r\n')
            final = b'' if mode == 'truncated' and request['method'] == 'resources/read' else eol
            data = b'data: ' + payload + eol + final
            if mode.startswith('bom-'):
                payload = BOM + data
            elif mode == 'late-bom' and request['method'] == 'resources/read':
                payload = b': fixture' + eol + BOM + data
            elif mode == 'double-bom' and request['method'] == 'resources/read':
                payload = BOM + BOM + data
            else:
                payload = b': fixture' + eol + data
        self.send_response(200)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        try:
            for index, byte in enumerate(payload):
                self.wfile.write(bytes([byte]))
                if (mode.startswith('bom-') and index < len(BOM) - 1) or (
                        byte == 13 and payload[index + 1:index + 2] == b'\n'):
                    # Allow the client to see CR and LF in different curl callbacks.
                    time.sleep(0.01)
        except (BrokenPipeError, ConnectionResetError):
            pass


class Server(ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def exercise(library, endpoint):
    lib = C.CDLL(str(Path(library).resolve()))
    pointer = C.c_void_p
    now_fn = C.CFUNCTYPE(C.c_uint64, pointer)

    class Control(C.Structure):
        _fields_ = [('user', pointer), ('now', now_fn), ('cancel', pointer), ('deadline', C.c_uint64)]

    class IO(C.Structure):
        _fields_ = [(name, pointer) for name in ('user', 'send', 'receive', 'close')]

    for name, args, result in (
        ('dc_mcp_http_io', [C.c_char_p, pointer, C.POINTER(IO)], C.c_int),
        ('dc_mcp_open', [C.POINTER(IO), pointer], pointer),
        ('dc_mcp_initialize', [pointer, C.POINTER(Control)], C.c_int),
        ('dc_mcp_read_resource', [pointer, C.c_char_p, C.POINTER(Control), C.POINTER(pointer)], C.c_int),
        ('dc_mcp_close', [pointer], None),
    ):
        function = getattr(lib, name)
        function.argtypes, function.restype = args, result
    free = C.CDLL(None).free
    free.argtypes, free.restype = [pointer], None
    now = now_fn(lambda _: int(time.monotonic() * 1000))
    for mode in ('json', 'lf', 'crlf', 'cr', *REJECTED, 'bom-lf', 'bom-crlf', 'bom-cr'):
        io = IO()
        assert lib.dc_mcp_http_io((endpoint + '/' + mode).encode(), None, C.byref(io))
        client = lib.dc_mcp_open(C.byref(io), None)
        assert client
        result = pointer()
        try:
            control = Control(None, now, None, now(None) + 3000)
            status = lib.dc_mcp_initialize(client, C.byref(control))
            assert status == 0, (mode, 'initialize', status)
            status = lib.dc_mcp_read_resource(client, URI.encode(), C.byref(control), C.byref(result))
            if mode in REJECTED:
                assert status != 0 and not result, (mode, status)
            else:
                assert status == 0 and result, (mode, 'read', status)
                assert json.loads(C.string_at(result)) == CONTENTS, mode
            print('PASS', mode, flush=True)
        finally:
            free(result)
            lib.dc_mcp_close(client)


if __name__ == '__main__':
    with Server(('127.0.0.1', 0), Peer) as server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        endpoint = 'http://127.0.0.1:{}'.format(server.server_port)
        try:
            if sys.argv[1] == '--reference':
                subprocess.run([*sys.argv[2:], endpoint], check=True, timeout=30)
            else:
                exercise(sys.argv[1], endpoint)
        finally:
            server.shutdown()
            thread.join()
