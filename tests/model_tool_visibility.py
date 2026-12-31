#!/usr/bin/env python3
"""模型可见工具面收敛回归：旧封装不再发往模型，但旧会话/测试仍可按原名称调用。"""
import http.server, json, pathlib, subprocess, sys, tempfile, threading

EXE = sys.argv[1] if len(sys.argv) > 1 else 'build/dunlin'

class Peer(http.server.BaseHTTPRequestHandler):
    requests = []
    def log_message(self, *a): pass
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        Peer.requests.append(body)
        if len(Peer.requests) == 1:
            call = {'id': 'call-read', 'type': 'function',
                    'function': {'name': 'read_file', 'arguments': json.dumps({'path': 'note.txt'})}}
            msg = {'role': 'assistant', 'content': None, 'tool_calls': [call]}
            finish = 'tool_calls'
        else:
            msg = {'role': 'assistant', 'content': 'read complete'}
            finish = 'stop'
        out = json.dumps({'choices': [{'index': 0, 'message': msg, 'finish_reason': finish}]}).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(out))); self.end_headers(); self.wfile.write(out)

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Peer)
threading.Thread(target=server.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory(prefix='dunlin-tool-visibility-') as tmp:
    root = pathlib.Path(tmp); work = root / 'work'; work.mkdir()
    (work / 'note.txt').write_text('owned note')
    cfg = root / 'config.json'
    cfg.write_text(json.dumps(dict(
        base_url=f'http://127.0.0.1:{server.server_port}/v1', model='fixture', stream=False,
        workspace='work', session_dir='sessions', timeout_ms=10000,
        enabled_tools=['echo', 'calc', 'read_file', 'write_file', 'exec', 'http_get', 'shell'])))
    proc = subprocess.run([EXE, '--config', str(cfg), '--permissions', 'read-only', '--json', 'run', 'read note'],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
    assert proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr)
    result = json.loads(proc.stdout.decode().splitlines()[0])
    assert result['status'] == 'completed', result
    assert len(Peer.requests) == 2, len(Peer.requests)
    names = sorted(t['function']['name'] for t in Peer.requests[0].get('tools', []))
    assert names == ['shell'], names
    # 旧会话/兼容调用：隐藏工具仍可被原有测试路径直接提议并执行。
    tool_messages = [m for m in Peer.requests[1]['messages'] if m.get('role') == 'tool']
    assert tool_messages and 'owned note' in tool_messages[0]['content'], tool_messages
    print('PASS model sees only shell among legacy wrappers; hidden read_file remains admissible for compatibility; request tools =', names)
server.shutdown(); server.server_close()
