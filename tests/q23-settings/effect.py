"""用 Swift 选出的固定资料调用桌面服务，只向合成回环端点发送纯文本请求。"""
import json, os, subprocess, sys, tempfile, threading, http.server
from pathlib import Path
from run import repo, out, sha, cli, sdk as dylib
assert sys.platform=='darwin' and __debug__
os.umask(0o077)
host=out/'.work/Host'
for f in [host,cli,dylib,Path(__file__)]:
    print(sha(f),f)
sys.path.insert(0,str(repo/'tests'))
sys.argv=[__file__,str(cli),str(dylib)]
from cli_desktop_workspace_plus import workspace_ready,ws_apply,ws_invoke
from cli_desktop_prefs import writer,sdk,call,show,review,encode,data,take,P,S,request
from cli_desktop_controls import invoke

def swift(root,mode):
    subprocess.run([str(host),str(root),mode],cwd=root.parent,timeout=20,check=True)

def theme(root):
    path=root.parent/'theme'
    path.mkdir()
    manifest=dict(protocol='dunlin.extension',major=1,packageId='q23-theme',version='1.0.0',kind='theme',
        displayName='Fixture',engines=dict(dunlin='desktop@1',host='native-theme'),platforms=['macos'],
        architectures=['arm64'],capabilities=[],requires=[],dependencies=[],
        theme=dict(scheme='dark',tokens=dict(accent='#7755ff')))
    (path/'dunlin.json').write_bytes(encode(manifest))
    with writer(root) as (_,store):
        assert data(sdk.dc_extensions_call(store,encode(dict(op='extensions.import',path=str(path))),None))
    items=call(root,'preferences-themes')
    assert items==call(root,'settings-themes') and len(items['themes'])==1
    assert call(root,'preferences-explain')==call(root,'settings-explain')
    view=show(root)
    assert view==call(root,'preferences-show')
    updated=call(root,'preferences-set',view['etag'],'text-size','large',rev=view['revision'])
    assert updated['settings']['text-size']=='large'
    chosen=review(root,updated,'theme',items['themes'][0]['id'])
    review(root,chosen,'default-permission','agent')
    swift(root,'theme')
    new=show(root)['settings']
    assert new['theme']=='system' and new['default-permission']=='request' and new['text-size']=='large'
    print('PASS E12 四组别名、原生主题安装及 Swift 对照，桌面改回 system/request 后原包 CLI 读回')

class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_):pass
    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        seen.append((body,self.headers.get('Authorization') is not None))
        payload=encode(dict(choices=[dict(index=0,message=dict(role='assistant',content='ok'),finish_reason='stop')]))
        self.send_response(200)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

seen=[]
def reference(root):
    path=root.parent/'owned-work/source.txt'
    path.write_text('Q23_PIN_MARKER')
    digest=sha(path)
    ws_apply(root,'--revision','1','project-set','proj','pin',path.name,digest)
    ws_apply(root,'--revision','2','project-set','proj','policy','noTools')
    ws_invoke(root,'--revision','3','session-add','probe','合成测试','proj')
    swift(root,'select')
    selection=json.loads((root.parent/'selection.json').read_bytes())
    assert selection==[dict(path=path.name,sha256=digest)]
    sdk.dc_run_with_secret.argtypes=[P,S,S,S,P,S]
    sdk.dc_run_with_secret.restype=P
    with writer(root) as (_,store), http.server.HTTPServer(('127.0.0.1',0),Model) as server:
        threading.Thread(target=server.serve_forever,daemon=True).start()
        def send(prompt,refs):
            cfg=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',
                     stream=False,desktop_tools='ask',desktop_auth='none',desktop_project_context=refs)
            result=take(sdk.dc_run_with_secret(store,b'probe',encode(cfg),prompt,None,b''))
            print('dc_run_with_secret',prompt,result['status'],'arrivals',len(seen))
            return result['status']
        try:
            assert send(b'no selection',[])=='completed'
            assert send(b'explicit selection',selection)=='completed'
            assert len(seen)==2
            for i,(body,auth) in enumerate(seen):
                content=json.dumps(body['messages'])
                print('post',i,'auth',auth,'tools',len(body.get('tools',[])),'marker',content.count('Q23_PIN_MARKER'),'instructions',content.count('private-instruction'))
                assert not auth and not body.get('tools') and 'private-instruction' in content
                assert ('Q23_PIN_MARKER' in content)==bool(i)
            path.write_text('CHANGED')
            assert send(b'stale',selection)=='failed' and len(seen)==2
            print('PASS A13 默认无附文，选择才带正文，项目指令已注入，noTools 不发工具，失效 SHA 零新增请求')
        finally:
            server.shutdown()
with tempfile.TemporaryDirectory(dir=out/'.work') as tmp:
    for name in ('HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','TMPDIR','XDG_CACHE_HOME'):
        os.environ[name]=tmp
    root=workspace_ready(Path(tmp))
    theme(root)
    if '--theme-only' not in sys.orig_argv:
        reference(root)
