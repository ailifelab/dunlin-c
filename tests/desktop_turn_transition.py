#!/usr/bin/env python3
"""A new accepted turn must not inherit a prior terminal error while active."""
import ctypes as C,http.server,json,pathlib,socketserver,subprocess,sys,tempfile,threading
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
libpath=str(pathlib.Path(sys.argv[1]).resolve());lib=C.CDLL(libpath);P,S=C.c_void_p,C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_run',[P,S,S,S,P],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_read_view',[S,S],P)]:
 f=getattr(lib,n);f.argtypes=a;f.restype=r
def take(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
if len(sys.argv)>2 and sys.argv[2]=='--child':
 db=lib.dc_open(sys.argv[3].encode());assert db;lib.dc_run(db,b'chat',sys.argv[4].encode(),b'new-pending',None);raise SystemExit(5)
started=threading.Event();release=threading.Event();requests=[]
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));prompt=next(m['content'] for m in reversed(q['messages']) if m['role']=='user');requests.append(prompt)
  if prompt=='fail-prior':code=503;value=dict(error=dict(message='Owned preceding request failure.'))
  else:
   if requests.count('new-pending')==1:started.set();assert release.wait(20)
   code=200;value=dict(choices=[dict(index=0,message=dict(role='assistant',content='Separate turn completed.'),finish_reason='stop')])
  body=json.dumps(value).encode()
  try:self.send_response(code);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
  except (BrokenPipeError,ConnectionResetError):pass
class Server(socketserver.ThreadingMixIn,http.server.HTTPServer):daemon_threads=True
server=Server(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
try:
 with tempfile.TemporaryDirectory(prefix='dunlin-turn-transition-') as tmp:
  root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();db=lib.dc_open(str(state).encode());assert db;assert lib.dc_add_chat(db,b'chat',b'Transition',str(work).encode())
  config=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',stream=False,desktop_tools='noTools',max_tokens=256)
  raw=json.dumps(config).encode();result=take(lib.dc_run(db,b'chat',raw,b'fail-prior',None));assert result['status']=='failed',result
  def source():
   with sqlite3.connect(state/'conversations.sqlite') as sql:return json.loads(sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0])
  before=source();assert before['status']>0 and before['detail'] and not before['active']
  prior=take(lib.dc_read_view(str(state).encode(),b'{"op":"chat.outcomes","chat":"chat"}'))['data'];assert len(prior)==1
  invalid=take(lib.dc_run(db,b'chat',raw,b'',None));assert invalid['status']!='completed';assert source()==before and requests==['fail-prior']
  lib.dc_close(db);child=subprocess.Popen([sys.executable,'-B',__file__,libpath,'--child',str(state),raw.decode()],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   assert started.wait(10);active=source();assert active['active']
   assert 'status' not in active and 'detail' not in active,('New pending turn inherited old terminal result',active.get('status'),active.get('detail'))
   child.kill();child.communicate(timeout=5);release.set();db=lib.dc_open(str(state).encode());assert db
   try:
    result=take(lib.dc_run(db,b'chat',raw,None,None));assert result['status']=='completed',result
    final=source();assert [m['content'] for m in final['messages'] if m['role']=='user']==['fail-prior','new-pending']
    outcomes=take(lib.dc_read_view(str(state).encode(),b'{"op":"chat.outcomes","chat":"chat"}'))['data'];assert len(outcomes)==1 and outcomes[0]['text']==prior[0]['text']
   finally:lib.dc_close(db)
  finally:
   release.set()
   if child.poll() is None:child.kill();child.communicate(timeout=5)
  print('PASS invalid new input preserves prior terminal state; accepted pending turn clears stale error; prior failure/history survive crash and same-turn recovery')
finally:server.shutdown();server.server_close()
