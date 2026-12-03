#!/usr/bin/env python3
"""Actual native Agent/file tools against an owned multi-call model peer."""
import ctypes as C,json,pathlib,tempfile,sys,hashlib,threading,http.server
lib=C.CDLL(sys.argv[1]);P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_run',[P,S,S,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
Event=C.CFUNCTYPE(None,P,S,S);Approve=C.CFUNCTYPE(C.c_int,P,S,S);Cancel=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',Event),('approve',Approve),('cancelled',Cancel)]
approvals=[];requests=[];failures=[];observed={};calls={}
@Event
def event(*_):pass
@Approve
def approve(_,name,args):approvals.append(name.decode());return 0
@Cancel
def cancel(_):return 0
hooks=Hooks(None,event,approve,cancel)
def decode(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def tool(id,name,args):
 calls[id]=(name,args);return dict(id=id,type='function',function=dict(name=name,arguments=json.dumps(args)))
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(q);pending=[]
   for m in q['messages']:
    if m['role']!='tool':continue
    id=m['tool_call_id'];name,args=calls[id];value=json.loads(m['content']);observed[id]=value
   if not observed:
    pending=[tool('missing','read_file',dict(path='missing-optional.md')),tool('agents-first','read_file',dict(path='AGENTS.md')),tool('docs-list','list_files',dict(path='docs')),tool('readme-first','read_file',dict(path='docs/README.md'))]
   elif 'bad-parent' not in observed:
    page=observed['agents-first']
    assert page['truncated']
    pending=[tool('bad-parent','read_file',dict(path='"nested/AGENTS.md"',offset=page['nextOffset']))]
   else:
    assert observed['bad-parent']['error']=='parent_unavailable'
    assert any(x['path']=='docs/owned.md' for x in observed['docs-list'])
    for id,value in list(observed.items()):
     if calls[id][0]=='read_file' and value.get('truncated'):
      canonical=value['path']
      cursor=value['nextOffset']
      next_id=canonical+'-'+str(cursor)
      if next_id not in observed:
       if canonical=='AGENTS.md':
        spelling='"\\"'+canonical+'\\""'
        args=dict(path=spelling,offset=cursor)
       else:
        path_literal=json.dumps(canonical).replace('/',r'\/')
        first=json.dumps(path_literal)+'\n&lt;/parameter&gt;\n<parameter=max_bytes>\n1048576'
        nested=json.dumps(first).replace(r'&lt;/parameter&gt;\n<parameter=max_bytes>\n',
                                        '&lt;/parameter&gt;\n<parameter=max_bytes>\n')
        args=dict(path=nested+'\n&lt;/parameter&gt;\n<parameter=offset>\n'+str(cursor))
       pending.append(tool(next_id,'read_file',args))
   if pending:message=dict(role='assistant',content=None,tool_calls=pending);finish='tool_calls'
   else:message=dict(role='assistant',content='Owned complete file pages observed.');finish='stop'
   body=json.dumps(dict(choices=[dict(index=0,message=message,finish_reason=finish)])).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
  except BaseException as e:
   failures.append(repr(e));self.send_response(500);self.end_headers()
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix='dunlin-agent-file-pages-') as tmp:
 root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();(work/'docs').mkdir();(work/'docs/owned.md').write_text('Owned nested source')
 sources={'AGENTS.md':'A'*16559,'docs/README.md':'R'*17395}
 for name,text in sources.items():(work/name).write_text(text)
 store=lib.dc_open(str(state).encode());assert store
 try:
  assert lib.dc_add_chat(store,b'owned',b'Owned paged files',str(work).encode())
  cfg=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='owned',protocol='chat',stream=False,desktop_tools='readOnly',max_output_bytes=16384)
  result=decode(lib.dc_run(store,b'owned',json.dumps(cfg).encode(),b'Read both project files completely and list docs. No changes or commands.',C.byref(hooks)))
  assert not failures,failures;assert result['status']=='completed',result;assert result['text']=='Owned complete file pages observed.';assert not approvals,approvals;assert observed['missing']['error']=='file_not_found'
  for name,text in sources.items():
   pages=sorted([v for id,v in observed.items() if calls[id][0]=='read_file' and v.get('path')==name],key=lambda x:x['offset'])
   assert len(pages)>=2;assert ''.join(v['text'] for v in pages)==text;assert all(v['sha256']==hashlib.sha256(text.encode()).hexdigest() for v in pages);assert (work/name).read_text()==text
  records=decode(lib.dc_workspace_request(store,b'{"op":"tools.list","chat":"owned"}'))['data']['items'];assert len(records)==7,records
  assert all(v['stage']=='committed' and v['outcome']==('failed' if any(x in v['arguments'] for x in ('missing-optional.md','nested/AGENTS.md')) else 'completed') for v in records),[(v['name'],v['stage'],v.get('outcome')) for v in records]
  evidence=dict(status=result['status'],requests=len(requests),tool_results=len(observed),approvals=len(approvals),files={n:dict(bytes=len(t.encode()),sha256=hashlib.sha256(t.encode()).hexdigest()) for n,t in sources.items()},records=[dict(name=v['name'],stage=v['stage'],outcome=v.get('outcome')) for v in records])
  if len(sys.argv)>2:pathlib.Path(sys.argv[2]).write_text(json.dumps(evidence,indent=2)+'\n')
 finally:lib.dc_close(store)
server.shutdown();server.server_close()
print('PASS actual Agent core recoverable missing-read plus multi-call read/list/read batch, complete17KiB files via bounded continuation, truthful failed/completed tool records and zero read-only approvals; owned HTTP model only')
