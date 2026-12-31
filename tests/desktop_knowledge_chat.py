#!/usr/bin/env python3
"""Actual C request projection with owned fixture model, no live credentials."""
import ctypes as C,json,sys,tempfile,pathlib,threading,http.server
# Linux 的桌面库内置 SQLite，试验写入使用独立进程，避免混用两个连接的文件锁。
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
lib=C.CDLL(sys.argv[1]);P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_bind_identity',[P,S],C.c_int),('dc_knowledge_call',[P,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_messages',[P,S],P),('dc_run',[P,S,S,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
lib.json_tokener_parse.argtypes=[S];lib.json_tokener_parse.restype=P
lib.json_object_put.argtypes=[P];lib.json_object_put.restype=C.c_int
lib.dc_knowledge_snapshot_valid.argtypes=[P,P];lib.dc_knowledge_snapshot_valid.restype=C.c_int
lib.json_object_get.argtypes=[P];lib.json_object_get.restype=P

Project = C.CFUNCTYPE(C.c_int,P,P,P,P,P,P,C.POINTER(P),P,C.c_size_t)
class Projector(C.Structure):
 _fields_=[('user',P),('project',Project)]

class Authority(C.Structure):
 _fields_=[('store',P),('chat',S),('snapshot',P),('revoked',C.c_int)]

class Projection(C.Structure):
 _fields_=[('service',Projector),('next',C.POINTER(Projector)),
           ('authority',C.POINTER(Authority)),('limits',P),('hooks',P)]

lib.dc_knowledge_projector.argtypes=[C.POINTER(Projection),C.POINTER(Authority),C.POINTER(Projector),P,P]
lib.dc_knowledge_projector.restype=C.POINTER(Projector)

def assert_projection_authority(db,material,revoke):
 reference=next(ref for ref in material['references'] if ref['kind']=='memory')
 snapshot=lib.json_tokener_parse(json.dumps(dict(owner=material['currentPrincipal'],
                                               references=[reference])).encode())
 history=lib.json_tokener_parse(b'[{"role":"user","content":"Owned projection check"}]')
 assert snapshot and history
 calls=[]
 revoke_in_delegate=False

 @Project
 def local_delegate(_user,_model,_options,view,_tools,_events,out,_error,_cap):
  calls.append(True)
  out[0]=lib.json_object_get(view)
  if revoke_in_delegate:revoke()
  return 0

 initial_requests=len(requests)
 inner=Projector(None,local_delegate)
 authority=Authority(db,b'chat',snapshot,0)
 storage=Projection()
 projector=lib.dc_knowledge_projector(C.byref(storage),C.byref(authority),C.byref(inner),None,None).contents
 out=P()
 error=C.create_string_buffer(256)
 try:
  def project():
   return projector.project(projector.user,None,None,history,None,None,C.byref(out),error,len(error))
  assert project()==0 and out.value and len(calls)==1 and not authority.revoked
  lib.json_object_put(out)
  out=P()
  revoke_in_delegate=True
  assert project()==1 and not out.value and len(calls)==2 and authority.revoked
  assert error.value and project()==1 and not out.value and len(calls)==2
  assert len(requests)==initial_requests
 finally:
  lib.json_object_put(out)
  lib.json_object_put(history)
  lib.json_object_put(snapshot)
 print('PASS trusted in-memory projection discards revoked material before returning output; repeat skips delegate and no model request is made.')

def val(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
requests=[]
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*a):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(q);body=json.dumps({'choices':[{'index':0,'message':{'role':'assistant','content':'fixture answer'},'finish_reason':'stop'}]}).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
server=http.server.HTTPServer(('127.0.0.1',0),Model);threading.Thread(target=server.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix='dunlin-rag-chat-') as tmp:
 root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();db=lib.dc_open(str(state).encode());assert db;assert lib.dc_bind_identity(db,b'alice');assert lib.dc_add_chat(db,b'chat',b'Chat',str(work).encode())
 def op(operation,**kw):
  r=val(lib.dc_knowledge_call(db,json.dumps(dict(op=operation,**kw)).encode()));assert r['ok'],r;return r.get('data')
 m=op('memory.create',id='m1',text='NEVER auto-upgrade Node.',subject='alice',kind='preference',scope='global',scopeID='');m=op('memory.update',id=m['id'],revision=m['revision'],status='confirmed');op('knowledge.add',id='doc1',name='SQLite Manual',text='SQLite graph relations use indexed edges and atomic transactions.',scope='global',scopeID='')
 cfg={'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':'A','protocol':'chat','stream':False,'max_tokens':128,'desktop_tools':'noTools','desktop_knowledge':{'memory':True,'rag':True}}
 r=val(lib.dc_run(db,b'chat',json.dumps(cfg).encode(),b'Explain SQLite',None));assert r['status']=='completed',r;serialized=json.dumps(requests[-1]);assert 'NEVER auto-upgrade Node.' in serialized and 'indexed edges' in serialized and 'subject' in serialized
 injected=next(m['content'] for m in requests[-1]['messages']
               if m['role']=='user' and m['content'].startswith('Explain SQLite'))
 material=json.loads(injected.split('\n')[-1])
 reference=next(ref for ref in material['references'] if ref['kind']=='chunk')
 assert reference['sourceLocation']==dict(document='doc1',documentRevision=1,startByte=0,
         endByte=len(reference['text'].encode())),reference
 def snapshot_valid(item):
  snapshot=lib.json_tokener_parse(json.dumps(dict(owner=material['currentPrincipal'],
                                                references=[item])).encode())
  assert snapshot
  try:return bool(lib.dc_knowledge_snapshot_valid(db,snapshot))
  finally:lib.json_object_put(snapshot)
 assert snapshot_valid(reference)
 legacy={key:value for key,value in reference.items() if key!='sourceLocation'}
 assert snapshot_valid(legacy)
 stale=dict(reference,sourceLocation=dict(reference['sourceLocation'],documentRevision=2))
 assert not snapshot_valid(stale)
 messages=val(lib.dc_messages(db,b'chat'));assert messages[0]['content']=='Explain SQLite' and len(messages)==2;assert messages[0]['sequence']==0 and len(messages[0]['sourceHash'])==64
 assert_projection_authority(db,material,lambda:op('memory.remove',id='m1',revision=m['revision']))
 cfg['model']='B';r=val(lib.dc_run(db,b'chat',json.dumps(cfg).encode(),b'Continue without recalled memory',None));assert r['status']=='completed',r;assert 'NEVER auto-upgrade Node.' not in json.dumps(requests[-1]);assert any(m.get('content')=='Explain SQLite' for m in requests[-1]['messages'])
 source=messages[0]
 derived=op('memory.create',id='derived',text='Fixture source preference',subject='alice',kind='preference',scope='global',scopeID='',sourceChat='chat',sourceSequence=0,sourceHash=source['sourceHash'])
 op('memory.update',id='derived',revision=derived['revision'],status='confirmed')
 assert op('memory.source.policy',chat='chat')['enabled']
 op('memory.source.policy',chat='chat',enabled=False)
 assert not op('memory.source.policy',chat='chat')['enabled']
 r=val(lib.dc_run(db,b'chat',json.dumps(cfg).encode(),b'Check paused source',None));assert r['status']=='completed' and 'Fixture source preference' not in json.dumps(requests[-1]),r
 denied=val(lib.dc_knowledge_call(db,json.dumps(dict(op='memory.create',id='denied',text='should fail',subject='alice',kind='fact',scope='global',scopeID='',sourceChat='chat',sourceSequence=0,sourceHash=source['sourceHash'])).encode()));assert denied['error']=='memory_source_paused'
 op('memory.source.policy',chat='chat',enabled=True)
 r=val(lib.dc_run(db,b'chat',json.dumps(cfg).encode(),b'Resume source',None));assert r['status']=='completed' and 'Fixture source preference' in json.dumps(requests[-1]),r
 assert lib.dc_add_chat(db,b'checkpoint',b'Checkpoint',str(work).encode())
 seed=dict(cfg,desktop_knowledge=dict(memory=False,rag=False))
 for i in range(4):
  text=(f'Owned context {i}. '+('Earlier fixture text. '*100)).encode()
  r=val(lib.dc_run(db,b'checkpoint',json.dumps(seed).encode(),text,None))
  assert r['status']=='completed',r
 context=dict(modelLimit=4096,deploymentLimit=0,selectedLimit=4096,outputLimit=512,
              requestedOutput=128,reserve=128,strategy='semantic',automatic=True,
              threshold=.25,retainTurns=2,summaryOutput=128)
 active=dict(cfg,desktop_context=context,desktop_knowledge=dict(memory=True,rag=False))
 start=len(requests)
 r=val(lib.dc_run(db,b'checkpoint',json.dumps(active).encode(),b'Continue the owned fixture.',None))
 assert r['status']=='completed' and len(requests)==start+2,r
 assert 'Fixture source preference' in json.dumps(requests[-1])
 with sqlite3.connect(str(state/'conversations.sqlite')) as sql:
  saved=sql.execute("SELECT source_hash FROM compaction_records WHERE chat='checkpoint' AND status='committed'").fetchall()
  sources=sql.execute("SELECT DISTINCT source_hash FROM compact_sources WHERE chat='checkpoint'").fetchall()
  assert len(saved)==1 and saved==sources,(saved,sources)
 print('PASS valid selected knowledge preserves the semantic checkpoint and its source transaction.')
 with sqlite3.connect(str(state/'conversations.sqlite')) as sql:
  sql.execute("DELETE FROM graph_edges WHERE target='doc1' AND type='partOf'")
 assert not snapshot_valid(reference) and not snapshot_valid(legacy)
 r=val(lib.dc_run(db,b'chat',json.dumps(cfg).encode(),b'Explain SQLite with missing graph link',None))
 assert r['status']=='completed' and 'indexed edges' not in json.dumps(requests[-1]),r
 print('PASS model provenance points to exact document bytes; an orphaned chunk is omitted from the actual request.')
 print('PASS source-specific pause prevents new candidates and suppresses confirmed recall; resume restores the existing source.')
 lib.dc_close(db)
 print('PASS confirmed memory and local RAG reach actual request view with provenance; canonical user text/IDs unchanged; removal stops later recall across model switch')
server.shutdown();server.server_close()
