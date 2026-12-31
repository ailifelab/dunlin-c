"""只控制自启、无账号的真实 Copilot 窗口。固定回环仅接受合成请求，不会审批工具或访问外部。"""
import contextlib
import http.server
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import threading
import time
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_copilot as gui
from cli_desktop_saved_permissions import prepare_chats
from cli_desktop_turn_inputs import Peer

tool=Path(sys.argv[6]).resolve(strict=True)
source=sys.argv[7]
log=gui.evidence
assert __debug__ and gui.apple and gui.macbin.is_file()
def emit(*a):
    print(*a,flush=True)
    with (log/'run.log').open('a') as f: print(*a,file=f)
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
class Fixture(Peer):
    def do_GET(self):
        assert not self.headers.get("Authorization")
        self.server.routes.append(["GET",self.path])
        body=json.dumps(dict(data=[{"object":"model","id":"wire"},{"object":"model","id":"wire-new"}])).encode()
        self.send_response(200);self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(body)));self.end_headers()
        self.wfile.write(body)
    def do_POST(self):
        self.server.routes.append(["POST",self.path])
        super().do_POST()
def setup(base,peer):
    root,work,modes,call=prepare_chats(base,peer)
    n=2
    for i in range(1,10):
        url="http://127.0.0.1:%s/fixture%d/v1"%(peer.server_port,i)
        n=call("--revision",str(n),"provider-add","p%d"%i,"服务商 %02d"%i,"chat",url)["revision"]
        n=call("--revision",str(n),"model-add","p%d"%i,"m%d"%i,"wire%d"%i,"模型 %02d"%i,"256")["revision"]
    assert n==20 and not peer.routes
    (root/"settings.json").write_text(json.dumps(dict(profileID="saved",theme="system",showReasoning=False,
        defaultProfileID="saved",general=dict(defaultPermissionMode="agent",sendKey="commandReturn"))))
    return root,call
