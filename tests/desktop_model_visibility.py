#!/usr/bin/env python3
"""Actual C visibility persistence without route/history changes or deletion."""
import ctypes as C,json,pathlib,sys,tempfile,http.server,threading,socketserver
import desktop_fixture_sqlite as sqlite3
l=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_workspace_request',[P,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run_with_secret',[P,S,S,S,P,S],P)]:f=getattr(l,n);f.argtypes=a;f.restype=r
def decode(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:l.dc_free(p)
class Server(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  self.rfile.read(int(self.headers['Content-Length']));raw=json.dumps({'choices':[{'message':{'role':'assistant','content':'Retain the owned history'},'finish_reason':'stop'}]}).encode();self.send_response(200);self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
class ThreadServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=ThreadServer(('127.0.0.1',0),Server);threading.Thread(target=server.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix='dunlin-model-visibility-') as tmp:
 root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();h=l.dc_open(str(state).encode());assert h
 def req(op,**kw):return decode(l.dc_workspace_request(h,json.dumps(dict(op=op,**kw)).encode()))
 def ok(op,**kw):
  r=req(op,**kw);assert r['ok'],r;return r.get('data')
 model=dict(id='legacy',name='Legacy visible by default',endpoint='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',protocolName='chat',maxOutput=4096,authentication='none')
 registry=ok('config.save',revision=0,models=[model],providers=[]);settings=ok('config.model',id='legacy',revision=registry['revision']);assert 'chatVisible' not in settings
 assert l.dc_add_chat(h,b'owned-chat',b'Keep this chat',str(work).encode())
 ok('chats.update',id='owned-chat',field='model',value='legacy')
 wire=dict(settings,stream=False);answer=decode(l.dc_run_with_secret(h,b'owned-chat',json.dumps(wire).encode(),b'Keep the original user message',None,b''));assert answer['status']=='completed',answer
 with sqlite3.connect(state/'conversations.sqlite') as db:
  original=json.loads(db.execute("SELECT state FROM chats WHERE id='owned-chat'").fetchone()[0]);prior_active=original.get('active');original['active']=True;db.execute("UPDATE chats SET state=? WHERE id='owned-chat'",(json.dumps(original),))
 for value in [False,True,False]:
  registry=ok('config.save',revision=registry['revision'],models=[dict(model,chatVisible=value)],providers=[]);assert registry['models'][0]['chatVisible'] is value;assert ok('config.model',id='legacy',revision=registry['revision'])==settings
 for value in [0,1,'false',[],{}]:assert not req('config.save',revision=registry['revision'],models=[dict(model,chatVisible=value)],providers=[])['ok']
 with sqlite3.connect(state/'conversations.sqlite') as db:db.execute("CREATE TRIGGER owned_visibility_fault BEFORE INSERT ON configuration_model_visibility BEGIN SELECT RAISE(ABORT,'owned presentation fault');END")
 failed=req('config.save',revision=registry['revision'],models=[dict(model,chatVisible=True)],providers=[]);assert not failed['ok'] and ok('config.list')==registry,('presentation failure changed configuration/revision',failed)
 with sqlite3.connect(state/'conversations.sqlite') as db:db.execute('DROP TRIGGER owned_visibility_fault')

 with sqlite3.connect(state/'conversations.sqlite') as db:assert json.loads(db.execute("SELECT state FROM chats WHERE id='owned-chat'").fetchone()[0])==original
 with sqlite3.connect(state/'conversations.sqlite') as db:
  original['active']=prior_active;db.execute("UPDATE chats SET state=? WHERE id='owned-chat'",(json.dumps(original),))
 assert ok('chats.metadata',id='owned-chat')['model']=='legacy'
 l.dc_close(h);h=l.dc_open(str(state).encode());assert h;assert ok('config.list')==registry;assert ok('chats.metadata',id='owned-chat')['model']=='legacy';l.dc_close(h)
 if len(sys.argv)>2:
  old=C.CDLL(str(pathlib.Path(sys.argv[2]).resolve()));old.dc_read_view.argtypes=[S,S];old.dc_read_view.restype=P;old.dc_free.argtypes=[P]
  raw=old.dc_read_view(str(state).encode(),b'{"op":"config.list"}');assert raw
  try:legacy=json.loads(C.string_at(raw))
  finally:old.dc_free(raw)
  assert legacy.get('ok') and [m['id'] for m in legacy['data']['models']]==['legacy'],('older frozen client cannot read presentation-only changes',legacy)
  print('PASS exact frozen old client still reads the models after new visibility changes')

print('PASS actual C hidden-model persistence, strict boolean/legacy default contract, unchanged active route/settings/history and no deletion across restart')

server.shutdown();server.server_close()
