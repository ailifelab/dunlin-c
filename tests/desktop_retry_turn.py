#!/usr/bin/env python3
"""Retry after actual summary failure or cancellation without duplicating the last user turn."""
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import socket
import sys
import tempfile
import threading


lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
Event = C.CFUNCTYPE(None, P, S, S)
Approval = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approval), ('cancel', Cancel)]


for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_messages', [P, S], P),
    ('dc_workspace_request', [P, S], P), ('dc_retry_chat_turn', [P, S, S, S, P, S], P),
    ('dc_read_view', [S, S], P),
    ('dc_run_message_with_secret', [P, S, S, S, P, S, S, C.POINTER(C.c_int)], P),
]:
    f = getattr(lib, name)
    f.argtypes, f.restype = args, result


def unpack(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


def encode(value):
    return json.dumps(value).encode()


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if self.server.mode == 'stream':
            self.server.stream_requests.append(request)
            interrupted = len(self.server.stream_requests) == 1
            frame = encode(dict(choices=[dict(index=0, delta=dict(content='transient' if interrupted else 'resumed'),
                                              finish_reason=None if interrupted else 'stop')]))
            body = b'data: ' + frame + b'\n\n' + (b'' if interrupted else b'data: [DONE]\n\n')
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Content-Length', str(len(body) + (128 if interrupted else 0)))
            self.end_headers()
            self.wfile.write(body)
            self.wfile.flush()
            if interrupted:
                self.connection.shutdown(socket.SHUT_RDWR)
                self.close_connection = True
            return
        if sys.platform == 'darwin' and self.server.mode == 'ok':
            self.server.guidance = sum(
                4 + (len(m['content'].encode('utf-16-le')) + 7) // 8
                for m in request['messages'] if m['role'] == 'system' and m.get('content'))
        summary = 'DUNLIN_CONTEXT_CHECKPOINT_V1:' in request['messages'][-1]['content']
        self.server.requests.append('summary' if summary else 'model')
        if summary and self.server.mode == 'fail':
            self.send_error(503)
            return
        if summary and self.server.mode == 'hold':
            self.server.entered.set()
            self.server.release.wait(10)
        body = encode(dict(choices=[dict(index=0, message=dict(role='assistant', content='answer'),
                                          finish_reason='stop')]))
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


def check(server, work, handle, scenario):
    chat = scenario.encode()
    assert lib.dc_add_chat(handle, chat, chat, str(work).encode())
    events, reviews = [], []
    server.mode = 'ok'
    server.entered.clear()
    server.release.clear()
    hooks = Hooks(None, Event(lambda _, key, text: events.append(key.decode())),
                  Approval(lambda *_: reviews.append(True) or 0),
                  Cancel(lambda _: server.mode == 'hold' and server.entered.is_set()))
    config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', stream=False,
                  protocol='chat', model='fixture', max_tokens=128, desktop_tools='noTools')

    def run(text):
        committed = C.c_int()
        raw = lib.dc_run_message_with_secret(handle, chat, encode(config), text, C.byref(hooks),
                                               b'', None, C.byref(committed))
        return unpack(raw), bool(committed.value)

    def retry(token):
        return unpack(lib.dc_retry_chat_turn(handle, chat, encode(config), token.encode(),
                                             C.byref(hooks), b''))

    # Leave room for the desktop host's system guidance and checkpoint
    # instruction in the summary request. Put the extra size in the current
    # user turn, which still has to cross the same hard budget with history.
    for i in range(5):
        assert run(f'round-{i}'.encode() + b' abcde' * 110)[0]['status'] == 'completed'
    before = unpack(lib.dc_messages(handle, chat))
    # Fail the required summary above the actual token cap. Below that cap
    # the failed optional summary now deliberately continues the original run.
    limit, repetitions = 1900, 255
    if sys.platform == 'darwin':
        # Match token_estimate.c for the current native guidance. With 2200
        # input tokens left, five turns (~930) plus the new prompt (~1500)
        # force compaction, while two retained turns plus the prompt fit.
        limit, repetitions = server.guidance + 2200 + 128 + 128, 600
    config['desktop_context'] = dict(modelLimit=limit, deploymentLimit=0, selectedLimit=limit,
                                     outputLimit=512, requestedOutput=128, reserve=128,
                                     strategy='semantic', automatic=True, threshold=.4,
                                     retainTurns=2, summaryOutput=128)
    server.requests.clear()
    server.mode = scenario
    prompt = b'verify ' + b'next step ' * repetitions + b'end'
    outcome, committed = run(prompt)
    expected = 'cancelled' if scenario == 'hold' else 'failed'
    assert outcome['status'] == expected and committed, outcome
    records = unpack(lib.dc_workspace_request(handle, encode(dict(op='context.records', chat=scenario))))
    assert records['ok'] and records['data'][0]['status'] == expected
    assert 'context.compacting' in events and server.requests == ['summary']
    messages = unpack(lib.dc_messages(handle, chat))
    assert messages[:-1] == before and messages[-1]['content'] == prompt.decode()
    server.mode = 'ok'
    server.release.set()
    assert run(None)[0]['status'] == expected  # Resume of a settled turn remains a pure observation.
    count = len(server.requests)
    assert retry('f' * 64)['status'] != 'completed' and len(server.requests) == count
    result = retry(outcome['retryRun'])
    assert result['status'] == 'completed', (result, server.requests[count:])
    assert server.requests[count:] == ['summary', 'model']
    latest = unpack(lib.dc_messages(handle, chat))
    assert latest[:-1] == messages and latest[-1]['role'] == 'assistant'
    count = len(server.requests)
    assert retry(outcome['retryRun'])['status'] != 'completed' and len(server.requests) == count
    assert not reviews
    print(f'PASS {scenario}: original messages retained, authorized retry settled once, stale retry inert')


