import sys,os,json,threading,subprocess,tempfile,time,pty,select,shlex
from pathlib import Path
sys.path.insert(0,"tests")
import desktop_live_collaboration_permissions as a
from desktop_live_permissions import write,grant_rows
from desktop_skill_draft_management import wire
sdk=a.SDK(sys.argv[1])
cli,window=sys.argv[2:4]
os.umask(0o077)
class Loop(a.BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_POST(self):
        request=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert self.path=='/v1/chat/completions' and request['model']=='fixture'
        assert not self.headers.get("Authorization")
        if case in ('retired','presented') and not (root/'oldheld').exists():
            (root/'oldheld').touch()
            for _ in range(400):
                if (root/'next').exists():return
                time.sleep(.05)
            return
        n=len(self.server.calls)
        self.server.calls.append(n)
        print('loop',n,self.path,request.get('stream'),request['model'])
        # 在同一次运行内通过多次短请求跨过票据时限，不调整客户端预算。
        interim=case in ('expiry','late') and 1<=n<=4
        last=5 if case in ('expiry','late') else 1
        if n==1:
            assert (root/'work/first.txt').read_text()=='owned:first.txt'
            (root/'held').touch()
            if case=='partial':
                time.sleep(1)
                return
        if interim:
            time.sleep(16)
        if n==last:
            for _ in range(2400):
                if (root/'release').exists():break
                time.sleep(.05)
            else: raise TimeoutError('no release')
        assert n<=last
        path='first.txt' if n==0 else 'next.txt'
        call=a.tool(*write(path),f'owned-{n}')
        if interim:call=a.tool('read_file',dict(path='first.txt'),f'owned-read-{n}')
        message=dict(role="assistant",content=None,tool_calls=[call])
        if request.get("stream"):
            call["index"]=0
            data=b"data: "+wire(dict(choices=[dict(index=0,delta=message,finish_reason="tool_calls")]))+b"\n\ndata: [DONE]\n\n"
        else:data=wire(dict(choices=[dict(index=0,message=message,finish_reason="tool_calls")]))
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream" if request.get("stream") else "application/json")
        self.send_header("Content-Length",str(len(data)))
        self.end_headers()
        self.wfile.write(data)

def attempt(args,answer=None,code=0,pipe=False):
    master,slave=pty.openpty()
    try:
        with subprocess.Popen([cli,*args],stdin=subprocess.DEVNULL if pipe else slave,stderr=slave,stdout=subprocess.PIPE) as p:
            if answer:
                assert select.select([master],[],[],8)[0]
                prompt=os.read(master,4096)
                assert b'Identity local, chat '+args[5].encode() in prompt,prompt
                os.write(master,answer)
            out=p.communicate(timeout=8)[0]
            print('CLI',args[3:6],args[6].split('@')[0],'answer',answer,'pipe',pipe,'exit',p.returncode,out[:180])
            assert p.returncode==code
            if not code:assert json.loads(out)==dict(status='submitted_for_desktop_review',chat=args[5])
    finally:os.close(slave);os.close(master)

def wait(name):
    for _ in range(800):
        if (root/name).exists():return
        if proc.poll()!=None:raise RuntimeError((proc.returncode,name))
        time.sleep(.05)
    raise TimeoutError(name)
def copied(name):
    wait(name)
    cmd=shlex.split((root/name).read_text())
    assert Path(cmd[0]).name=='dunlin'
    assert cmd[1:7]==['--desktop-data',str(state),'--identity','local','permissions',chat],cmd[:7]
    assert len(cmd)==8 and cmd[7].startswith('request@') and len(cmd[7])==40
    return cmd[1:]
def read_mode():
    body=subprocess.check_output([cli,'--desktop-data',str(state),'--identity','local','permissions',chat],timeout=10)
    row=json.loads(body)
    print('CLI permissions',chat,row)
    return row['mode']

for case in sys.argv[4:]:
    print('START',case)
    with tempfile.TemporaryDirectory() as folder,a.ModelServer(('127.0.0.1',0),Loop) as peer:
        root=Path(folder).resolve()
        chat='agent-manual' if case=='manual' else 'alpha'
        state=root/'data'
        state.mkdir(mode=0o700)
        cat=sdk.lib.dc_identity_open(os.fsencode(state))
        rows=sdk.take(sdk.lib.dc_identity_request(cat,b'{"op":"list"}'))['data']
        sdk.lib.dc_identity_close(cat)
        identity=Path(next(r['directory'] for r in rows if r['selected']))
        assert identity==state
        # 新建离线样本，运行后只执行收窄。模型回复仅限本目录两个固定文件。
        (identity/'settings.json').write_bytes(wire(dict(profileID='profile',theme='system',showReasoning=False,general=dict(defaultPermissionMode='agent',notifyOnCompletion=False))))
        if case=='partial':
            (identity/'settings.json').write_bytes(wire(dict(general=dict(defaultPermissionMode='agent',notifyOnCompletion=False))))
        owner=sdk.lib.dc_open(os.fsencode(identity))
        assert owner
        a.seed(sdk,owner,root,peer.server_port)
        assert sdk.lib.dc_add_chat(owner,b'alpha',b'alpha',os.fsencode(root/'work'))
        sdk.get(owner,'chats.update',id='alpha',field='model',value='profile')
        sdk.lib.dc_close(owner)
        initial=read_mode()
        peer.calls=[]
        threading.Thread(target=peer.serve_forever,daemon=True).start()
        proc=subprocess.Popen([window,str(root),case,'--data-dir',str(state)],cwd=root)
        try:
            if case=='partial':
                assert proc.wait(timeout=45)==0
                gui,live,pending=(root/'observed').read_text().split()
                cold=read_mode()
                first=root/'work/first.txt'
                print('CONTROL',dict(initial=initial,gui=gui,live=live,pending=pending,cold=cold,wrote=first.exists()))
                assert gui==live==initial==cold
                assert (pending=='true')==(live=='request')
                assert first.exists()==(live=='agent')
                if first.exists():assert first.read_text()=='owned:first.txt'
                assert not (root/'work/next.txt').exists()
                print('PASS partial')
                continue
            if case=='presented':
                attempt(copied('previous'),b'y\n')
            if case=='late':
                attempt(copied('late'),b'y\n')
                wait('shown')
                start=time.monotonic()
                time.sleep(61)
                print('panel open seconds',time.monotonic()-start)
                (root/'elapsed').touch()
            if case=='retired':
                previous=copied('previous')
                wait('new')
                attempt(previous,b'y\n')
                time.sleep(.65)
                (root/'stale.sent').touch()
            if case=='expiry':
                expired=copied('expired')
                start=time.monotonic()
                time.sleep(61)
                attempt(expired,b'y\n')
                time.sleep(.75)
                print('expired elapsed',time.monotonic()-start)
                (root/'expired.sent').touch()
            old=copied('old')
            args=copied('fresh')
            assert old!=args
            attempt(args,code=64,pipe=True)
            attempt(args[:3]+['other']+args[4:],code=69)
            attempt(args[:-1]+[args[-1].replace('request@','full-access@')],code=64)
            attempt(args,b'n\n',1)
            forged=args[:-1]+['request@'+'0'*32]
            for stale in (old,args[:5]+['wrong',args[-1]],forged):
                attempt(stale,b'y\n')
                time.sleep(.55)
            (root/'negative').touch()
            wait('ready')
            attempt(args,b'y\n')
            wait('changed')
            attempt(args,b'y\n')
            time.sleep(.65)
            (root/'replayed').touch()
            assert proc.wait(timeout=55)==0
            assert peer.calls==list(range(6 if case in ("expiry","late") else 2)) and (root/'work/first.txt').read_text()=='owned:first.txt'
            assert not (root/'work/next.txt').exists()
            receipts=grant_rows(identity/'conversations.sqlite',chat)
            print('receipts',receipts)
            if case in ('expiry','late'):
                assert all(row[0]=='read_file' for row in receipts[1:-1])
                receipts=[row for row in receipts if row[0]=='write_file']
            assert [row[3] for row in receipts]==['expired','interrupted']
            assert len(receipts)==2 and receipts[0][:3]==(*write('first.txt'),1) and receipts[1][:3]==(*write('next.txt'),0)
            owner=sdk.lib.dc_open(os.fsencode(identity))
            assert owner
            saved=sdk.get(owner,'permissions.get',chat=chat)
            sdk.lib.dc_close(owner)
            print('saved',saved)
            assert saved['mode']==initial==read_mode()=='agent'
            assert json.loads((identity/'settings.json').read_bytes())['general']['defaultPermissionMode']=='agent'
            print('PASS',case)
        finally:
            (root/'release').touch()
            peer.shutdown()
            if proc.poll() is None:proc.wait(timeout=40)
