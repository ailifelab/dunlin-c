#!/usr/bin/env python3
"""C MCP lifecycle at the transport boundary. No Node or external server."""
import ctypes as C,json,pathlib,sys,time
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p;Z=C.c_size_t
Now=C.CFUNCTYPE(C.c_uint64,P);Cancel=C.CFUNCTYPE(C.c_int,P)
class Control(C.Structure):_fields_=[('user',P),('now',Now),('cancel',Cancel),('deadline',C.c_uint64)]
Send=C.CFUNCTYPE(C.c_int,P,S,Z,C.POINTER(Control));Recv=C.CFUNCTYPE(C.c_int,P,P,Z,C.POINTER(Z),C.POINTER(Control));Close=C.CFUNCTYPE(None,P)
class IO(C.Structure):_fields_=[('user',P),('send',Send),('receive',Recv),('close',Close)]
class Limits(C.Structure):_fields_=[('message',Z),('total',Z),('tools',Z),('pages',Z)]
for n,a,r in [('dc_mcp_open',[C.POINTER(IO),C.POINTER(Limits)],P),('dc_mcp_close',[P],None),('dc_mcp_initialize',[P,C.POINTER(Control)],C.c_int),('dc_mcp_tools',[P,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_call',[P,S,S,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_stale',[P],C.c_int),('dc_mcp_version',[P],S),('dc_mcp_last_cause',[P],C.c_int)]:
 f=getattr(lib,n);f.argtypes=a;f.restype=r
allocator=C.CDLL(None);allocator.free.argtypes=[P]
for name in ('dc_mcp_resources','dc_mcp_resource_templates','dc_mcp_read_resource'):
 function=getattr(lib,name)
 function.argtypes=[P]+([S] if name=='dc_mcp_read_resource' else [])+[C.POINTER(Control),C.POINTER(P)]
 function.restype=C.c_int
OK,INVALID,PROTOCOL,REMOTE,DISCONNECTED,TIMEOUT,CANCELLED,UNKNOWN,STALE,LIMIT=range(10)
remote_error = {'code': -32602, 'message': 'Owned fixture rejection', 'data': None}
malformed_errors = {
    'text-error': {'error': 'invalid'},
    'fractional-code': {'error': dict(remote_error, code=-32602.5)},
    'missing-code': {'error': {'message': 'invalid'}},
    'null-message': {'error': {'code': -32602, 'message': None}},
    'null-error-with-result': {'error': None},
    'null-result-with-error': {'result': None, 'error': remote_error},
}
malformed_forms = {
    'null-method': {'method': None},
    'numeric-method': {'method': 42},
    'empty-method': {'method': ''},
    'request-with-result': {'method': 'ping'},
    'notification-with-result': {'method': 'notifications/resources/list_changed', 'id': None},
    'request-with-null-error': {'method': 'ping', 'error': None},
    'notification-with-null-id': {'method': 'notifications/resources/list_changed', 'id': None},
}
def tool(name):return dict(name=name,description='Owned fixture',inputSchema={'type':'object','properties':{'value':{'type':'string'}},'required':['value']})
class Peer:
 def __init__(self,mode='normal'):
  self.mode=mode;self.sent=[];self.queue=[];self.closed=0;self.cancel=False;self.tick=int(time.monotonic()*1000);self.errors=[]
  self.now=Now(lambda _:self.tick);self.cancelled=Cancel(lambda _:int(self.cancel));self.control=Control(None,self.now,self.cancelled,self.tick+10000)
  self.send=Send(self._send);self.receive=Recv(self._receive);self.close=Close(lambda _:setattr(self,'closed',self.closed+1));self.io=IO(None,self.send,self.receive,self.close)
  self.client=lib.dc_mcp_open(C.byref(self.io),None);assert self.client
 def _send(self,_,raw,n,control):
  try:
   q=json.loads(C.string_at(raw,n));self.sent.append(q);method=q.get('method');rid=q.get('id')
   if method=='initialize':
    assert len(self.sent)==1
    result={'protocolVersion':'2030-01-01' if self.mode=='version' else '2025-03-26' if self.mode=='older' else '2025-11-25','capabilities':{'tools':{'listChanged':True}},'serverInfo':{'name':'owned','version':'1'}}
    if self.mode.startswith('resource'):result['capabilities']={'resources':{'listChanged':True}}
   elif method=='ping':result={}
   elif method=='tools/list':
    assert any(x.get('method')=='notifications/initialized' for x in self.sent)
    page=q['params'].get('cursor');result={'tools':[tool('second' if page else 'first')]}
    if self.mode in ['pages','cycle']:result['nextCursor']='page' if not page or self.mode=='cycle' else None
    if result.get('nextCursor') is None:result.pop('nextCursor',None)
    if self.mode=='duplicate':result['tools'].append(tool('first'))
    if self.mode=='bad-schema':result['tools'][0]['inputSchema']=None
    if self.mode=='change':self.queue.append({'jsonrpc':'2.0','method':'notifications/tools/list_changed'})
   elif method=='tools/call':
    if self.mode=='disconnect':return 1
    if self.mode=='cancel-after':self.cancel=True;return 1
    if self.mode=='timeout-after':self.tick+=20000;return 1
    if self.mode=='send-fail':return 0
    if self.mode=='server-request':self.queue.extend([{'jsonrpc':'2.0','id':'peer-ping','method':'ping'},{'jsonrpc':'2.0','id':'peer-secret','method':'sampling/createMessage','params':{}}])
    result={'content':[{'type':'text','text':'actual fixture reply'}],'isError':self.mode=='tool-error'}
    if self.mode=='bad-result':result={'content':'invalid'}
   elif method in ('resources/list','resources/templates/list'):
    template=method.endswith('templates/list')
    cursor=q['params'].get('cursor')
    key='uriTemplate' if template else 'uri'
    uri='fixture://owned/'+('{id}' if template else ('second' if cursor else 'first'))
    result={'resourceTemplates' if template else 'resources':[{'name':'Owned',key:uri}]}
    if not template and (not cursor or self.mode=='resource-cycle'):result['nextCursor']='next'
    if self.mode=='resource-change':
     self.queue.append({'jsonrpc':'2.0','method':'notifications/resources/list_changed'})
   elif method=='resources/read':
    assert q['params']=={'uri':'fixture://owned/first'}
    if self.mode=='resource-cancel':self.cancel=True;return 1
    result={'contents':[{'uri':q['params']['uri'],'text':'原始文本'},
                        {'uri':'fixture://owned/binary','blob':'AAE=','mimeType':'application/octet-stream'}]}
    if self.mode=='resource-invalid':result['contents'][0]['blob']=None
   else:return 1
   reply={'jsonrpc':'2.0','id':rid,'result':result}
   if method in ('tools/call','resources/read'):
    response_mode=self.mode[len('resource-'):] if self.mode.startswith('resource-') else self.mode
    if response_mode=='remote-error':
     reply.pop('result')
     reply['error']=remote_error
    elif response_mode in malformed_errors:
     if response_mode!='null-error-with-result':
      reply.pop('result')
     reply.update(malformed_errors[response_mode])
    elif response_mode in malformed_forms:
     reply.update(malformed_forms[response_mode])
     if response_mode in ('request-with-null-error','notification-with-null-id'):
      reply.pop('result')
     if response_mode=='notification-with-result':
      reply.pop('id')
   if self.mode=='wrong-id' and method=='initialize':reply['id']+=1
   self.queue.append(reply);return 1
  except BaseException as e:self.errors.append(repr(e));return 0
 def _receive(self,_,buf,cap,n,control):
  if not self.queue:return 0
  raw=json.dumps(self.queue.pop(0)).encode()
  if len(raw)>cap:return -3
  C.memmove(buf,raw,len(raw));n[0]=len(raw);return 1
 def init(self):return lib.dc_mcp_initialize(self.client,C.byref(self.control))
 def tools(self):
  out=P();rc=lib.dc_mcp_tools(self.client,C.byref(self.control),C.byref(out));value=json.loads(C.string_at(out)) if out else None
  if out:allocator.free(out)
  return rc,value
 def call(self,name=b'first',args=b'{"value":"owned"}'):
  out=P();rc=lib.dc_mcp_call(self.client,name,args,C.byref(self.control),C.byref(out));value=json.loads(C.string_at(out)) if out else None
  if out:allocator.free(out)
  return rc,value
 def finish(self):
  lib.dc_mcp_close(self.client);assert self.closed==1 and not self.errors,(self.closed,self.errors)
 def resource(self,operation,uri=None):
  out=P()
  args=[self.client]+([uri] if uri is not None else [])+[C.byref(self.control),C.byref(out)]
  status=getattr(lib,'dc_mcp_'+operation)(*args)
  value=json.loads(C.string_at(out)) if out else None
  if out:allocator.free(out)
  return status,value

for mode in ('resource','resource-cycle','resource-change','resource-invalid','resource-cancel'):
 p=Peer(mode)
 try:
  assert p.init()==OK and p.tools()==(INVALID,None)
  status,rows=p.resource('resources')
  if mode=='resource-cycle':assert (status,rows)==(PROTOCOL,None)
  elif mode=='resource-change':assert (status,rows)==(STALE,None)
  else:assert status==OK and [row['uri'] for row in rows]==['fixture://owned/first','fixture://owned/second']
  if mode=='resource':
   assert p.resource('resource_templates')==(OK,[{'name':'Owned','uriTemplate':'fixture://owned/{id}'}])
  before=len(p.sent)
  assert p.resource('read_resource',b'relative')==(INVALID,None) and len(p.sent)==before
  status,rows=p.resource('read_resource',b'fixture://owned/first')
  if mode=='resource-invalid':assert (status,rows)==(PROTOCOL,None)
  elif mode=='resource-cancel':assert (status,rows)==(CANCELLED,None) and p.closed==1
  else:assert status==OK and rows[0]['text']=='原始文本' and rows[1]['blob']=='AAE='
  assert not any(q.get('method','').startswith('tools/') for q in p.sent)
 finally:p.finish()
print('PASS resource-only negotiation, pagination, cursor cycles, invalidation, typed reads and cancellation')
bad_envelopes = []
for case in ('remote-error', *malformed_errors, *malformed_forms):
 for resource in (False, True):
  p=Peer('resource-'+case if resource else case)
  try:
   assert p.init()==OK
   if not resource:
    assert p.tools()[0]==OK
   started=len(p.sent)
   def invoke():
    return p.resource('read_resource',b'fixture://owned/first') if resource else p.call()
   status,result=invoke()
   if case=='remote-error':
    assert (status,result,p.closed)==(REMOTE,None,0), (resource,status,result,p.closed)
    assert invoke()==(REMOTE,None)
    continue
   expected=PROTOCOL if resource else UNKNOWN
   observed=(status,result,p.closed,lib.dc_mcp_last_cause(p.client))
   before=len(p.sent)
   retried=invoke()
   false_replies=sum('method' not in request for request in p.sent[started:before])
   if observed!=(expected,None,1,PROTOCOL) or retried!=(INVALID,None) or len(p.sent)!=before or false_replies:
    bad_envelopes.append((resource,case,observed,retried,len(p.sent)-before,false_replies))
  finally:p.finish()
assert not bad_envelopes, bad_envelopes
print('PASS disjoint JSON-RPC message forms, typed remote errors and malformed post-send outcomes without reply or replay')
for mode in ['normal','older','pages','server-request','tool-error']:
 p=Peer(mode)
 try:
  assert p.call()[0]==INVALID;assert p.init()==OK;assert lib.dc_mcp_version(p.client)==(b'2025-03-26' if mode=='older' else b'2025-11-25')
  rc,rows=p.tools();assert rc==OK and len(rows)==(2 if mode=='pages' else 1),(rc,rows)
  assert p.call(b'unknown')[0]==INVALID;assert p.call(args=b'[]')[0]==INVALID
  rc,result=p.call();assert rc==OK and result['content'][0]['text']=='actual fixture reply'
  assert result['isError']==(mode=='tool-error')
  if mode=='server-request':
   assert any(q.get('id')=='peer-secret' and q.get('error',{}).get('code')==-32601 for q in p.sent)
 finally:p.finish()
for mode,expected in [('version',PROTOCOL),('wrong-id',PROTOCOL)]:
 p=Peer(mode)
 try:assert p.init()==expected and p.closed==1
 finally:p.finish()
for mode,expected in [('duplicate',PROTOCOL),('cycle',PROTOCOL),('bad-schema',PROTOCOL),('change',STALE)]:
 p=Peer(mode)
 try:
  assert p.init()==OK;assert p.tools()[0]==expected;assert lib.dc_mcp_stale(p.client);assert p.call()[0]==STALE
 finally:p.finish()
for mode in ['disconnect','cancel-after','timeout-after','send-fail','bad-result']:
 p=Peer(mode)
 try:
  assert p.init()==OK and p.tools()[0]==OK;assert p.call()[0]==UNKNOWN,mode
  assert lib.dc_mcp_last_cause(p.client)=={'disconnect':DISCONNECTED,'cancel-after':CANCELLED,'timeout-after':TIMEOUT,'send-fail':DISCONNECTED,'bad-result':PROTOCOL}[mode],mode
  before=len([x for x in p.sent if x.get('method')=='tools/call']);assert before==1
  assert p.call()[0]==INVALID
  assert len([x for x in p.sent if x.get('method')=='tools/call'])==before,'no replay'
 finally:p.finish()
p=Peer()
try:
 assert p.init()==OK and p.tools()[0]==OK;p.cancel=True;before=len(p.sent);assert p.call()[0]==CANCELLED and len(p.sent)==before
 p.cancel=False;p.tick+=20000;assert p.call()[0]==TIMEOUT and len(p.sent)==before
finally:p.finish()
p=Peer()
try:
 assert p.init()==OK and p.tools()[0]==OK
 p.queue.append({'jsonrpc':'2.0','method':'notifications/tools/list_changed'})
 assert p.call()[0]==STALE,'queued catalog change must invalidate approval before tools/call is sent'
 assert not any(q.get('method')=='tools/call' for q in p.sent)
finally:p.finish()
print('PASS actual C MCP initialize/version, initialized ordering, discovery/pagination/duplicates/cursor cycles/schema gate/listChanged, tool mapping, peer ping and denied sampling, tool errors, pre-send cancellation/deadline, post-send unknown outcomes and no replay; controlled transport only')
