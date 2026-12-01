#!/usr/bin/env python3
"""Real C inbound protocol, local transport, journal and stdio bridge; owned state only."""
import ctypes as C,json,pathlib,sys,tempfile,socket,subprocess,os,time,stat
P=C.c_void_p;S=C.c_char_p
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
for name,args,ret in [('dc_mcp_local_open',[S],P),('dc_mcp_local_close',[P],None),('dc_mcp_local_descriptor',[P],S),('dc_mcp_local_catalog',[P,S,C.c_int],C.c_int),('dc_mcp_local_take',[P],P),('dc_mcp_local_bind',[P,S,S,S,S],C.c_int),('dc_mcp_local_progress',[P,S,S],C.c_int),('dc_mcp_local_cancelled',[P,S],C.c_int),('dc_mcp_local_finish',[P,S,S,S,C.c_size_t,C.c_int],C.c_int)]:f=getattr(lib,name);f.argtypes=args;f.restype=ret
free=C.CDLL(None).free;free.argtypes=[P]
def take(handle):
 raw=lib.dc_mcp_local_take(handle)
 if not raw:return None
 try:return json.loads(C.string_at(raw))
 finally:free(raw)
catalog={'models':[{'id':'owned-model','name':'Owned model','credential':'DO_NOT_EXPORT_FIXTURE'}],'projects':[{'id':'owned-project','name':'Owned project','available':True,'url':'DO_NOT_EXPORT_FIXTURE'}]}
def publish(h):assert lib.dc_mcp_local_catalog(h,json.dumps(catalog).encode(),1)
def finish(h,id,state,text=''):
 raw=text.encode();assert lib.dc_mcp_local_finish(h,id.encode(),state.encode(),raw,len(raw),0)
class Client:
 def __init__(self,descriptor):
  self.descriptor=pathlib.Path(descriptor);record=json.loads(self.descriptor.read_text());self.socket=socket.socket(socket.AF_UNIX);self.socket.settimeout(3);self.socket.connect(record['socket']);self.stream=self.socket.makefile('rwb');self.id=0
 def request(self,method,params=None):
  self.id+=1;q={'jsonrpc':'2.0','id':self.id,'method':method}
  if params is not None:q['params']=params
  self.stream.write(json.dumps(q).encode()+b'\n');self.stream.flush();return json.loads(self.stream.readline())
 def initialize(self):
  response=self.request('initialize',{'protocolVersion':'2025-11-25','capabilities':{},'clientInfo':{'name':'owned-fixture','version':'1'}});assert response['result']['protocolVersion']=='2025-11-25'
  self.stream.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n');self.stream.flush()
 def call(self,name,args=None,error=False):
  p={'name':name}
  if args is not None:p['arguments']=args
  response=self.request('tools/call',p);assert 'result' in response,response;r=response['result'];assert r.get('isError',False)==error,r;return json.loads(r['content'][0]['text'])
 def close(self):self.stream.close();self.socket.close()
