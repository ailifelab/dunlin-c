"""Actual native desktop fresh snapshots; isolated store and HTTP peer."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading
from desktop_fixture_sqlite import connect
lib=C.CDLL(str(Path(sys.argv[1]).resolve()));P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),
 ('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_open_chat_worker',[P,S],P),('dc_run_message_with_secret',[P,S,S,S,P,S,S,C.POINTER(C.c_int)],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
def take(p):
    assert p
    try:return json.loads(C.string_at(p))
    finally:lib.dc_free(p)
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_):pass
    def do_POST(self):
        self.rfile.read(int(self.headers['Content-Length']))
        data=json.dumps(dict(choices=[dict(index=0,finish_reason='stop',message=dict(role='assistant',content='OWNED_DEFAULTS_OK'))])).encode()
        self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
observed=[]
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
    thread=threading.Thread(target=peer.serve_forever,daemon=True);thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix='timeout-defaults-') as tmp:
            root=Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir()
            store=lib.dc_open(str(state).encode());assert store
            try:
                project=take(lib.dc_workspace_request(store,json.dumps(dict(op='projects.create',id='owned',name='Owned',path=str(work),instructions='',model='',policy='ask',context=[])).encode()))
                assert project['ok'],project
                for name,limit in [('default',None),('zero',0),('five',300000),('ten',600000),('twenty',1200000)]:
                    assert lib.dc_add_chat(store,name.encode(),name.encode(),str(work).encode())
                    cfg=dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned',stream=False,max_tokens=256)
                    if limit is not None:cfg['task_timeout_ms']=limit
                    committed=C.c_int()
                    worker=lib.dc_open_chat_worker(store,name.encode());assert worker
                    try:result=take(lib.dc_run_message_with_secret(worker,name.encode(),json.dumps(cfg).encode(),b'Check owned default settings.',None,b'',None,C.byref(committed)))
                    finally:lib.dc_close(worker)
                    assert result['status']=='completed' and committed.value,result
                    with connect(state/'conversations.sqlite') as db:
                        snapshot=json.loads(db.execute('SELECT snapshot FROM run_records WHERE chat=?',(name,)).fetchone()[0])
                    assert snapshot['task_timeout_ms']==(limit or 0) and snapshot['_desktop_turn_defaults'],snapshot
                    assert 'timeout_ms' not in snapshot,snapshot
                    observed.append(dict(case=name,status='pass',snapshot=snapshot,result=result))
            finally:lib.dc_close(store)
    finally:peer.shutdown();thread.join()
Path(sys.argv[2]).write_text(json.dumps(observed,ensure_ascii=False,indent=2)+'\n')
print('PASS native desktop fresh default=0, explicit zero/5/10/20 preserved, no injected model wall-clock cap')
