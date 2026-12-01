#!/usr/bin/env python3
"""Actual packaged native GUI -> C loop -> owned HTTP fixture. No user state/key."""
import ctypes as C,json,pathlib,sys,tempfile,subprocess,socket,time,threading,http.server,os,plistlib,signal
library=str(pathlib.Path(sys.argv[1]).resolve());app=pathlib.Path(sys.argv[2]).resolve();report=pathlib.Path(sys.argv[3]).resolve();report.mkdir(parents=True,exist_ok=True)
l=C.CDLL(library)
for name,args,ret in [('dc_identity_open',[C.c_char_p],C.c_void_p),('dc_identity_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_identity_close',[C.c_void_p],None),('dc_open',[C.c_char_p],C.c_void_p),('dc_workspace_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_close',[C.c_void_p],None),('dc_free',[C.c_void_p],None)]:f=getattr(l,name);f.argtypes=args;f.restype=ret
def decode(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:l.dc_free(raw)
requests=[]
cancel_approval='--cancel-approval' in sys.argv
deny_approval='--deny-approval' in sys.argv
hold_approval='--hold-approval' in sys.argv
external_approval='--external-approval' in sys.argv
finder_entry='--finder-entry' in sys.argv
mcp_calls=[]
class Handler(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  data=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
  if self.path=='/mcp':
   method=data.get('method')
   if 'id' not in data:self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
   if method=='initialize':result=dict(protocolVersion='2025-11-25',capabilities={'tools':{}},serverInfo=dict(name='owned',version='1'))
   elif method=='tools/list':result=dict(tools=[dict(name='binary_session',description='Owned non-executing approval fixture',inputSchema=dict(type='object',properties={},additionalProperties=False))])
   elif method=='tools/call':mcp_calls.append(data);result=dict(content=[dict(type='text',text='UNEXPECTED OWNED CALL')])
   else:result={}
   raw=json.dumps(dict(jsonrpc='2.0',id=data['id'],result=result)).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw);return
  requests.append(data)
  if not (cancel_approval or deny_approval):assert 'tools' not in data or not data['tools'],'default remote task must have no tools'
  message='Owned native MCP response 中文'
  if (cancel_approval or deny_approval) and len(requests)==1:
   tool='mcp__owned__binary_session' if external_approval else 'write_file'
   assert any(t['function']['name']==tool for t in data.get('tools',[])),data
   arguments='{}' if external_approval else json.dumps(dict(path='must-not-exist.txt',text='denied owned fixture'))
   value=dict(choices=[dict(index=0,message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-deny-call',type='function',function=dict(name=tool,arguments=arguments))]),finish_reason='tool_calls')])
   if data.get('stream'):
    message=value['choices'][0]['message'];message['tool_calls'][0]['index']=0
    raw=('data: '+json.dumps(dict(choices=[dict(index=0,delta=message,finish_reason=None)]))+'\n\ndata: '+json.dumps(dict(choices=[dict(index=0,delta={},finish_reason='tool_calls')]))+'\n\ndata: [DONE]\n\n').encode();kind='text/event-stream'
   else:raw=json.dumps(value).encode();kind='application/json'
   self.send_response(200);self.send_header('Content-Type',kind);self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw);return
  self.send_response(200)
  if data.get('stream'):
   self.send_header('Content-Type','text/event-stream');self.end_headers()
   for chunk in [dict(choices=[dict(index=0,delta={'content':message},finish_reason=None)]),dict(choices=[dict(index=0,delta={},finish_reason='stop')])]:self.wfile.write(('data: '+json.dumps(chunk)+'\n\n').encode());self.wfile.flush()
   self.wfile.write(b'data: [DONE]\n\n');self.wfile.flush()
  else:
   self.send_header('Content-Type','application/json');self.end_headers();self.wfile.write(json.dumps({'choices':[{'message':{'role':'assistant','content':message},'finish_reason':'stop'}]}).encode())
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Handler);thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
with tempfile.TemporaryDirectory(prefix='dunlin-native-mcp-') as tmp:
 root=pathlib.Path(tmp);state=root/"data";state.mkdir(mode=0o700);catalog=l.dc_identity_open(os.fsencode(state));assert catalog
 identities=decode(l.dc_identity_request(catalog,b'{"op":"list"}'));assert identities['ok'];identity=pathlib.Path(next(x['directory'] for x in identities['data'] if x['selected']));l.dc_identity_close(catalog)
 h=l.dc_open(os.fsencode(identity));assert h
 model=dict(id='owned-native-model',name='Owned native fixture',endpoint='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',protocolName='chat',maxOutput=4096,authentication='none')
 result=decode(l.dc_workspace_request(h,json.dumps(dict(op='config.save',revision=0,models=[model],providers=[])).encode()));assert result['ok'],result
 work=root/'owned-project';work.mkdir(mode=0o700)
 if cancel_approval or deny_approval:
  result=decode(l.dc_workspace_request(h,json.dumps(dict(op='projects.create',id='owned-native-project',name='Owned approval fixture',path=str(work),instructions='',model=model['id'],policy='ask',context=[])).encode()));assert result['ok'],result
 if external_approval:
  result=decode(l.dc_workspace_request(h,b'{"op":"mcp.list"}'));assert result['ok'];revision=result['data']['revision']
  result=decode(l.dc_workspace_request(h,json.dumps(dict(op='mcp.save',revision=revision,servers=[dict(serverName='owned',transport='streamable-http',enabled=True,url='http://127.0.0.1:%d/mcp'%server.server_port,toolCallTimeoutMs=60000)])).encode()));assert result['ok'],result
 l.dc_close(h)
 (identity/'settings.json').write_text(json.dumps(dict(profileID=model['id'],defaultProfileID=model['id'],theme='system',showReasoning=True)));(identity/'settings.json').chmod(0o600)
 with (report/'native-process.log').open('w') as log:
  entry=plistlib.loads((app/'Contents/Info.plist').read_bytes())['CFBundleExecutable']
  command=(['open','-W','-n',str(app),'--args'] if finder_entry else [str(app/'Contents/MacOS'/entry)])+['--data-dir',str(state),'--mcp-server']
  fixture_env=dict(os.environ,HOME=str(root/'home'),XDG_CONFIG_HOME=str(root/'config'),XDG_CACHE_HOME=str(root/'cache'),XDG_DATA_HOME=str(root/'data-home'))
  pathlib.Path(fixture_env['HOME']).mkdir(mode=0o700)
  process=subprocess.Popen(command,stdout=log,stderr=log,env=fixture_env)
  stream=None;s=None
  try:
   deadline=time.time()+20
   while not (identity/'mcp-server.json').exists() and time.time()<deadline:
    assert process.poll() is None,'native GUI exited';time.sleep(.1)
   descriptor=json.loads((identity/'mcp-server.json').read_text());s=socket.socket(socket.AF_UNIX);s.settimeout(5);s.connect(descriptor['socket']);stream=s.makefile('rwb');number=0
   def send(method,params=None,notification=False):
    global number
    number+=1;q=dict(jsonrpc='2.0',method=method)
    if not notification:q['id']=number
    if params is not None:q['params']=params
    stream.write(json.dumps(q).encode()+b'\n');stream.flush()
    if not notification:return json.loads(stream.readline())
   send('initialize',dict(protocolVersion='2025-11-25',capabilities={},clientInfo=dict(name='owned-fixture',version='1')));send('notifications/initialized',notification=True)
   def call(name,arguments):
    v=send('tools/call',dict(name=name,arguments=arguments));assert 'result' in v,v;r=v['result'];assert not r.get('isError'),r;return json.loads(r['content'][0]['text'])
   deadline=time.time()+10
   while not call('dunlin_status',{})['native_owner_ready'] and time.time()<deadline:time.sleep(.15)
   assert call('dunlin_catalog',{})['models']==[dict(id=model['id'],name=model['name'])]
   args=dict(request_id='owned-native-1',prompt='Reply with the owned fixture response',model_id=model['id']);
   if cancel_approval or deny_approval:args.update(project_id='owned-native-project',tools='ask')
   task=call('dunlin_start_task',args)['id']
   deadline=time.time()+(180 if hold_approval or deny_approval else 30);states=[]
   while time.time()<deadline:
    job=call('dunlin_task_status',dict(task_id=task));states.append(job['state'])
    if job['state']=='waiting_approval':
     (report/'approval-ready.json').write_text(json.dumps(dict(task_id=task,pid=descriptor['pid'],limits='Owned fixture only, no user state/credentials'),indent=2)+'\n')
     if cancel_approval and (not hold_approval or (report/'cancel-now').exists()):call('dunlin_cancel_task',dict(task_id=task))
    if job['state'] in ['completed','failed','unknown','interrupted','cancelled']:break
    time.sleep(.1)
   import sqlite3
   with sqlite3.connect(identity/'conversations.sqlite') as db:
    receipts=db.execute('SELECT name,stage,outcome FROM tool_records WHERE chat=?',(job['chat_id'],)).fetchall()
   (report/'native-result.json').write_text(json.dumps(dict(job=job,states=states,model_requests=len(requests),external_calls=len(mcp_calls),tool_receipts=receipts,launch_command=command,entry=entry,owner_pid=descriptor['pid']),indent=2)+'\n')
   if cancel_approval:
    assert job['state']=='cancelled' and 'waiting_approval' in states,job
    assert not (work/'must-not-exist.txt').exists(),'denied write had an effect'
   elif deny_approval:
    # Native denial terminates this turn; it does not ask the model to continue.
    assert job['state']=='failed' and job['text']=='Native turn status: denied',job
   else:assert job['state']=='completed' and job['text']=='Owned native MCP response 中文',job
   if deny_approval:
    assert 'waiting_approval' in states and not (work/'must-not-exist.txt').exists(),'denied write had an effect'
    import sqlite3
    with sqlite3.connect(identity/'conversations.sqlite') as db:
     assert db.execute("SELECT count(*) FROM tool_records WHERE chat=? AND outcome='denied'",(job['chat_id'],)).fetchone()[0]==1
   expected_requests=1
   assert not mcp_calls,'denied/cancelled external MCP tool was executed'
   assert len(requests)==expected_requests and job['chat_id'] and job['bound_model_id']==model['id']
   assert call('dunlin_start_task',args)['id']==task;time.sleep(.3);assert len(requests)==expected_requests
   print(('PASS native GUI approval visible, external cancellation denies pending write/no effect; ' if cancel_approval else '')+'PASS packaged native GUI sole owner -> inbound MCP -> actual C model HTTP loop, no tools, public result and no duplicate model call',flush=True)
  finally:
   if stream:stream.close()
   if s:s.close()
   if finder_entry:
    try:os.kill(descriptor['pid'],signal.SIGTERM)
    except (NameError,ProcessLookupError):pass
   else:process.terminate()
   try:process.wait(timeout=5)
   except subprocess.TimeoutExpired:process.kill();process.wait(timeout=3)
   # Exactly this fixture's socket may remain after process termination.
   try:pathlib.Path(descriptor['socket']).unlink(missing_ok=True)
   except (NameError,FileNotFoundError):pass
server.shutdown();server.server_close()