with tempfile.TemporaryDirectory(prefix='dunlin-inbound-mcp-') as tmp:
 root=pathlib.Path(tmp);h=lib.dc_mcp_local_open(os.fsencode(root));assert h;assert not lib.dc_mcp_local_open(os.fsencode(root)),'second service owner must fail';publish(h)
 descriptor=lib.dc_mcp_local_descriptor(h).decode();assert stat.S_IMODE(pathlib.Path(descriptor).stat().st_mode)==0o600
 client=Client(descriptor);assert client.request('tools/list')['error']['code']==-32002
 client.initialize();assert len(client.request('tools/list')['result']['tools'])==6
 assert client.call('dunlin_status')['retained_tasks']==0
 for extension in [{},None]:assert client.request('tools/call',{'name':'dunlin_status','arguments':{},'task':extension})['error']['code']==-32602
 assert client.request('tools/call',{'name':'dunlin_start_task','arguments':{'request_id':'bad-length','prompt':'x'*16385}})['result']['isError']
 for args in [{'task_id':'missing','offset':True},{'task_id':'missing','limit':65537}]:assert client.request('tools/call',{'name':'dunlin_task_status','arguments':args})['result']['isError']
 oversized=Client(descriptor)
 try:
  try:oversized.socket.sendall(b'x'*1048577)
  except (BrokenPipeError,ConnectionResetError):pass
  try:assert not oversized.socket.recv(1)
  except ConnectionResetError:pass
 finally:oversized.close()
 assert 'DO_NOT_EXPORT_FIXTURE' not in json.dumps(client.call('dunlin_catalog'))
 assert client.call('dunlin_start_task',{'request_id':'bad','prompt':'owned','api_key':'forbidden'},error=True)['error']=='arguments_do_not_match_advertised_schema'
 assert client.call('dunlin_start_task',{'request_id':'bad2','prompt':'owned','tools':'ask'},error=True)['error']=='registered_project_required_for_tools'
 assert client.call('dunlin_start_task',{'request_id':'bad3','prompt':'owned','tools':None},error=True)['error']=='arguments_do_not_match_advertised_schema'
 first={'request_id':'owned-1','prompt':'Owned fixture task','model_id':'owned-model','project_id':'owned-project','tools':'ask'}
 task=client.call('dunlin_start_task',first)['id'];assert take(h)['id']==task;assert take(h) is None
 assert lib.dc_mcp_local_bind(h,task.encode(),b'owned-chat',b'owned-model',b'owned-project')
 assert lib.dc_mcp_local_progress(h,task.encode(),b'waiting_approval')
 assert client.call('dunlin_task_status',{'task_id':task})['state']=='waiting_approval'
 assert client.call('dunlin_task_status',{'task_id':task,'approve':True},error=True)['error']=='arguments_do_not_match_advertised_schema'
 assert client.call('dunlin_continue_task',{'task_id':task,'request_id':'invalid-continue'},error=True)['error']=='native_review_required_or_not_budget_paused'
 client.call('dunlin_cancel_task',{'task_id':task});assert lib.dc_mcp_local_cancelled(h,task.encode());finish(h,task,'cancelled')
 assert client.call('dunlin_start_task',first)['id']==task and take(h) is None
 assert client.call('dunlin_start_task',dict(first,prompt='Different'),error=True)['error']=='request_id_conflict'
 print('PASS actual C protocol lifecycle, strict schema/no external approval, catalog projection, intent dedup, native cancellation and no replay',flush=True)
 second=client.call('dunlin_start_task',{'request_id':'owned-2','prompt':'Owned second task'})['id'];assert take(h)['id']==second
 finish(h,second,'waiting_budget');resume={'task_id':second,'request_id':'continue-2'}
 client.call('dunlin_continue_task',resume);assert take(h)['operation']=='continue';client.call('dunlin_continue_task',resume);assert take(h) is None
 text='中文 💬\n'*20000;finish(h,second,'completed',text)
 stored='';offset=0
 while True:
  part=client.call('dunlin_task_status',{'task_id':second,'offset':offset,'limit':65536});stored+=part['text'];offset=part['next_offset']
  if not part['has_more']:break
 assert stored==text and not part['result_truncated']
 third={'request_id':'owned-3','prompt':'Must not be dispatched on restart'};id3=client.call('dunlin_start_task',third)['id'];client.close();lib.dc_mcp_local_close(h)
 assert not pathlib.Path(descriptor).exists()
 h=lib.dc_mcp_local_open(os.fsencode(root));assert h;publish(h);descriptor=lib.dc_mcp_local_descriptor(h).decode();client=Client(descriptor);client.initialize()
 assert client.call('dunlin_start_task',third)['state']=='interrupted';assert take(h) is None
 assert client.call('dunlin_continue_task',{'task_id':id3,'request_id':'no-replay'},error=True)['error']=='native_review_required_or_not_budget_paused'
 print('PASS actual durable restart, interrupted intent retained/no dispatch, explicit budget continuation dedup and paged UTF-8 result',flush=True)
 frames=[{'jsonrpc':'2.0','id':1,'method':'initialize','params':{'protocolVersion':'2025-06-18','capabilities':{},'clientInfo':{'name':'owned-stdio','version':'1'}}},{'jsonrpc':'2.0','method':'notifications/initialized'},{'jsonrpc':'2.0','id':2,'method':'tools/list'},{'jsonrpc':'2.0','id':3,'method':'tools/call','params':{'name':'dunlin_status','arguments':{}}}]
 result=subprocess.run([sys.argv[2],'--descriptor',descriptor],input=''.join(json.dumps(x)+'\n' for x in frames),stdout=subprocess.PIPE,stderr=subprocess.PIPE,universal_newlines=True,timeout=10)
 assert result.returncode==0,(result.returncode,result.stderr);messages=[json.loads(x) for x in result.stdout.splitlines()];assert [x['id'] for x in messages]==[1,2,3],messages
 pathlib.Path(descriptor).chmod(0o644);refused=subprocess.run([sys.argv[2],'--descriptor',descriptor],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=3);assert refused.returncode==3 and not refused.stdout;pathlib.Path(descriptor).chmod(0o600)
 paused={'request_id':'owned-paused-restart','prompt':'Keep explicit budget pause'};id4=client.call('dunlin_start_task',paused)['id'];assert take(h)['id']==id4;finish(h,id4,'waiting_budget')
 client.close();lib.dc_mcp_local_close(h)
 h=lib.dc_mcp_local_open(os.fsencode(root));assert h;publish(h);client=Client(lib.dc_mcp_local_descriptor(h).decode());client.initialize();assert client.call('dunlin_start_task',paused)['state']=='waiting_budget';assert take(h) is None
 client.call('dunlin_continue_task',{'task_id':id4,'request_id':'owned-paused-resume'});assert take(h)['operation']=='continue';finish(h,id4,'completed');client.close();lib.dc_mcp_local_close(h)
 print('PASS actual stdio bridge, protocol-only stdout/EOF flushing, private descriptor gate and owner cleanup',flush=True)

 h=lib.dc_mcp_local_open(os.fsencode(root))
 assert h
 publish(h)
 client=Client(lib.dc_mcp_local_descriptor(h).decode())
 client.initialize()
 status=client.call('dunlin_status')
 assert status['task_limit']==128 and status['retained_tasks']==4, status
 for index in range(status['retained_tasks'],status['task_limit']):
  request={'request_id':f'capacity-{index}','prompt':'Cancel before dispatch'}
  pending=client.call('dunlin_start_task',request)
  assert pending['state']=='queued', pending
  cancelled=client.call('dunlin_cancel_task',{'task_id':pending['id']})
  assert cancelled['state']=='cancelled' and not cancelled['effects_may_have_occurred'], cancelled
 overflow={'request_id':'capacity-overflow','prompt':'Must never dispatch at capacity'}
 for reopened in (False,True):
  if reopened:
   client.close()
   lib.dc_mcp_local_close(h)
   h=lib.dc_mcp_local_open(os.fsencode(root))
   assert h
   publish(h)
   client=Client(lib.dc_mcp_local_descriptor(h).decode())
   client.initialize()
  assert client.call('dunlin_status')['retained_tasks']==status['task_limit']
  assert client.call('dunlin_start_task',overflow,error=True)['error']=='native_task_retention_limit'
  assert client.call('dunlin_start_task',first)['id']==task
  assert client.call('dunlin_task_status',{'task_id':task})['state']=='cancelled'
  assert client.call('dunlin_start_task',dict(first,prompt='Different'),error=True)['error']=='request_id_conflict'
  assert take(h) is None
 client.close()
 lib.dc_mcp_local_close(h)
 print('PASS full retention refuses new IDs and preserves original outcomes and dedup after cold reopen',flush=True)
