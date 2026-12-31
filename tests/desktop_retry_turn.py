#!/usr/bin/env python3
"""Retry after actual summary failure or cancellation without duplicating the last user turn."""
import ctypes as C
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import socket
from socketserver import ThreadingMixIn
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


def text_cost(messages):
    # 仅用于本夹具的纯文本消息，按共享 token_estimate.c 的 UTF-16 口径核对预算。
    return sum((4 if m['role'] == 'system' else 8) + (len(m['content'].encode('utf-16-le')) + 7) // 8
               for m in messages if m.get('content'))


class ThreadServer(ThreadingMixIn, HTTPServer):
    # 保留挂起请求与重试的并发能力，同时兼容 Ubuntu 18.04 的 Python 3.6。
    daemon_threads = True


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
        if self.server.mode == 'ok':
            self.server.guidance = text_cost(m for m in request['messages'] if m['role'] == 'system')
        summary = 'DUNLIN_CONTEXT_CHECKPOINT_V1:' in request['messages'][-1]['content']
        self.server.wire.append(request)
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
    server.wire = []
    server.entered.clear()
    server.release.clear()
    hooks = Hooks(None, Event(lambda _, key, text: events.append(key.decode())),
                  Approval(lambda *_: reviews.append(True) or 0),
                  Cancel(lambda _: server.mode == 'hold' and server.entered.is_set()))
    config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', stream=False,
                  protocol='chat', model='fixture', max_tokens=128, desktop_tools='noTools')
    if scenario == 'local-budget':
        # 旧 Linux 普通聊天的系统提示实测为 3378 个 UTF-16 单元。拒绝对照用等长固定输入，
        # 不随宿主默认提示调整长度，也不改变原来的窗口、历史或用户问题。
        config['system_prompt'] = 'x' * 3378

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
    # 默认短提示和显式长提示使用同一窗口，验证整理成功与本地拒绝的区别。
    limit, repetitions = 1900, 255
    guidance = server.guidance
    if scenario == 'local-budget':
        assert any(m['role'] == 'system' and config['system_prompt'] in m['content']
                   for m in server.wire[-1]['messages'])
    elif scenario != 'short-default':
        # 先扣除本机实际系统提示，再给正文 2200 词元。完整历史超限，摘要和保留视图各自能放下。
        limit, repetitions = guidance + 2200 + 128 + 128, 600
    config['desktop_context'] = dict(modelLimit=limit, deploymentLimit=0, selectedLimit=limit,
                                     outputLimit=512, requestedOutput=128, reserve=128,
                                     strategy='semantic', automatic=True, threshold=.4,
                                     retainTurns=2, summaryOutput=128)
    server.requests.clear()
    server.wire.clear()
    events.clear()
    server.mode = scenario
    prompt = b'verify ' + b'next step ' * repetitions + b'end'
    budget = limit - 128 - 128
    current = dict(role='user', content=prompt.decode())
    full = guidance + text_cost(before + [current])
    retained = guidance + text_cost(before[-4:] + [current])
    assert full >= budget, (full, budget)
    if scenario != 'local-budget':
        assert retained < budget, (retained, budget)
    outcome, committed = run(prompt)
    print(f'Retry preflight {scenario}: guidance={guidance}, full={full}, retained={retained}, '
          f'budget={budget}, status={outcome["status"]}, requests={server.requests}', flush=True)
    if scenario == 'local-budget':
        assert outcome['status'] == 'budget' and committed, outcome
        assert '摘要输入超过当前预算' in outcome['text'] and 'context.compacting' in events
        assert not server.requests and not server.wire and not reviews
        messages = unpack(lib.dc_messages(handle, chat))
        assert messages[:-1] == before and messages[-1]['content'] == prompt.decode()
        print('PASS local-budget: fixed 1900 window rejects oversized summary locally, one committed prompt, no HTTP, custom=3378')
        return
    if scenario == 'short-default':
        assert outcome['status'] == 'completed' and committed, outcome
        assert server.requests == ['summary', 'model'] and not reviews
        assert 'context.compacting' in events and 'context.compacted' in events
        summary, main = server.wire
        assert summary['stream'] is False and not summary.get('tools') and not summary.get('tool_choice')
        assert text_cost(summary['messages']) < budget and text_cost(main['messages']) < budget
        assert main['messages'][-1] == current and main['messages'].count(current) == 1
        latest = unpack(lib.dc_messages(handle, chat))
        assert latest[:-2] == before and latest[-2]['role'] == 'user' and latest[-2]['content'] == prompt.decode()
        assert latest[-1]['role'] == 'assistant' and latest[-1]['content'] == outcome['text'] == 'answer'
        print(f'PASS short-default: original 1900/255 input, summary={text_cost(summary["messages"])}, '
              f'main={text_cost(main["messages"])}, one committed prompt and answer')
        return
    expected = 'cancelled' if scenario == 'hold' else 'failed'
    assert outcome['status'] == expected and committed, outcome
    records = unpack(lib.dc_workspace_request(handle, encode(dict(op='context.records', chat=scenario))))
    assert records['ok'] and records['data'][0]['status'] == expected
    assert 'context.compacting' in events and server.requests == ['summary']
    [summary] = server.wire
    assert summary['stream'] is False and not summary.get('tools') and not summary.get('tool_choice')
    assert text_cost(summary['messages']) < budget
    messages = unpack(lib.dc_messages(handle, chat))
    assert messages[:-1] == before and messages[-1]['content'] == prompt.decode()
    server.mode = 'ok'
    server.release.set()
    assert run(None)[0]['status'] == expected  # Resume of a settled turn remains a pure observation.
    assert server.requests == ['summary']
    count = len(server.requests)
    assert retry('f' * 64)['status'] != 'completed' and len(server.requests) == count
    result = retry(outcome['retryRun'])
    assert result['status'] == 'completed', (result, server.requests[count:])
    assert server.requests[count:] == ['summary', 'model']
    duplicate, main = server.wire[count:]
    # 仅比对本地合成请求，区分摘要变化与压缩后超限，不输出整段系统提示或聊天。
    print(f'Retry wire {scenario}: same={duplicate == summary}, budget={budget}, '
          f'summary={text_cost(summary["messages"])}, duplicate={text_cost(duplicate["messages"])}, '
          f'main={text_cost(main["messages"])}, '
          f'rows={[(m["role"], text_cost([m])) for m in main["messages"]]}', flush=True)
    if duplicate != summary:
        fields = sorted(k for k in summary.keys() | duplicate.keys()
                        if k not in summary or k not in duplicate or summary[k] != duplicate[k])
        left, right = (json.dumps(r, ensure_ascii=False, sort_keys=True) for r in (summary, duplicate))
        start = next((i for i, (a, b) in enumerate(zip(left, right)) if a != b), min(len(left), len(right)))
        end = 0
        while end < min(len(left), len(right)) - start and left[-1-end] == right[-1-end]:
            end += 1
        print(f'Retry diff {scenario}: fields={fields}, start={start}, '
              f'ends={len(left)-end}/{len(right)-end}, '
              f'first={left[start:len(left)-end][:80]!r}, retry={right[start:len(right)-end][:80]!r}', flush=True)
    assert duplicate == summary and text_cost(main['messages']) < budget
    assert sum(row.get('content') == prompt.decode() for row in main['messages']) == 1
    latest = unpack(lib.dc_messages(handle, chat))
    assert latest[:-1] == messages and latest[-1]['role'] == 'assistant'
    assert latest[-1]['content'] == result['text'] == 'answer'
    count = len(server.requests)
    assert retry(outcome['retryRun'])['status'] != 'completed' and len(server.requests) == count
    assert not reviews
    print(f'PASS {scenario}: original messages retained, authorized retry settled once, stale retry inert, '
          f'summary={text_cost(summary["messages"])}, reduced={text_cost(main["messages"])}, '
          f'requests={server.requests}')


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


with ThreadServer(('127.0.0.1', 0), Model) as server, tempfile.TemporaryDirectory() as temp:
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
        for scenario in ('short-default', 'local-budget', 'fail', 'hold'):
            check(server, work, handle, scenario)
        check_interruption(server, work, state, handle)
    finally:
        server.release.set()
        lib.dc_close(handle)
        server.shutdown()
        thread.join()
