"""Actual private Unix command transport, queue and terminal review binding."""
import ctypes as C,hashlib,json,os,pathlib,socket,sys,tempfile,stat,time
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
class Options(C.Structure):_fields_=[('journal',S),('namespace',S),('mcp',C.c_int),('command',C.c_int)]
for name,args,result in [('dc_native_service_open_with_options',[S,C.POINTER(Options)],P),('dc_native_service_close',[P],None),('dc_native_service_catalog',[P,S,C.c_int],C.c_int),('dc_native_service_take',[P],P),('dc_native_service_bind',[P,S,S,S,S],C.c_int),('dc_native_service_finish',[P,S,S,S,C.c_size_t,C.c_int],C.c_int),('dc_free',[P],None)]:f=getattr(lib,name);f.argtypes=args;f.restype=result
lib.dc_native_service_review_begin.argtypes=[P,S,S,S,C.c_uint]
lib.dc_native_service_review_begin.restype=C.c_int
lib.dc_native_service_review_poll.argtypes=[P,S,C.c_int]
lib.dc_native_service_review_poll.restype=C.c_int
enc=lambda j:json.dumps(j).encode()
def take(p):
 if not p:return None
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
with tempfile.TemporaryDirectory(prefix='alternate-native-host-') as tmp:
 root=pathlib.Path(tmp);options=Options(b'Alternate Queue',b'alternate-host',0,1);host=lib.dc_native_service_open_with_options(os.fsencode(root),C.byref(options));assert host
 try:
  assert not (root/'mcp-server.json').exists(),'command mode implicitly enabled MCP'
  descriptor=root/'command-server.json';record=json.loads(descriptor.read_text());assert record['protocol']=='dunlin.command.local.v1';assert stat.S_IMODE(descriptor.stat().st_mode)==0o600
  assert '/alternate-host-' in record['socket'] and (root/'Alternate Queue').is_dir()
  catalog=dict(providers=[dict(id='provider',routeID='local-code',name='Public provider',endpoint='DO_NOT_EXPORT')],models=[dict(id='profile',name='Public model',providerID='provider',model='model-api-id',credentialID='DO_NOT_EXPORT')],projects=[])
  assert lib.dc_native_service_catalog(host,enc(catalog),1)
  peer=socket.socket(socket.AF_UNIX);peer.settimeout(3);peer.connect(record['socket']);stream=peer.makefile('rwb');sequence=0
  def rpc(method,args,connection=stream):
   global sequence
   sequence+=1;connection.write(enc(dict(jsonrpc='2.0',id=sequence,method=method,params=args))+b'\n');connection.flush();return json.loads(connection.readline())
  result=rpc('initialize',{});assert 'error' in result and not lib.dc_native_service_take(host)
  result=rpc('dunlin/command/catalog',{});assert result['result']['ok'];assert 'DO_NOT_EXPORT' not in json.dumps(result)
  result=rpc('dunlin/command/start',dict(provider='local-code',model='model-api-id',prompt='Owned request',request_id='owned',credential='forbidden'));assert 'error' in result and not lib.dc_native_service_take(host)
  result=rpc('dunlin/command/start',dict(provider='unknown',model='model-api-id',prompt='Owned request',request_id='owned'));assert 'error' in result and not lib.dc_native_service_take(host)
  args=dict(provider='local-code',model='model-api-id',prompt='Owned request',request_id='owned')
  result=rpc('dunlin/command/start',args);assert result['result']['ok'],result;task=result['result']['data']['id']
  assert rpc('dunlin/command/start',args)['result']['data']['id']==task
  work=take(lib.dc_native_service_take(host));assert work['origin']=='command' and work['tools']=='ask' and work['model_id']=='profile' and work['prompt']=='Owned request';assert not lib.dc_native_service_take(host)
  assert lib.dc_native_service_bind(host,task.encode(),b'owned-chat',b'profile',b'')
  assert lib.dc_native_service_finish(host,task.encode(),b'completed',b'Owned final',11,1)
  result=rpc('dunlin/command/status',dict(task_id=task));assert result['result']['data']['text']=='Owned final'
  second=socket.socket(socket.AF_UNIX);second.settimeout(3);second.connect(record['socket'])
  other=second.makefile('rwb')
  exact=b'{"path":"owned.txt","text":"owned fixture"}'
  def review_task(request_id,timeout=10000):
   payload=dict(args,request_id=request_id,approval='terminal')
   accepted=rpc('dunlin/command/start',payload)['result'];assert accepted['ok'],accepted
   task=accepted['data']['id'];assert not rpc('dunlin/command/start',dict(args,request_id=request_id))['result']['ok']
   work=take(lib.dc_native_service_take(host));assert work['approval']=='terminal'
   assert lib.dc_native_service_review_begin(host,task.encode(),b'write_file',exact,timeout)
   return task
  def review_get(task,connection=stream):return rpc('dunlin/command/review.get',dict(task_id=task),connection)['result']
  def review_decide(task,item,connection=stream,**extra):
   return rpc('dunlin/command/review.decide',dict(dict(task_id=task,review_id=item['review_id'],digest=item['digest'],allow=True),**extra),connection)['result']
  def finish(task):assert lib.dc_native_service_finish(host,task.encode(),b'completed',b'',0,0)
  assert not review_get(task)['ok']
  task=review_task('manual-tool')
  assert lib.dc_native_service_review_poll(host,task.encode(),0)==-1
  item=review_get(task)['data']
  assert item['arguments']==exact.decode() and item['digest']==hashlib.sha256(exact).hexdigest()
  assert not review_get(task,other)['ok']
  assert not review_decide(task,item,other)['ok']
  assert not review_decide(task,item,digest='0'*64)['ok']
  assert review_decide(task,item)['ok']
  assert not review_decide(task,item)['ok']
  assert lib.dc_native_service_review_poll(host,task.encode(),0)==1
  assert lib.dc_native_service_review_poll(host,task.encode(),0)==0
  assert lib.dc_native_service_review_begin(host,task.encode(),b'write_file',b'{"path":"next.txt"}',10000)
  next_item=review_get(task)['data'];assert next_item['review_id']!=item['review_id']
  assert not review_decide(task,item)['ok']
  assert review_decide(task,next_item,allow=False)['ok'] and lib.dc_native_service_review_poll(host,task.encode(),0)==0
  disk=json.loads((root/'Alternate Queue'/(task+'.json')).read_text())
  assert disk['terminal_review']['state']=='denied' and 'exact' not in disk['terminal_review'] and 'arguments' not in disk['terminal_review']
  finish(task)
  task=review_task('disconnected')
  assert review_get(task,other)['data']['review_id']
  other.close();second.close()
  wait=time.monotonic()+2
  while lib.dc_native_service_review_poll(host,task.encode(),0)==-1 and time.monotonic()<wait:time.sleep(.01)
  assert json.loads((root/'Alternate Queue'/(task+'.json')).read_text())['terminal_review']['state']=='disconnected'
  finish(task)
  task=review_task('expired',100)
  item=review_get(task)['data'];assert item['review_id']
  time.sleep(.12)
  assert not review_decide(task,item)['ok'] and lib.dc_native_service_review_poll(host,task.encode(),0)==0
  assert json.loads((root/'Alternate Queue'/(task+'.json')).read_text())['terminal_review']['state']=='expired'
  finish(task)
  task=review_task('cancelled-review')
  item=review_get(task)['data']
  assert rpc('dunlin/command/cancel',dict(task_id=task))['result']['ok']
  assert not review_decide(task,item)['ok'] and lib.dc_native_service_review_poll(host,task.encode(),0)==0
  assert json.loads((root/'Alternate Queue'/(task+'.json')).read_text())['terminal_review']['state']=='cancelled'
  finish(task)
  stream.close();peer.close()
 finally:lib.dc_native_service_close(host)
 assert not descriptor.exists()
 host=lib.dc_native_service_open_with_options(os.fsencode(root),C.byref(options));assert host and not lib.dc_native_service_take(host);lib.dc_native_service_close(host)
 print('PASS alternate host injected journal/runtime namespace; command-only private IPC without MCP exposure; public selector whitelist; rejected secret parameters; exact shared lookup; durable idempotence/bind/result/reopen without replay')
 print('PASS same-socket exact terminal approval, competing responder refused, successive call IDs, durable denial, disconnect, expiry and cancellation')
