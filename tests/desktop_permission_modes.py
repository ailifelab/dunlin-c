"""Actual shared C run/approval/effect fixture. No live model or user state."""
import socketserver
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys
import subprocess
import tempfile
import threading

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P),('dc_workspace_request',[P,S],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
Event=C.CFUNCTYPE(None,P,S,S); Approve=C.CFUNCTYPE(C.c_int,P,S,S); Cancel=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure): _fields_=[('user',P),('event',Event),('approve',Approve),('cancelled',Cancel)]
approvals=[]; proposal=None; received=[]
@Event
def event(*args): pass
@Approve
def deny(_,tool,args): approvals.append((tool.decode(),json.loads(args))); return 0
@Cancel
def cancelled(_): return 0
hooks=Hooks(None,event,deny,cancelled)
needs_workspace_guest = sys.platform == 'darwin'
missing_guest = 'macOS workspace execution requires a configured Dunlin guest'
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));received.append(request)
        if request['messages'][-1]['role']=='tool': message=dict(role='assistant',content='TOOL_FINISHED')
        else:
            tool,args=proposal
            message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-call',type='function',function=dict(name=tool,arguments=json.dumps(args)))])
        data=json.dumps(dict(choices=[dict(message=message,finish_reason='tool_calls' if message.get('tool_calls') else 'stop')])).encode()
        self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
class ThreadedHTTPServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=ThreadedHTTPServer(('127.0.0.1',0),Model)
threading.Thread(target=server.serve_forever,daemon=True).start()
def take(p):
    assert p
    try:return json.loads(C.string_at(p))
    finally:lib.dc_free(p)
