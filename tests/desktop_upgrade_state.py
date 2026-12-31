#!/usr/bin/env python3
"""Two separately installed versions preserve owned configuration and real chat state."""
import ctypes as C,json,pathlib,sys,http.server,threading,hashlib
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));root=pathlib.Path(sys.argv[2]).resolve();mode=sys.argv[3];root.mkdir(parents=True,exist_ok=True);store=root/'data';store.mkdir(mode=0o700,exist_ok=True);work=root/'work';work.mkdir(exist_ok=True)
P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_workspace_request',[P,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P),('dc_messages',[P,S],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
def decode(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
h=lib.dc_open(str(store).encode());assert h
def ok(op,**kw):
 r=decode(lib.dc_workspace_request(h,json.dumps(dict(op=op,**kw)).encode()));assert r['ok'],r;return r.get('data')
try:
 if mode=='seed':
  class Peer(http.server.BaseHTTPRequestHandler):
   def log_message(self,*a):pass
   def do_POST(self):
    self.rfile.read(int(self.headers['Content-Length']));raw=json.dumps({'choices':[{'message':{'role':'assistant','content':'Owned upgrade answer 中文'},'finish_reason':'stop'}]}).encode();self.send_response(200);self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  server=http.server.HTTPServer(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
  model=dict(id='upgrade-model',name='Owned hidden model',endpoint='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',protocolName='chat',maxOutput=4096,authentication='none',chatVisible=False)
  registry=ok('config.save',revision=0,models=[model],providers=[])
  ok('projects.create',id='upgrade-project',name='Owned upgrade project',path=str(work),instructions='Retain exact project instructions 中文',model=model['id'],policy='ask',context=[])
  assert lib.dc_add_chat(h,b'upgrade-chat',b'Owned upgrade history',str(work).encode())
  ok('chats.update',id='upgrade-chat',field='model',value=model['id'])
  cfg=dict(ok('config.model',id=model['id'],revision=registry['revision']),stream=False,desktop_tools='noTools')
  result=decode(lib.dc_run(h,b'upgrade-chat',json.dumps(cfg).encode(),b'Keep owned history through upgrade.',None));assert result['status']=='completed',result
  server.shutdown();server.server_close()
 def snapshot():return dict(config=ok('config.list'),project=ok('projects.list'),chat=ok('chats.metadata',id='upgrade-chat'),messages=decode(lib.dc_messages(h,b'upgrade-chat')))
 actual=snapshot();expected=root/'expected.json'
 if mode=='seed':expected.write_text(json.dumps(actual,ensure_ascii=False,sort_keys=True))
 else:assert actual==json.loads(expected.read_text()),'Upgrade altered owned model visibility/project/instructions/chat/history'
 print('PASS',mode,hashlib.sha256(expected.read_bytes()).hexdigest(),'actual C config/project/history preserved; isolated noTools HTTP fixture, no credentials')
finally:lib.dc_close(h)