def run():
    assert Path(tempfile.gettempdir()).resolve()==Path('/private/tmp')
    with tempfile.TemporaryDirectory(prefix='dl-bridge-') as tmp, http.server.HTTPServer(('127.0.0.1',0),Fixture) as peer:
        base=Path(tmp).resolve()
        peer.calls,peer.routes=[],[]
        peer.timeout=12
        thread=threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        root,call=setup(base,peer)
        paths=[gui.macbin,gui.macbin.parent/'Dunlin Copilot.debug.dylib',gui.cli,tool,__file__]
        pins=list(map(sha,paths))
        emit("begin",time.strftime("%Y-%m-%d %H:%M:%S"),pins)
        history=[]
        def verify_roundtrip():
            status=call('providers')
            assert (status['revision'],len(status['providers']),len(status['models']))==(24,11,11)
            assert sum(p['id']=='p9' and p['name']=='验收九号' for p in status['providers'])==1
            assert sum(m['id']=='m9' and m['model']=='wire9' and m['name']=='验收模型九' and m['providerID']=='p9' for m in status['models'])==1
            added=[p for p in status['providers'] if p['name']=='验收新增']
            assert len(added)==1
            details=call('profile-provider',added[0]['id'])['provider']
            assert details['routeID']=='fixture-new' and details['testModel']=='wire'
            assert sum(m['model']=='wire-new' and m['providerID']==added[0]['id'] and m['name']=='验收新模型' for m in status['models'])==1
            assert peer.routes==[['GET','/fixture9/v1/models'],['GET','/trial/v1/models'],['POST','/v1/chat/completions']],peer.routes
            assert peer.calls==['第一行\n第二行'],peer.calls
            rows=call('messages','full-access')['messages']
            assert [(r['role'],r['content']) for r in rows]==[('user',peer.calls[0]),('assistant','已收到')],rows
            emit("PASS 11 providers / 11 models / launch revision 20 -> 24 / two catalog lookups / one multiline turn")
        def ax(*args):
            p=subprocess.run([tool,str(proc.pid),gui.app,root,*map(str,args)],text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=14)
            if p.returncode:raise RuntimeError((args,p.returncode,p.stdout[:80],p.stderr[:110]))
            return p.stdout
        stream=sys.stdin if source=="-" else Path(source).open()
        with gui.graphical_owner(base,root) as proc:
            emit("READY loopback",peer.server_port)
            def get():return json.loads(ax('list'))
            def match(nodes,name):
                if name=="chat.input":
                    return [n for n in nodes if n.get('id')==name and n.get('r')=='AXTextArea']
                if name.startswith("#"):return [n for n in nodes if n['i']==int(name[1:])]
                return [n for n in nodes if name in [n.get(x) for x in ('id','title','label','v','ph')]]
            def pick(nodes,name):
                result=match(nodes,name)
                assert len(result)==1,(name,len(result))
                return result[0]
            def command(words):
                op,*args=words
                if op=="check":
                    status=call("providers")
                    emit("inventory",status['revision'],len(status['providers']),len(status['models']),
                         [(x['name'],x.get('model')) for x in status['providers']+status['models'] if x['name'].startswith('验收')])
                    emit("requests",peer.routes,peer.calls)
                elif op=="front":ax("front");time.sleep(.35)
                elif op=="access":emit(ax("access").strip())
                elif op=="roundtrip":verify_roundtrip()
                elif op=="owner-turn":
                    sys.path.insert(0,str(Path(__file__).resolve().parent))
                    from turn import PROMPT,verify_turn
                    model,=[m for m in call('providers')['models'] if m['id']=='saved']
                    verify_turn(call,model,"fixture","已收到",lambda **kw:emit(json.dumps(kw,ensure_ascii=False)))
                    assert peer.calls==[PROMPT] and peer.routes==[['POST','/v1/chat/completions']]
                    emit('PASS single inbound GUI task')
                elif op=="closeSettings":ax(op,"com_apple_SwiftUI_Settings_window");time.sleep(.5)
                elif op in ("key","text"):
                    ax(op,args[0]);time.sleep(.35)
                elif op=="wait":time.sleep(min(float(args[0]),6))
                elif op=="find":
                    nodes=get()
                    regex=re.compile(args[0] if args else '.')
                    subset=[{k:v for k,v in i.items() if k!='xywh'} for i in nodes if regex.search(str(i))]
                    emit("nodes",len(nodes),'matches',len(subset))
                    for item in subset[:int(args[1]) if len(args)>1 else 22]:emit(json.dumps(item,ensure_ascii=False))
                elif op=="save":
                    nodes=get()
                    assert re.fullmatch('[a-zA-Z0-9_-]+',args[0])
                    with (log/(args[0]+'.json')).open("x") as f:json.dump(nodes,f,ensure_ascii=False,indent=1)
                    emit("saved",args[0],len(nodes))
                elif op=="expect":
                    end=time.monotonic()+6
                    while True:
                        nodes=get()
                        results=match(nodes,args[0])
                        if len(results)==int(args[1]) and (len(args)<3 or all(args[2] in str(x) for x in results)):break
                        assert time.monotonic()<end,(args,len(results))
                        time.sleep(.15)
                elif op=="requests":
                    assert len(peer.routes)==int(args[0]) and all(x[0]==args[1] for x in peer.routes),peer.routes
                elif op=="sent":
                    assert peer.calls[-1]==args[0].replace("\\n","\n"),peer.calls
                elif op in ('press','focus','set','fill','show','info'):
                    n=pick(get(),args[0])
                    if op=='info':emit(json.dumps(n,ensure_ascii=False))
                    else:
                        assert not n.get('disabled'),args
                        payload=[t.replace('LOOP',str(peer.server_port)).replace('\\n','\n') for t in args[1:]]
                        ax(op,args[0],*payload);time.sleep(.4)
                else:raise ValueError(words)
            for line in stream:
                if not line.strip() or line.startswith('//'):continue
                if line.strip()=="end":break
                for cmd in line.strip().split(" && "):
                    words=shlex.split(cmd)
                    try:
                        command(words)
                        history.append(cmd)
                        emit("PASS",cmd)
                    except Exception as e:
                        emit("FAIL",cmd,str(e)[:220])
                        if source!="-":raise
                        break
                emit("READY")
        peer.shutdown();thread.join(5)
        (log/'steps.txt').write_text('\n'.join(history)+'\n')
        pref=json.loads((root/"settings.json").read_bytes())
        assert pref["general"]["defaultPermissionMode"]=="agent"
        status=call('providers')
        emit("cold",status['revision'],len(status['providers']),len(status['models']),"agent")
        if "roundtrip" in history:verify_roundtrip()
        assert pins==list(map(sha,paths))
        emit("PASS normal shutdown, no binary drift")
if __name__=='__main__':run()
