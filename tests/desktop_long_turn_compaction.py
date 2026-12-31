#!/usr/bin/env python3
"""单活动回合长工具链在自动压缩阈值整理旧回执，不能只等硬预算或服务商拒绝。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite

EVENT = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)
class Hooks(C.Structure):
    _fields_ = [('user', C.c_void_p), ('event', EVENT), ('approve', C.c_void_p),
                ('cancelled', C.c_void_p)]
events = []
@EVENT
def observe(_, name, value):
    events.append(((name or b'').decode(), (value or b'').decode()))
hooks = Hooks(None, observe, None, None)

library = Path(sys.argv[1]).resolve(strict=True)
lib = C.CDLL(str(library))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result

PROMPT = '请依次列出六个目录的完整文件清单并汇总结论。'
DIRS = [f'dir-{i}' for i in range(6)]
transcript = []
summaries = []
main_step = 0


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = request['messages']
        last = messages[-1]
        content = last.get('content')
        if isinstance(content, str) and content.startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
            summaries.append(request)
            assert not request.get('tools')
            reply = {'role': 'assistant', 'content': json.dumps({'facts': []})}
            finish = 'stop'
        else:
            global main_step
            assert request.get('tools')
            transcript.append(request)
            reads = main_step
            main_step += 1
            assert reads <= len(DIRS)
            if reads < len(DIRS):
                reply = {'role': 'assistant', 'content': None, 'tool_calls': [{
                    'id': f'list-{reads + 1}', 'type': 'function',
                    'function': {'name': 'list_files', 'arguments': json.dumps({'path': DIRS[reads]})},
                }]}
                finish = 'tool_calls'
            else:
                reply = {'role': 'assistant', 'content': '六份目录核对完成。'}
                finish = 'stop'
        body = json.dumps({'choices': [{'index': 0, 'message': reply, 'finish_reason': finish}]}).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def unpack(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as server:
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix='dunlin-long-turn-') as tmp:
            root = Path(tmp)
            state, workspace = root / 'state', root / 'work'
            state.mkdir(mode=0o700)
            workspace.mkdir()
            for directory in DIRS:
                path = workspace / directory
                path.mkdir()
                for index in range(50):
                    (path / (f'owned-long-project-file-{index:03d}-' + 'x' * 48 + '.txt')).write_text('owned')
            db = lib.dc_open(str(state).encode())
            assert db and lib.dc_add_chat(db, b'trial', b'long turn', str(workspace).encode())
            config = {
                'base_url': f'http://127.0.0.1:{server.server_port}/v1',
                'model': 'fixture', 'protocol': 'chat', 'stream': False, 'max_tokens': 256,
                'desktop_tools': 'readOnly',
                'desktop_context': {
                    'modelLimit': 65536, 'deploymentLimit': 0, 'selectedLimit': 65536,
                    'outputLimit': 4096, 'requestedOutput': 256, 'reserve': 128,
                    'strategy': 'semantic', 'automatic': True, 'threshold': .25,
                    'retainTurns': 2, 'summaryOutput': 256,
                },
            }
            try:
                outcome = unpack(lib.dc_run(db, b'trial', json.dumps(config).encode(), PROMPT.encode(), C.byref(hooks)))
            finally:
                lib.dc_close(db)
            with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
                state_json, = sql.execute("SELECT state FROM chats WHERE id='trial'").fetchone()
                tools = sql.execute(
                    'SELECT name,stage,outcome,result FROM tool_records ORDER BY id'
                ).fetchall()
            messages = json.loads(state_json)['messages']
            compacted = [name for name, _ in events if name == 'context.compacted']
            print(json.dumps({
                'status': outcome['status'], 'main_requests': len(transcript),
                'summary_requests': len(summaries), 'compacted_events': len(compacted),
                'tools': len(tools),
            }, ensure_ascii=False))
            assert outcome['status'] == 'completed' and outcome['text'] == '六份目录核对完成。', outcome
            assert len(tools) == len(DIRS)
            assert all((name, stage, status) == ('list_files', 'committed', 'completed')
                       for name, stage, status, _ in tools)
            assert all(DIRS[i] in result and 'owned-long-project-file-049-' in result
                       for i, (_, _, _, result) in enumerate(tools))
            assert [row['content'] for row in messages if row['role'] == 'user'] == [PROMPT]
            assert [row['content'] for row in messages if row['role'] == 'tool'] == [
                result for _, _, _, result in tools]
            assert len(transcript) == len(DIRS) + 1
            # 单回合全部标准输入仍远低于硬预算；没有阈值整理时基线不会发送摘要请求。
            assert summaries, '达到自动压缩阈值后没有整理本轮已结算工具回执'
            assert compacted, events
            final = transcript[-1]['messages']
            assert final[-1]['role'] == 'tool' and final[-1]['content'] == tools[-1][3]
            final_tools = sum(row.get('role') == 'tool' for row in final)
            assert 1 <= final_tools < len(DIRS), final_tools
            assert 'originalSourceQuotations' in json.dumps(final, ensure_ascii=False)
            print('PASS single active turn compacts settled receipts at threshold before hard budget')
    finally:
        server.shutdown()
        worker.join()