def check_interruption(server, work, state, handle):
    chat = b'interrupted'
    assert lib.dc_add_chat(handle, chat, chat, str(work).encode())
    server.mode = 'stream'
    server.stream_requests = []
    config = encode(dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', stream=True,
                         protocol='chat', model='fixture', max_tokens=128, desktop_tools='noTools'))

    def run(prompt):
        committed = C.c_int()
        return unpack(lib.dc_run_message_with_secret(handle, chat, config, prompt, None,
                                                       b'', None, C.byref(committed)))

    def outcome():
        request = encode(dict(op='chat.outcomes', chat=chat.decode()))
        reply = unpack(lib.dc_read_view(str(state).encode(), request))
        assert reply['ok'], reply
        return reply['data']

    assert run(b'Use the committed question')['status'] == 'failed' and len(server.stream_requests) == 1
    [interrupted] = outcome()
    assert interrupted['resumeRun'] and 'retryRun' not in interrupted
    assert interrupted['message'] == interrupted['through'] == 0
    assert interrupted['detail'] == 'model connection or TLS transfer failed'
    assert [row['content'] for row in unpack(lib.dc_messages(handle, chat))] == ['Use the committed question']
    assert run(None)['status'] == 'completed'
    assert len(server.stream_requests) == 2 and server.stream_requests[0] == server.stream_requests[1]
    assert [row['content'] for row in unpack(lib.dc_messages(handle, chat))] == ['Use the committed question', 'resumed']
    assert not any(row.get('resumeRun') for row in outcome())
    print('PASS interrupted stream exposes the active same-turn action, drops the transient draft and settles once')


with ThreadingHTTPServer(('127.0.0.1', 0), Model) as server, tempfile.TemporaryDirectory() as temp:
    server.requests = []
    server.entered = threading.Event()
    server.release = threading.Event()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    work, state = Path(temp) / 'work', Path(temp) / 'private'
    work.mkdir()
    state.mkdir(mode=0o700)
    handle = lib.dc_open(str(state).encode())
    assert handle
    try:
        for scenario in ('fail', 'hold'):
            check(server, work, handle, scenario)
        check_interruption(server, work, state, handle)
    finally:
        server.release.set()
        lib.dc_close(handle)
        server.shutdown()
        thread.join()
