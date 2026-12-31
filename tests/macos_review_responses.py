"""隔离的 macOS 桌面端回归：本地 HTTP 夹具，不使用真实模型和用户数据。"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
from macos_authorization_v2_flow import SDK, wire, Peer, EV, AP, CA, Hooks, P, S


class Local(Peer):
    def do_POST(self):
        if self.path != '/v1/responses':
            return super().do_POST()
        req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert req['model'] == 'second' and req['stream']
        reason = dict(type='reasoning', id='r1', summary=[], encrypted_content='finished')
        msg = dict(type='message', id='m1', role='assistant', status='completed',
                   content=[dict(type='output_text', text='switched', annotations=[])])
        done = dict(id='resp1', status='completed', output=[reason, msg])
        events = [dict(type='response.created', response=dict(done, status='in_progress', output=[])),
                  dict(type='response.output_item.added', output_index=0,
                       item=dict(reason, encrypted_content=self.server.initial)),
                  dict(type='response.output_item.done', output_index=0, item=reason),
                  dict(type='response.completed', response=done)]
        if self.server.conflict:
            done['output'] = [dict(reason, encrypted_content='contradiction'), msg]
        body = b''.join(b'event: '+e['type'].encode()+b'\ndata: '+wire(e)+b'\n\n' for e in events)
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run(case, protocol='chat', mode='agent', actions=(), verdict='allow', initial='', conflict=False):
    path = root / case
    work = path / 'work'
    work.mkdir(parents=True)
    if case.startswith('file'):
        (path/'outside').mkdir()
        (work/'target').symlink_to(path/'outside',target_is_directory=True)
    state = path / 'state'
    state.mkdir(mode=0o700)
    peer.actions, peer.steps, peer.reviews = actions, 0, []
    peer.initial, peer.conflict = initial, conflict
    peer.original = 'Print the fixture path /etc/fixture and update the fixture receipt.'
    peer.answer = wire(dict(decision=verdict, reason='fixture')).decode() if verdict else 'invalid'
    prompts = []
    hooks = Hooks(None, EV(lambda *_: None), AP(lambda _, name, raw: prompts.append(name.decode()) or 0), CA(lambda _: 0))
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db and sdk.lib.dc_add_chat(db, b'owned', b'fixture', os.fsencode(work))
    sdk.get(db, 'permissions.set', chat='owned', mode=mode)
    cfg = dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1', model='first', protocol='chat', stream=False,
               desktop_auth='none', desktop_tools='ask', max_rounds=8, max_calls=8, timeout_ms=15000)
    if case.startswith("file"): cfg["desktop_file_profile"]="dsh-rc3"
    def send():
        return sdk.take(sdk.lib.dc_run_with_secret(db, b'owned', wire(cfg), peer.original.encode(), C.byref(hooks), b''))
    if protocol == 'responses':
        assert send()['status'] == 'completed'
        cfg.update(protocol=protocol, model='second', stream=True)
    result = send()
    grants = sdk.get(db, 'grants.list', chat='owned')
    messages = sdk.take(sdk.lib.dc_messages(db, b'owned'))
    outcomes = sdk.take(sdk.lib.dc_read_view(os.fsencode(state), wire(dict(op='chat.outcomes', chat='owned'))))['data']
    sdk.lib.dc_close(db)
    print(case, result['status'], 'reviews', len(peer.reviews), 'manual', prompts,
          [(g.get('authorization', {}).get('rule'), g.get('authorization', {}).get('decision')) for g in grants],
          [o['text'] for o in outcomes], result.get('text','')[:120], flush=True)
    return result, prompts, grants, messages, outcomes


sdk = SDK(sys.argv[1])
sdk.lib.dc_run_with_secret.argtypes = [P,S,S,S,C.POINTER(Hooks),S]
sdk.lib.dc_run_with_secret.restype = P
sdk.lib.dc_read_view.argtypes = [S,S]
sdk.lib.dc_read_view.restype = P
with tempfile.TemporaryDirectory() as tmp, http.server.ThreadingHTTPServer(('127.0.0.1', 0), Local) as peer:
    root = Path(tmp)
    os.environ['HOME'] = tmp
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    try:
        if sys.argv[2] == 'responses':
            for i, initial in enumerate(['', 'provisional']):
                result, _, _, messages, outcomes = run('switch'+str(i), 'responses', initial=initial)
                assert result['status']=='completed' and messages[-1]['content']=='switched' and not outcomes
        elif sys.argv[2] == 'conflict':
            result, _, _, messages, outcomes = run('conflict', 'responses', initial='finished', conflict=True)
            assert result['status']=='failed' and len(outcomes)==1 and 'final reasoning changed' in outcomes[0]['detail']
            assert '已保存 0' not in outcomes[0]['text'] and '推理状态' in outcomes[0]['text']
        else:
            action = ('shell', dict(command='cp /etc/fixture receipt.txt'))
            for verdict in ['allow', 'ask', 'deny', '']:
                result, prompts, grants, messages, _ = run('review-'+verdict, actions=[action], verdict=verdict)
                assert len(peer.reviews)==1 and peer.reviews[0]['action']["argv"][1]=='/etc/fixture'
                assert prompts==(['host_exec'] if verdict in ('ask','') else [])
                assert grants[0]['authorization']['decision']==(verdict or 'ask')
                assert grants[0]['allowed']==(verdict=='allow'), grants
            file_action = ('write_file', dict(path='target/receipt.txt',text='PRIVATE_WRITE_BODY',expected_sha256='new'))
            _, prompts, grants, messages, _ = run('file', actions=[file_action])
            assert not (root/'file/outside/receipt.txt').exists()
            assert len(peer.reviews)==1 and not prompts and grants[0]['allowed']
            assert peer.reviews[0]['action']['path']=='target/receipt.txt'
            receipt, = [json.loads(m['content']) for m in messages if m['role']=='tool']
            assert receipt['error']=='parent_unsafe' and receipt['effectApplied'] is False
            print('PASS model allow cannot override unsafe parent; no external write')
            _, prompts, grants, _, _ = run('file-repeat', actions=[file_action, file_action])
            assert len(peer.reviews)==2 and not prompts and len(grants)==2
            assert not (root/'file-repeat/outside/receipt.txt').exists()
            _, prompts, _, _, _ = run('manual', mode='request', actions=[action])
            assert prompts==['host_exec'] and not peer.reviews
            result, prompts, grants, messages, _ = run('hard', actions=[('shell',dict(command='sudo --version'))])
            assert not prompts and not peer.reviews and not grants
            assert any(m['role']=='tool' and 'Forbidden' in m['content'] for m in messages)
            assert '安全策略' in result['text'] and '未执行' in result['text'] and 'Fixture completed' not in result['text']
            for mode in ('request','full-access'):
                result, prompts, grants, messages, _ = run('hard-'+mode,mode=mode,
                    actions=[('shell',dict(command='sudo --version'))])
                assert not prompts and not peer.reviews and not grants
                assert any(m['role']=='tool' and 'Forbidden' in m['content'] for m in messages)
                assert '安全策略' in result['text'] and '未执行' in result['text'] and 'Fixture completed' not in result['text']
            # 独立库没有签名的命令组件，缺失与安全拒绝要分别报告。
            result, prompts, grants, messages, _ = run('unavailable',mode='request',
                actions=[('shell',dict(command='printf OWNED > owned.txt'))])
            assert not prompts and not peer.reviews and not grants and not (root/'unavailable/work/owned.txt').exists()
            assert any(m['role']=='tool' and 'executor unavailable' in m['content'] for m in messages)
            assert '不可用' in result['text'] and '未执行' in result['text'] and 'Fixture completed' not in result['text']
    finally:
        peer.shutdown()
