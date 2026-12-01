#!/usr/bin/env python3
"""Crash/resume exact effective prompts with absent, empty and explicit base text.
Actual C desktop service, isolated HTTP boundary; no tools or account credentials.
"""
import ctypes as C
import http.server,json,pathlib,socketserver,subprocess,sys,tempfile,threading
libpath=str(pathlib.Path(sys.argv[1]).resolve());lib=C.CDLL(libpath);P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P),('dc_messages',[P,S],P),('dc_workspace_request',[P,S],P)]:
 fn=getattr(lib,name);fn.argtypes=args;fn.restype=result
lib.dc_run_message_with_secret.argtypes=[P,S,S,S,P,S,S,C.POINTER(C.c_int)];lib.dc_run_message_with_secret.restype=P

def run(db,chat,config,text,hooks):
 if '--native-message' in sys.argv:
  accepted=C.c_int()
  return lib.dc_run_message_with_secret(db,chat,config,text,hooks,b'',None,C.byref(accepted))
 return lib.dc_run(db,chat,config,text,hooks)

def take(pointer):
 assert pointer
 try:return json.loads(C.string_at(pointer))
 finally:lib.dc_free(pointer)
if len(sys.argv)>2 and sys.argv[2]=='--child':
 db=lib.dc_open(sys.argv[3].encode());assert db;run(db,b'chat',sys.argv[4].encode(),b'Original question',None);raise SystemExit(5)
requests=[];started=threading.Event();release=threading.Event()
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(request)
  if len(requests)==1:started.set();assert release.wait(15)
  data=json.dumps(dict(choices=[dict(index=0,message=dict(role='assistant',content='Completed observation-free response.'),finish_reason='stop')])).encode()
  try:self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
  except (BrokenPipeError,ConnectionResetError):pass
class ThreadedHTTPServer(socketserver.ThreadingMixIn,http.server.HTTPServer):daemon_threads=True
server=ThreadedHTTPServer(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
try:
 for name,prompt in [('absent',None),('empty',''),('explicit','Original host setting.')]:
  requests.clear();started.clear();release.clear()
  with tempfile.TemporaryDirectory(prefix='dunlin-frozen-prompt-') as tmp:
   root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();db=lib.dc_open(str(state).encode());assert db;assert lib.dc_add_chat(db,b'chat',b'Prompt',str(work).encode());lib.dc_close(db)
   config=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',stream=False,max_tokens=256,desktop_tools='ask' if '--ask' in sys.argv[2:] else 'noTools',desktop_profile_id='original',desktop_credential_revision=0)
   if prompt is not None:config['system_prompt']=prompt
   if '--empty-queue' in sys.argv:
    db=lib.dc_open(str(state).encode());assert db
    try:queued=take(lib.dc_workspace_request(db,b'{"op":"attachments.pendingList","chat":"chat"}'));assert queued['ok'];config['desktop_attachment_queue']=queued['data']['revision']
    finally:lib.dc_close(db)
   child=subprocess.Popen([sys.executable,'-B',__file__,libpath,'--child',str(state),json.dumps(config)]+(['--native-message'] if '--native-message' in sys.argv else []),stdout=subprocess.PIPE,stderr=subprocess.PIPE)
   try:
    assert started.wait(10),'Child never reached model boundary';child.kill();child.communicate(timeout=5);release.set()
    db=lib.dc_open(str(state).encode());assert db
    try:
     changed=dict(config,system_prompt='A changed default must wait.',show_reasoning=False,max_tokens=32)
     result=take(run(db,b'chat',json.dumps(changed).encode(),None,None));assert result['status']=='completed',(name,result)
     assert len(requests)==2 and requests[0]['messages']==requests[1]['messages'] and requests[1]['max_tokens']==256,(name,requests)
     messages=take(lib.dc_messages(db,b'chat'));assert [m['content'] for m in messages if m['role']=='user']==['Original question']
     assert messages[-1]['content']=='Completed observation-free response.'
    finally:lib.dc_close(db)
   finally:
    release.set()
    if child.poll() is None:child.kill();child.communicate(timeout=5)
   print('PASS exact admitted prompt recovery: '+name+' base, no Skills, changed defaults ignored, one original user message',flush=True)
finally:server.shutdown();server.server_close()
