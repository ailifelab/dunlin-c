"""Actual 120s idle deadline through native C transport and outcome read API."""
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
lib=C.CDLL(str(Path(sys.argv[1]).resolve()));P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),
 ('dc_add_chat',[P,S,S,S],C.c_int),('dc_open_chat_worker',[P,S],P),
 ('dc_read_view',[S,S],P),('dc_run_message_with_secret',[P,S,S,S,P,S,S,C.POINTER(C.c_int)],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
def take(p):
    assert p
    try:return json.loads(C.string_at(p))
    finally:lib.dc_free(p)
mode=sys.argv[3] if len(sys.argv)>3 else 'visible'
assert mode in ('visible','silent','off','twice','complete','filtered')
release=threading.Event();observed=dict(mode=mode,posts=0)
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_):pass
    def do_POST(self):
        request=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert request['stream']
        observed['posts']+=1
        assert request==observed.setdefault('request',request)
        self.send_response(200);self.send_header('Content-Type','text/event-stream');self.end_headers()
        if mode=='complete' or observed['posts']>1 and mode!='twice':
            self.wfile.write(b'data: {"choices":[{"index":0,"delta":{"content":"RECOVERED"},"finish_reason":"stop"}]}\n\ndata: [DONE]\n\n')
            self.wfile.flush()
            if mode!='complete':return
        else:
            delta=dict(role='assistant')
            if mode=='visible':delta['content']='OWNED_PARTIAL'
            else:
                delta['reasoning_content']='thinking'
                delta['tool_calls']=[dict(index=0,id='unfinished',type='function',function=dict(name='unfinished',arguments='{'))]
            frame=dict(choices=[dict(index=0,delta=delta,finish_reason=None)])
            self.wfile.write(('data: '+json.dumps(frame)+'\n\n').encode());self.wfile.flush()
        observed['lastByteAt']=time.monotonic();release.wait(130)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
    thread=threading.Thread(target=peer.serve_forever,daemon=True);thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix='timeout-idle-native-') as tmp:
            root=Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir()
            owner=lib.dc_open(str(state).encode());assert owner
            assert lib.dc_add_chat(owner,b'owned',b'Owned idle timeout',str(work).encode())
            worker=lib.dc_open_chat_worker(owner,b'owned');assert worker
            cfg=dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned',stream=True,max_tokens=256)
            if mode=="off":cfg["desktop_retry_policy"]="off"
            if mode=='filtered':cfg['desktop_retry_policy']=dict(mode='normal',retryableCodes=['RATE_LIMIT'])
            try:
                committed=C.c_int();started=time.monotonic()
                result=take(lib.dc_run_message_with_secret(worker,b'owned',json.dumps(cfg).encode(),b'Return the owned response.',None,b'',None,C.byref(committed)))
                elapsed=time.monotonic()-started
                print(mode,observed['posts'],elapsed,result['status'],result['text'][:80],flush=True)
                assert observed['posts']==(2 if mode in ('silent','twice') else 1)
                expected=240 if mode=='twice' else 120
                assert expected<=elapsed<expected+10,elapsed
                if mode in ('silent','complete'):
                    assert result['status']=='completed' and result['text']=='RECOVERED',result
                    observed.update(result=result,seconds=elapsed)
                else:
                    assert result['status']=='timeout' and result['text'].startswith('model_idle_timeout:'),result
                    view=take(lib.dc_read_view(str(state).encode(),b'{"op":"chat.outcomes","chat":"owned"}'))
                    assert view['ok'] and len(view['data'])==1,view
                    outcome=view['data'][0]
                    assert outcome['timeoutReason']=='model_idle_timeout' and '中途停止' in outcome['text'],outcome
                    observed.update(result=result,seconds=elapsed,outcome=outcome,committed=bool(committed.value))
            finally:lib.dc_close(worker);lib.dc_close(owner)
    finally:release.set();peer.shutdown();thread.join()
observed.update(status='pass',sdkSHA256=hashlib.sha256(Path(sys.argv[1]).read_bytes()).hexdigest(),scope='Native desktop C request/transport/outcome projection, actual 120s idle peer; no SwiftUI visual claim')
Path(sys.argv[2]).write_text(json.dumps(observed,ensure_ascii=False,indent=2)+'\n')
print('PASS actual native idle deadline and readable distinct outcome')
