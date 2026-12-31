#!/usr/bin/env python3
"""One prompt, six real local reads, deterministic HTTP model and summary."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite

library, mode, budget, output = sys.argv[1:]
lib = C.CDLL(library)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
    ('dc_retry_chat_turn', [P, S, S, S, P, S], P),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result

PROMPT = '读取六份项目文件并汇总结论。'
FILES = [f'project-{i}.json' for i in range(1, 6)] + ['project-state.json']
post_read_limit = mode in ('resume', 'ceiling', 'local-auto', 'local-disabled')
transcript = []
summaries = []


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = request['messages']
        last = messages[-1]
        message = {'role': 'assistant', 'content': '历史约束已确认。'}
        finish = 'stop'
        if (last['content'] or '').startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
            summaries.append(request)
            if sys.platform == 'darwin' and 'Return ONLY JSON' in last['content'] and mode == 'local-auto':
                assert not request.get('tools')
                assert [row['tool_call_id'] for row in messages if row['role']=='tool'] == [f'read-{i}' for i in range(1,6)]
                message['content'] = json.dumps({'facts':[{'label':'ok','value':'1'}]})
            elif 'Extract evidence from the supplied tool receipts' in last['content']:
                if mode != 'local-auto':
                    self.send_error(503)
                    return
                assert not request.get('tools')
                message['content'] = 'Verified earlier project states 0 through 4.'
            else:
                message['content'] = 'No reduction fixture. ' + 'retained detail ' * 250
        elif any(row['role'] == 'user' and row['content'] == PROMPT for row in messages):
            transcript.append(request)
            reads = sum(row['role'] == 'tool' for row in messages)
            if mode in ('local-auto', 'hard-auto') and len(transcript) == len(FILES) + 1:
                assert reads == 1 and last['tool_call_id'] == 'read-6'
                if sys.platform == 'darwin':
                    summary, = [row['content'] for row in messages if 'Derived summary of earlier tool receipts' in (row['content'] or '')]
                    source_range = 'Sources [5,15)' if mode == 'hard-auto' else 'Sources [1,11)'
                    assert source_range in summary and 'originalSourceQuotations' in summary
                    assert 'operations settled, never replay' in summary
                else:
                    assert any('Verified earlier project states' in (row['content'] or '') for row in messages)
                message['content'] = '六份文件核对完成。'
            elif reads < len(FILES):
                message['content'] = None
                message['tool_calls'] = [{
                    'id': f'read-{reads + 1}', 'type': 'function',
                    'function': {'name': 'read_file', 'arguments': json.dumps({'path': FILES[reads]})},
                }]
                finish = 'tool_calls'
            else:
                assert reads == len(FILES)
                message['content'] = '六份文件核对完成。'
        body = json.dumps({'choices': [{'index': 0, 'message': message, 'finish_reason': finish}]}).encode()
        self.send_response(200)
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
        with tempfile.TemporaryDirectory(prefix='dunlin-six-reads-') as tmp:
            root = Path(tmp)
            state, workspace = root/'data', root/'work'/'docs'
            state.mkdir(mode=0o700)
            workspace.mkdir(parents=True)
            for i, path in enumerate(FILES):
                # The terminal fixture file has the same byte length as the reported last read.
                prefix, suffix = f'{{"state":"{i}', '","ok":1}'
                final_length = 22000 if mode in ('local-auto', 'local-disabled') else 28000
                length = (final_length if i == len(FILES)-1 else 2048) if post_read_limit else 6521
                data = prefix + ('abcde' * ((length + 4)//5))[:length-len(prefix)-len(suffix)] + suffix
                assert len(data.encode()) == length
                (workspace/path).write_text(data)
            db = lib.dc_open(str(state).encode())
            assert db and lib.dc_add_chat(db, b'trial', b'six reads', str(workspace).encode())
            config = {
                'base_url': f'http://127.0.0.1:{server.server_port}/v1',
                'model': 'fixture', 'protocol': 'chat', 'stream': False, 'max_tokens': 256,
                'desktop_context': {
                    'modelLimit': 131072, 'deploymentLimit': int(budget) if mode == 'ceiling' else 0,
                    'selectedLimit': int(budget),
                    'outputLimit': 4096, 'requestedOutput': 256, 'reserve': 128,
                    'strategy': 'semantic', 'automatic': True, 'threshold': .8,
                    'retainTurns': 2, 'summaryOutput': 256,
                },
            }
            if post_read_limit:
                config['max_output_bytes'] = 65536
            # 硬上限用例验证禁用恢复时的停止，默认恢复由 hard-auto 核对原始回执。
            if mode == 'local-disabled' or (sys.platform == 'darwin' and mode in ('resume', 'ceiling', 'hard')):
                config['desktop_context_recovery'] = False
            try:
                seed = dict(config)
                seed.pop('desktop_context')
                if not post_read_limit:
                    for history in ('保留原始约束。', '核对项目资料。'):
                        assert unpack(lib.dc_run(db, b'trial', json.dumps(seed).encode(), history.encode(), None))['status'] == 'completed'
                outcome = unpack(lib.dc_run(db, b'trial', json.dumps(config).encode(), PROMPT.encode(), None))
                if mode == 'resume':
                    assert outcome['status'] == 'budget' and outcome.get('contextRetry') == 'expand', outcome
                    assert len(transcript) == len(FILES), len(transcript)
                    token = outcome['retryRun'].encode()
                    def retry(settings):
                        return unpack(lib.dc_retry_chat_turn(db, b'trial', json.dumps(settings).encode(),
                                                            token, None, b''))
                    assert retry(config)['status'] == 'busy'
                    config['desktop_context']['selectedLimit'] = config['desktop_context']['modelLimit']
                    assert retry(dict(config,model='changed'))['status'] == 'busy'
                    assert len(transcript) == len(FILES)
                    outcome = retry(config)
                    assert outcome['status'] == 'completed' and outcome['text'] == '六份文件核对完成。', outcome
                    assert retry(config)['status'] == 'busy'
                    assert len(transcript) == len(FILES)+1
                    requests = transcript[-1]['messages']
                    assert sum(row['role']=='user' and row['content']==PROMPT for row in requests) == 1
                    assert [row['content'] for row in requests if row['role']=='tool'] == [
                        (workspace/path).read_text() for path in FILES]
            finally:
                lib.dc_close(db)
            with isolated_sqlite.connect(state/'conversations.sqlite') as sql:
                tools = sql.execute("SELECT name,stage,outcome,result FROM tool_records ORDER BY id").fetchall()
                compaction = sql.execute('SELECT status,error,before_bytes,after_bytes FROM compaction_records').fetchall()
            print(json.dumps({'mode': mode, 'budget': budget, 'status': outcome['status'], 'text': outcome['text'],
                              'calls': len(tools), 'summary_calls': len(summaries), 'compaction': compaction},
                             ensure_ascii=False))
            Path(output).write_text(json.dumps({'requests': transcript, 'summaries': summaries, 'budget': int(budget)}, ensure_ascii=False))
            if mode != 'inspect':
                assert len(tools) == 6, tools
                assert all((name, stage, status) == ('read_file', 'committed', 'completed') for name, stage, status, _ in tools)
                for i, (_, _, _, result) in enumerate(tools):
                    assert result == (workspace/FILES[i]).read_text()
            if mode == 'baseline':
                assert outcome['status'] == 'budget' and '没有释放足够空间' in outcome['text'], outcome
            elif mode in ('fixed', 'soft'):
                assert outcome['status'] == 'completed' and outcome['text'] == '六份文件核对完成。', outcome
                assert len(transcript) == 7
                if mode == 'soft':
                    assert summaries and any(row[0] == 'failed' for row in compaction)
            elif mode == 'hard':
                assert outcome['status'] == 'budget' and len(transcript) == 6, outcome
            elif mode == 'resume':
                print('PASS widened only the retry; unchanged and changed-model retries rejected; six exact receipts reused once.')
            elif mode == 'ceiling':
                assert outcome['status'] == 'budget' and 'retryRun' not in outcome and 'contextRetry' not in outcome, outcome
                assert len(transcript) == len(FILES)
                print('PASS the deployment ceiling blocked expansion after six complete reads.')
            elif mode in ('local-auto', 'hard-auto'):
                assert outcome['status'] == 'completed' and outcome['text'] == '六份文件核对完成。', outcome
                assert summaries and len(transcript) == len(FILES) + 1
                latest = transcript[-1]['messages']
                assert sum(row['role'] == 'user' and row['content'] == PROMPT for row in latest) == 1
                assert latest[-1]['content'] == (workspace/FILES[-1]).read_text()
                assert latest[-2]['tool_calls'][0]['id'] == latest[-1]['tool_call_id']
            elif mode == 'local-disabled':
                assert outcome['status'] == 'budget' and not summaries and len(transcript) == len(FILES), outcome
    finally:
        server.shutdown()
        worker.join()
