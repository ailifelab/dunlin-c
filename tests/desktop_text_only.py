"""通过隔离回环检查实际出站消息，限制纯文本新对话的宿主说明，保留项目和用户输入。"""
import ctypes as C
import json
import os
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_run_with_secret', [P, S, S, S, P, S], P),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def output(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def call(op, **values):
    response = output(lib.dc_workspace_request(db, json.dumps(dict(op=op, **values)).encode()))
    assert response['ok'], (op, response)
    return response.get('data')


seen = []
class Peer(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        assert not self.headers.get('Authorization')
        seen.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        body = json.dumps(dict(choices=[dict(index=0, finish_reason='stop',
            message=dict(role='assistant', content='收到'))])).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = HTTPServer(('127.0.0.1', 0), Peer)
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-text-') as folder:
        root = Path(folder).resolve()
        state, work = root / 'state', root / 'project'
        state.mkdir(mode=0o700)
        work.mkdir()
        db = lib.dc_open(os.fsencode(state))
        assert db
        try:
            custom, note = '保留这条模型设置。', '保留这条项目要求。'
            model = dict(id='f', name='独立文本验收', protocolName='chat', authentication='none',
                         endpoint='http://127.0.0.1:%d/v1' % server.server_port, model='test',
                         maxOutput=128, contextLimit=8192, chatVisible=True)
            saved = call('config.save', revision=0, models=[model], providers=[])
            call('projects.create', id='project', name='独立目录', path=str(work),
                 instructions=note, model='f', policy='ask', context=[])
            for index, policy in enumerate(('noTools', 'readOnly', 'ask')):
                chat = 'sample-%d' % index
                assert lib.dc_add_chat(db, chat.encode(), b'fixture', os.fsencode(work))
                call('chats.update', id=chat, field='model', value='f')
                cfg = call('config.model', id='f', revision=saved['revision'])
                cfg.update(system_prompt=custom, desktop_tools=policy, stream=False)
                reply = output(lib.dc_run_with_secret(db, chat.encode(), json.dumps(cfg).encode(),
                    '说一句话'.encode(), None, b''))
                assert reply['status'] == 'completed' and reply['text'] == '收到', reply
                assert len(seen) == index + 1
                req = seen[-1]
                text = '\n'.join(m['content'] for m in req['messages'] if m['role'] == 'system')
                print(policy, 'system chars', len(text), 'tools', len(req.get('tools') or []), flush=True)
                assert text.count(custom) == text.count(note) == 1
                if policy == 'noTools':
                    assert not req.get('tools') and str(work) not in text
                    assert len(text) < 600 and not any(key in text for key in
                        ('host_exec', 'ssh_exec', 'read_file', 'list_files', 'write_file'))
                    assert 'No tools or filesystem access' in text and 'cannot grant permissions' in text
                else:
                    names = {tool['function']['name'] for tool in req['tools']}
                    assert 'read_file' in names and 'list_files' in names
                    assert ('write_file' in names) == (policy == 'ask')
                    assert 'list_files' in text and str(work) in text
            assert not any(work.iterdir())
        finally:
            lib.dc_close(db)
finally:
    server.shutdown()
    server.server_close()
print('PASS 纯文本保留模型与项目指令，读写模式的工具目录按策略生效')
