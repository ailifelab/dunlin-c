"""Loopback-only embedding transport and durable index integration."""

import ctypes as C
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import socket
from socketserver import ThreadingMixIn
import sys
import tempfile
import threading
import time

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
Cancel = C.CFUNCTYPE(I, P)


class Options(C.Structure):
    _fields_ = [('port', C.c_uint16), ('ipv6', I), ('timeout_ms', C.c_uint),
                ('bearer', S), ('context', P), ('cancelled', Cancel)]


def declare(name, args, result):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result
    return fn


generate = declare('dc_local_embedding_generate',
                   [C.POINTER(Options), S, S, C.c_size_t, C.POINTER(C.c_double)], I)
(OK, INVALID, CANCELLED, TIMEOUT, AUTH, HTTP, RESPONSE, TRANSPORT) = range(8)
model = b'fixture/embedding@1'
sample = '隔离语料 · synthetic text'.encode()
wire_result = dict(object='list', model=model.decode(),
                   data=[dict(object='embedding', index=0, embedding=[0.5, -1.25])])
fake_key = b'synthetic-fixture-secret'


class FixtureServer(ThreadingMixIn, HTTPServer):
    daemon_threads = True


class FixtureIPv6(FixtureServer):
    address_family = socket.AF_INET6


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        self.server.observed.append((self.path, self.headers.get('Authorization'), None))
        self.send_error(405)

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.observed.append((self.path, self.headers.get('Authorization'), payload))
        status, headers, body, delay = self.server.answer
        if delay:
            self.server.cancel_event.set()
            time.sleep(delay)
        self.send_response(status)
        for key, value in headers.items():
            self.send_header(key, value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


@contextmanager
def server(ipv6=False):
    srv = (FixtureIPv6 if ipv6 else FixtureServer)(('::1' if ipv6 else '127.0.0.1', 0), Handler)
    srv.observed = []
    srv.cancel_event = threading.Event()
    answer(srv)
    thread = threading.Thread(target=srv.serve_forever, kwargs={'poll_interval':0.02}, daemon=True)
    thread.start()
    try:
        yield srv
    finally:
        srv.shutdown()
        srv.server_close()
        thread.join()


def answer(srv, body=wire_result, status=200, headers=None, delay=0):
    data = body if isinstance(body, bytes) else json.dumps(body).encode()
    srv.answer = (status, {'Content-Type':'application/json', **(headers or {})}, data, delay)


def exercise(options, expected, *, text=sample, dimensions=2):
    output = (C.c_double*2)(88, 99)
    result = generate(C.byref(options), model, text, dimensions, output)
    assert result == expected, (result, expected)
    assert list(output) == ([0.5,-1.25] if expected == OK else [88,99]), list(output)


def response(vector, **fields):
    return {**wire_result, 'data':[dict(object='embedding', index=0, embedding=vector)], **fields}


def verify_wire(primary, sink):
    options = Options(primary.server_port, 0, 3000, fake_key, None, Cancel())
    for var in ('http_proxy','HTTP_PROXY','ALL_PROXY','all_proxy'):
        os.environ[var] = f'http://127.0.0.1:{sink.server_port}'
    os.environ['NO_PROXY'] = os.environ['no_proxy'] = ''
    exercise(options, OK)
    assert primary.observed == [('/v1/embeddings', 'Bearer '+fake_key.decode(),
                                 dict(model=model.decode(), input=sample.decode(), encoding_format='float'))]
    assert not sink.observed
    for status in (401, 403):
        answer(primary, status=status)
        exercise(options, AUTH)
    for status in (302, 307, 308):
        answer(primary, status=status, headers={'Location':f'http://127.0.0.1:{sink.server_port}/sink'})
        exercise(options, HTTP)
    assert not sink.observed
    answer(primary, status=500)
    exercise(options, HTTP)

    for body in (response([0,0]), response([1]), response([1,2,3]),
                 response([1,'2']), response([True,2]), response([None,2]),
                 response([1,2],model='unapproved'), response([1,2],data=[]),
                 response([1,2],data=[dict(index=1,embedding=[1,2])]),
                 b'{"model":"fixture/embedding@1","data":[{"index":0,"embedding":[1e309,1]}]}',
                 b'{"model":"x","model":"fixture/embedding@1","data":[{"index":0,"embedding":[1,1]}]}',
                 b'{}' + b' ' * 262144):
        answer(primary, body)
        exercise(options, RESPONSE)
    count = len(primary.observed)
    for text in (b'', b'\xff', b'a'*16385):
        exercise(options, INVALID, text=text)
    exercise(options, INVALID, dimensions=4097)
    options.bearer = b'bad\r\nheader'
    exercise(options, INVALID)
    options.bearer = None
    options.port = 0
    exercise(options, INVALID)
    options.port = primary.server_port
    assert len(primary.observed) == count

    options.cancelled = Cancel(lambda _: 1)
    exercise(options, CANCELLED)
    assert len(primary.observed) == count
    options.cancelled = Cancel(lambda _: primary.cancel_event.is_set())
    answer(primary, delay=1.2)
    exercise(options, CANCELLED)
    assert primary.cancel_event.is_set()
    options.cancelled = Cancel()
    options.timeout_ms = 70
    exercise(options, TIMEOUT)
    print('PASS strict local POST, Bearer, proxy and redirect exclusion, response limits, timeout and cancellation')


def verify_index(primary):
    dc_open = declare('dc_open', [S], P)
    close = declare('dc_close',[P],None)
    bind = declare('dc_bind_identity',[P,S],I)
    release = declare('dc_free',[P],None)
    knowledge = declare('dc_knowledge_call',[P,S],P)
    vector = declare('dc_knowledge_vector_call',[P,S],P)

    class Binding(C.Structure):
        _fields_ = [('enabled', I), ('model', S), ('generation', C.c_int64), ('dimensions', C.c_size_t)]

    Request = C.CFUNCTYPE(P,P,I,S)
    Release = C.CFUNCTYPE(None,P,P)
    Embed = C.CFUNCTYPE(I,P,C.POINTER(Binding),S,C.POINTER(C.c_double))

    class Callbacks(C.Structure):
        _fields_ = [('request',Request),('release',Release),('embed',Embed),('cancelled',Cancel)]

    tick = declare('dc_knowledge_index_tick',[C.POINTER(Binding),C.POINTER(Callbacks),P],I)
    with tempfile.TemporaryDirectory(prefix='dunlin-local-embedding-') as root:
        store = dc_open(os.fsencode(root))
        assert store and bind(store,b'fixture-principal')
        options = Options(primary.server_port,0,3000,None,None,Cancel())

        def request(api, op, **values):
            raw = api(store,json.dumps(dict(op=op,**values)).encode())
            assert raw
            try:
                response = json.loads(C.string_at(raw))
            finally:
                release(raw)
            assert response['ok'], response
            return response['data']

        callbacks = Callbacks(
            Request(lambda _, is_vector, raw: (vector if is_vector else knowledge)(store,raw)),
            Release(lambda _, ptr: release(ptr)),
            Embed(lambda _, plug, text, out: generate(C.byref(options),plug.contents.model,
                                                      text,plug.contents.dimensions,out)==OK),
            Cancel())
        binding = Binding(1,model,1,2)
        try:
            request(vector,'configure',model=model.decode(),dimensions=2)
            request(knowledge,'knowledge.add',id='doc',name='Fixture',text=sample.decode(),scope='global',scopeID='')
            pending = request(vector,'next')
            answer(primary,status=503)
            assert tick(C.byref(binding),C.byref(callbacks),None) == 9  # embed failed
            assert request(vector,'next') == pending
            answer(primary)
            assert tick(C.byref(binding),C.byref(callbacks),None) == 3  # published
            assert request(vector,'next') == {}
            coefficients = (C.c_double*2)()
            query = b'fixture query'
            assert generate(C.byref(options),model,query,2,coefficients) == OK
            criteria = dict(model=model.decode(),generation=1,scope='global',scopeID='',vector=list(coefficients))
            hits = request(vector,'search',**criteria)['rows']
            assert len(hits)==1 and hits[0]['id']=='doc:chunk:0' and hits[0]['text']==sample.decode(), hits
            assert primary.observed[-1][1] is None
            assert primary.observed[-1][2]['input'] == query.decode()
        finally:
            close(store)
    print('PASS HTTP failure preserves exact work; retry publishes and finds the canonical source')


if __name__ == '__main__':
    with server() as listener, server() as unused:
        verify_wire(listener,unused)
        if '--transport-only' not in sys.argv[2:]:
            verify_index(listener)
    try:
        with server(ipv6=True) as listener:
            exercise(Options(listener.server_port,1,3000,None,None,Cancel()), OK)
            print('PASS IPv6 loopback selects the literal ::1 endpoint')
    except OSError as error:
        print('IPv6 loopback fixture unavailable:', error.errno)
