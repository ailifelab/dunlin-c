"""用实际首包核对 noTools 的技能提示、资源作用域与预算预览。"""
import ctypes as C
import hashlib
import json
import os
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

os.environ['NO_PROXY'] = os.environ['no_proxy'] = '127.0.0.1'
lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I, N = C.c_void_p, C.c_char_p, C.c_int, C.c_size_t
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], I),
    ('dc_run_with_secret', [P, S, S, S, P, S], P),
    ('dunlin_json_parse', [S, N], P), ('json_object_put', [P], I),
    ('dc_context_text_tokens', [P], N), ('dc_context_tool_tokens', [P], N),
]:
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def output(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def call(op, **fields):
    reply = output(lib.dc_workspace_request(db, encode(dict(op=op, **fields))))
    assert reply['ok'], (op, reply)
    return reply.get('data')


def estimate(rows, price):
    raw = encode(rows)
    obj = lib.dunlin_json_parse(raw, len(raw))
    assert obj
    try:
        return price(obj)
    finally:
        lib.json_object_put(obj)


seen, resources = [], []


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        assert not self.headers.get('Authorization')
        seen.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        last = seen[-1]['messages'][-1]
        message, finish = dict(role='assistant', content='done'), 'stop'
        if last['role'] == 'user':
            step = {'review': 0, 'blocked': 1}[last['content']]
            fn = dict(name='read_skill_resource', arguments=json.dumps(resources[step]))
            tool = dict(id='read-%d' % step, type='function', function=fn)
            message, finish = dict(role='assistant', content=None, tool_calls=[tool]), 'tool_calls'
        body = encode(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix='dunlin-skill-') as folder, HTTPServer(('127.0.0.1', 0), Peer) as server:
    root = Path(folder).resolve()
    state, work = root/'state', root/'project'
    state.mkdir(mode=0o700)
    work.mkdir()
    db = lib.dc_open(os.fsencode(state))
    assert db
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        model = dict(id='m', name='Owned', endpoint='http://127.0.0.1:%d/v1' % server.server_port,
                     model='test', protocolName='chat', authentication='none', systemPrompt='MODEL_RULE',
                     maxOutput=512, contextLimit=32768, deploymentLimit=16384, contextBudget=8192, contextReserve=128)
        rev = call('config.save', revision=0, providers=[], models=[model])['revision']
        call('projects.create', id='p', name='Owned', path=str(work), instructions='PROJECT_RULE',
             model='m', policy='noTools', context=[])
        assert lib.dc_add_chat(db, b'chat', b'chat', os.fsencode(work))
        call('chats.update', id='chat', field='project', value='p')
        call('chats.update', id='chat', field='model', value='m')
        # 两个技能都已导入，资源相对路径相同，仅第一个对本聊天启用。
        for tag in ('active', 'inactive'):
            path = root/tag
            path.mkdir()
            (path/'SKILL.md').write_text('---\nname: %s-note\ndescription: Fixture\nversion: 1.0.0\n---\n'
                                         'Use %s instructions and refs.md.\n' % (tag, tag), encoding='utf-8')
            (path/'refs.md').write_text(tag.upper() + '_RESOURCE', encoding='utf-8')
            skill = call('skills.import', path=str(path))
            identity = dict(source=skill['source'], package=skill['package'])
            resources.append(dict(identity, path='refs.md'))
            if tag == 'active':
                call('skills.bind', scope='chat', scopeID='chat', mode='enable', version=skill['version'], **identity)

        policy = dict(modelLimit=32768, deploymentLimit=16384, selectedLimit=8192, outputLimit=512,
                      requestedOutput=512, reserve=128, strategy='recent', automatic=True,
                      threshold=0.8, retainTurns=1, summaryOutput=128)
        preview = call('context.preview', chat='chat', model='m', revision=rev, input='review', context=policy,
                       projectContext=[], knowledge=dict(memory=False, rag=False), ptcOnly=False, inboxAutoTurn=False)
        assert preview['available'] and not seen, preview
        cfg = call('config.model', id='m', revision=rev)
        cfg.update(stream=False, desktop_tools='noTools', desktop_context=policy, desktop_project_context=[], max_tokens=512)
        result = output(lib.dc_run_with_secret(db, b'chat', encode(cfg), b'review', None, b''))
        assert result['status'] == 'completed' and result['text'] == 'done' and len(seen) == 2, result
        first = seen[0]
        prompt, = [m['content'] for m in first['messages'] if m['role'] == 'system']
        tools = first.get('tools', [])
        assert all(key in prompt for key in ('MODEL_RULE', 'PROJECT_RULE', 'Use active instructions', 'read_skill_resource'))
        assert 'Use inactive instructions' not in prompt and str(work) not in prompt
        allowed = seen[1]['messages'][-1]
        assert allowed['role'] == 'tool' and allowed['tool_call_id'] == 'read-0'
        assert allowed['content'] == 'ACTIVE_RESOURCE', allowed
        assert preview['systemPromptHash'] == hashlib.sha256(prompt.encode()).hexdigest()
        assert preview['toolCount'] == len(tools)
        cost = estimate(first['messages'], lib.dc_context_text_tokens) + estimate(tools, lib.dc_context_tool_tokens)
        assert preview['protectedInput'] == preview['fullInput'] == cost, (preview, cost)
        # 单独发起一次未启用资源读取，拒绝可直接结束本轮，不能把内容传给模型。
        denied = output(lib.dc_run_with_secret(db, b'chat', encode(cfg), b'blocked', None, b''))
        assert len(seen) == 3 and denied['status'] == 'failed' and 'resource not enabled' in denied['text'], denied
        assert 'INACTIVE_RESOURCE' not in str(seen) and 'INACTIVE_RESOURCE' not in str(denied)
        for wire in seen:
            assert [t['function']['name'] for t in wire.get('tools', [])] == ['read_skill_resource'], wire
        print('noTools: enabled read OK, inactive denied, preview matches wire, estimated input', cost, flush=True)
        assert 'no tools or filesystem access' not in prompt.lower(), prompt
        assert 'Only read_skill_resource' in prompt and 'No workspace access or commands' in prompt, prompt
    finally:
        server.shutdown()
        lib.dc_close(db)
print('PASS noTools retains only the enabled Skill resource reader and consistent instructions')
