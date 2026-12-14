"""Actual macOS app, isolated unbound chat, local streaming peer, DENY only."""
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app

image_test = sys.argv[-1] == '--image'
image_id = 'sha256:'+'0'*64
target = dict(container_id='0'*64, name='owned-never-delete')


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        q = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        names = {x['function']['name'] for x in q.get('tools', [])}
        msg = dict(role='assistant',content='Fixture complete')
        finish = 'stop'
        if image_test and 'host_exec' in names and self.server.sent < 2:
            tool, args = [('capabilities',dict(query='program:docker')),
                          ('host_exec',dict(program='/usr/local/bin/docker',argv=['image','rm',image_id]))][self.server.sent]
            self.server.sent += 1
            msg = dict(role='assistant',tool_calls=[dict(index=0,id='native-'+str(self.server.sent),
                type='function',function=dict(name=tool,arguments=json.dumps(args)))])
            finish = 'tool_calls'
        elif not image_test and 'docker_remove_stopped' in names and not self.server.sent:
            self.server.sent = True
            msg = dict(role='assistant',tool_calls=[dict(index=0,id='native-one',
                type='function', function=dict(name='docker_remove_stopped',arguments=json.dumps(target)))])
            finish = 'tool_calls'
        if q.get('stream'):
            raw = b'data: '+wire(dict(choices=[dict(index=0,delta=msg,finish_reason=finish)]))+b'\n\ndata: [DONE]\n\n'
        else:
            raw = wire(dict(choices=[dict(index=0,message=msg,finish_reason=finish)]))
        self.send_response(200)
        self.send_header('Content-Type','text/event-stream' if q.get('stream') else 'application/json')
        self.send_header('Content-Length',str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


app, ax, output = map(lambda x: Path(x).resolve(),sys.argv[1:4])
exe = app/'Contents/MacOS/Dunlin Copilot'
sdk = SDK(exe.with_name('Dunlin Copilot.debug.dylib'))
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer, tempfile.TemporaryDirectory(dir=output) as tmp:
    peer.sent = 0
    threading.Thread(target=peer.serve_forever,daemon=True).start()
    root = Path(tmp)
    for item in ('data','home','tmp'):
        (root/item).mkdir(mode=0o700)
    store = sdk.lib.dc_open(os.fsencode(root/'data'))
    assert store
    try:
        sdk.get(store,'config.save',revision=0,providers=[],models=[dict(id='owned-model',
            name='Local UI fixture',endpoint=f'http://127.0.0.1:{peer.server_port}/v1',
            model='owned-native',protocolName='chat',maxOutput=512,authentication='none')])
        assert sdk.lib.dc_add_chat(store,b'owned',b'Docker test',b'')
        sdk.get(store,'chats.update',id='owned',field='model',value='owned-model')
        sdk.get(store,'permissions.set',chat='owned',mode='agent')
    finally:
        sdk.lib.dc_close(store)
    with open_app(exe,ax,root,output) as driver:
        def wait(label, present=True):
            end = time.monotonic()+15
            while time.monotonic()<end:
                tree = driver('dump')
                if (label in tree)==present:
                    return tree
                time.sleep(.2)
            (output/'last.ax').write_text(tree)
            raise AssertionError((label,peer.sent))
        wait('chat.row.owned')
        driver('front')
        driver('press','chat.row.owned')
        wait('chat.input')
        driver('set','输入消息','核验本机已停止容器的删除提示')
        wait('核验本机已停止容器的删除提示')
        driver('press','chat.send')
        tree = wait('approval.deny')
        assert 'approval.allowTurnClass' not in tree and 'approval.allowOnce' in tree
        if image_test:
            assert '删除这个本机 Docker 镜像' in tree and '不会强制删除' in tree and image_id in tree
        else:
            assert target['name'] in tree and '容器可写层' in tree and target['container_id'] in tree
        assert driver('press','approval.deny')=='0'
        wait('approval.deny',False)
        print('PASS native manual removal panel, full ID, consequences, no class approval, deny', 'image' if image_test else 'container')
    peer.shutdown()