def api(body):return take(lib.dc_workspace_request(store,json.dumps(body).encode()))
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-permission-fixture-') as tmp:
        root=Path(tmp).resolve();state=root/'state';state.mkdir(mode=0o700);work=root/'workspace';work.mkdir()
        (work/'source.txt').write_text('OWNED_READ_ONLY_SOURCE')
        store=lib.dc_open(os.fsencode(state));assert store
        try:
            def run(identifier,mode,tool,args,expect,policy='ask',rounds=8,terminal_review=False,denial=None):
                global proposal
                assert lib.dc_add_chat(store,identifier.encode(),identifier.encode(),os.fsencode(work))
                assert api(dict(op='permissions.get',chat=identifier))['data']['mode']=='request'
                if mode is not None:assert api(dict(op='permissions.set',chat=identifier,mode=mode))['ok']
                proposal=(tool,args);before=len(approvals)
                config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',stream=False,max_tokens=256,desktop_tools=policy,_permission_mode='full-access',max_rounds=rounds)
                if terminal_review:config['desktop_terminal_review']=True
                reply=take(lib.dc_run(store,identifier.encode(),json.dumps(config).encode(),b'Owned permission regression',C.byref(hooks)))
                assert reply['status']==expect,(identifier,reply,[m['content'] for m in received[-1]['messages'] if m['role']=='tool'])
                if denial is not None:
                    assert denial in reply['text'], (identifier, reply)
                return len(approvals)-before
            for mode in ('request','agent','full-access'):
                assert run(mode+'-read',mode,'read_file',dict(path='source.txt'),'completed')==0
                # macOS resolves the bound workspace directly for literal pwd.
                assert run(mode+'-pwd',mode,'shell',dict(command='pwd'),'completed')==0
                target=mode+'-write.txt'
                expected='denied' if mode=='request' else 'completed'
                assert run(mode+'-write',mode,'write_file',dict(path=target,text='OWNED_WRITE',expected_sha256='new'),expected)==(mode=='request')
                assert (work/target).exists()==(mode!='request')
                if mode!='request':assert (work/target).read_text()=='OWNED_WRITE'
                risky=mode+'-shell.txt'
                shell_allowed = mode == 'full-access' and not needs_workspace_guest
                assert run(mode+'-shell',mode,'shell',dict(command='printf OWNED_SHELL > '+risky),
                           'completed' if shell_allowed else 'denied',
                           denial=missing_guest if needs_workspace_guest and mode=='full-access' else None)==(
                               mode!='full-access')
                assert (work/risky).exists()==shell_allowed, (
                    mode, [m['content'] for m in received[-1]['messages'] if m['role']=='tool'])
                if shell_allowed:assert (work/risky).read_text()=='OWNED_SHELL'
            for mode in ('request','agent','full-access'):
                assert run(mode+'-system-deny',mode,'shell',dict(command="printf '%s' rm /"),'denied',
                           denial='Forbidden: destructive system operation')==0
            assert run('default-request',None,'write_file',dict(path='default-denied.txt',text='NO',expected_sha256='new'),'denied')==1
            assert not (work/'default-denied.txt').exists()
            for mode in ('agent','full-access'):
                target=mode+'-terminal-denied.txt'
                assert run(mode+'-terminal',mode,'write_file',dict(path=target,text='NO',expected_sha256='new'),
                           'denied',terminal_review=True)==1
                assert not (work/target).exists()
                assert api(dict(op='permissions.get',chat=mode+'-terminal'))['data']['mode']==mode
            (work/'patch.txt').write_text('before')
            assert run('agent-patch','agent','patch_file',dict(path='patch.txt',old_text='before',new_text='after',expected_sha256=hashlib.sha256(b'before').hexdigest()),'completed')==0
            assert (work/'patch.txt').read_text()=='after'
            assert not api(dict(op='permissions.set',chat='agent-patch',mode='invalid'))['ok']
            assert not api(dict(op='permissions.set',chat='agent-patch',mode='full-access\0request'))['ok']
            for restriction in ('readOnly','noTools'):
                target='restricted-'+restriction+'.txt'
                assert run('restricted-'+restriction,'full-access','write_file',dict(path=target,text='DENIED',expected_sha256='new'),'failed',policy=restriction)==0
                assert not (work/target).exists()
            assert lib.dc_add_chat(store,b'crash-active',b'Owned interrupted turn',os.fsencode(work))
            assert api(dict(op='permissions.set',chat='crash-active',mode='agent'))['ok']
        finally:lib.dc_close(store)
        # A real process exits at tool.start, after a durable active checkpoint
        # and before the tool call. Do not bypass the store's writer guard.
        proposal=('read_file',dict(path='source.txt'))
        config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',stream=False,desktop_tools='ask')
        child = r"""
import ctypes as C,sys,os
P=C.c_void_p;S=C.c_char_p;l=C.CDLL(sys.argv[1]);l.dc_open.argtypes=[S];l.dc_open.restype=P;l.dc_run.argtypes=[P,S,S,S,P];l.dc_run.restype=P
E=C.CFUNCTYPE(None,P,S,S);A=C.CFUNCTYPE(C.c_int,P,S,S);X=C.CFUNCTYPE(C.c_int,P)
@E
def event(_,name,text):
 if name==b'tool.start':os._exit(79)
@A
def deny(*args):return 0
@X
def cancelled(*args):return 0
class Hooks(C.Structure):_fields_=[('user',P),('event',E),('approve',A),('cancelled',X)]
h=Hooks(None,event,deny,cancelled);store=l.dc_open(os.fsencode(sys.argv[2]));assert store;l.dc_run(store,b'crash-active',sys.argv[3].encode(),b'Owned crash boundary',C.byref(h));raise SystemExit(78)
"""
        stopped=subprocess.run([sys.executable,'-B','-c',child,str(Path(sys.argv[1]).resolve()),str(state),json.dumps(config)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,universal_newlines=True)
        assert stopped.returncode==79,(stopped.returncode,stopped.stderr)
        store=lib.dc_open(os.fsencode(state));assert store
        try:
            assert api(dict(op='permissions.get',chat='full-access-read'))['data']['mode']=='full-access'
            assert api(dict(op='permissions.set',chat='crash-active',mode='full-access'))['error']=='active_turn'
            assert api(dict(op='permissions.get',chat='crash-active'))['data']['mode']=='agent'
        finally:lib.dc_close(store)
    print('PASS shared C per-chat permission guards; native modes preserve behavior; terminal review requires a response even in agent/full-access; fixture cleaned')
finally:server.shutdown();server.server_close()
