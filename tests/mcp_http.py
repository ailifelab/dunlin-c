#!/usr/bin/env python3
"""Actual C curl Streamable HTTP against a bounded owned loopback server."""
import ctypes as C,http.server,json,pathlib,socketserver,sys,threading,time
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
Now=C.CFUNCTYPE(C.c_uint64,P);Cancel=C.CFUNCTYPE(C.c_int,P)
class Control(C.Structure):_fields_=[('user',P),('now',Now),('cancel',Cancel),('deadline',C.c_uint64)]
class IO(C.Structure):_fields_=[('user',P),('send',P),('receive',P),('close',P)]
for n,a,r in [('dc_mcp_http_io',[S,C.POINTER(S),C.POINTER(IO)],C.c_int),('dc_mcp_open',[C.POINTER(IO),P],P),('dc_mcp_initialize',[P,C.POINTER(Control)],C.c_int),('dc_mcp_tools',[P,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_call',[P,S,S,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_close',[P],None)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
allocator=C.CDLL(None);allocator.free.argtypes=[P];now=Now(lambda _:int(time.monotonic()*1000));cancel=Cancel(lambda _:0)
mode='json';calls=[];effects=0;errors=[];session='owned-session'
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global effects
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));calls.append(q);method=q.get('method')
   assert self.headers.get('Authorization')=='Bearer PUBLIC_FIXTURE'
   assert 'application/json' in self.headers['Accept'] and 'text/event-stream' in self.headers['Accept']
   if mode=='redirect':self.send_response(307);self.send_header('Location','/not-followed');self.send_header('Content-Length','0');self.end_headers();return
   if method=='initialize':result={'protocolVersion':'2025-11-25','serverInfo':{'name':'owned','version':'1'},'capabilities':{'tools':{}}}
   else:
    assert self.headers.get('Mcp-Session-Id')==session and self.headers.get('MCP-Protocol-Version')=='2025-11-25'
    if not q.get('id'):self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
    if method=='tools/list':result={'tools':[{'name':'owned_effect','inputSchema':{'type':'object'}}]}
    elif method=='tools/call':
     effects+=1
     if mode=='disconnect':self.connection.close();return
     if mode=='timeout':time.sleep(1)
     result={'content':[{'type':'text','text':'owned HTTP result'}]}
    else:result={}
   reply={'jsonrpc':'2.0','id':q['id'],'result':result}
   if mode=='malformed-error' and method=='tools/call':
    reply['error']=None
   if mode=='null-method-response' and method=='tools/call':
    reply['method']=None
   data=json.dumps(reply).encode()
   if mode in ('sse','sse-field-padding'):
    data=b': keepalive\n\nevent: message\nid: own\ndata: '+data+b'\n\n'
   if method=='tools/call':
    if mode in ('json-limit','json-over'):
     data=data.ljust(1048576 + (mode=='json-over'), b' ')
    if mode=='json-nul':data+=b'\x00'
    if mode=='sse-pair':
     data=(b'data: {"jsonrpc":"2.0","method":"notifications/tools/list_changed"}\n\n'
           b'data: '+data+b'\n\n')
   if mode=='bad-content':data=b'not JSON'
   if mode=='early-hints':
    self.wfile.write(b'HTTP/1.1 103 Early Hints\r\nMcp-Session-Id: interim\r\n'
                     b'Content-Type: text/event-stream\r\n\r\n')
   if mode=='trailers':self.protocol_version='HTTP/1.1'
   content_type={
    'sse':'text/event-stream',
    'sse-pair':'text/event-stream' if method=='tools/call' else 'application/json',
    'sse-field-padding':'\tTeXt/EvEnT-StReAm \t; charset=utf-8\t',
    'json-field-padding':'\tapplication/json \t',
    'json-padded-suffix':'application/json \t extra',
    'json-quoted-comma':'application/json; profile="fixture, example"',
    'combined-content-type':'application/json; charset=utf-8, text/event-stream',
   }.get(mode,'application/json')
   self.send_response(200)
   duplicate=(mode=='duplicate-content-type' and method=='initialize') or (
    mode=='effect-duplicate-content-type' and method=='tools/call')
   if duplicate:self.send_header('Content-Type','text/event-stream')
   self.send_header('Content-Type',content_type)
   if method=='initialize':
    session_value={
     'session-field-padding':'\t'+session+' \t',
     'session-interior-tab':'owned\tsession',
    }.get(mode,session)
    self.send_header('Mcp-Session-Id',session_value)
   if mode=='changed-session' and method=='tools/call':self.send_header('Mcp-Session-Id','foreign-session')
   if mode=='trailers':
    self.send_header('Transfer-Encoding','chunked')
    self.send_header('Trailer','Mcp-Session-Id, Content-Type')
    self.end_headers()
    self.wfile.write(f'{len(data):x}\r\n'.encode()+data+b'\r\n0\r\n'
                     b'Mcp-Session-Id: trailing\r\nContent-Type: text/event-stream\r\n\r\n')
    return
   self.send_header('Content-Length',str(len(data)));self.end_headers()
   if len(data)>=1048576 or mode=='sse-pair':
    self.wfile.write(data)
    return
   # Split the SSE field and UTF-8 JSON across arbitrary network chunks.
   for i in range(0,len(data),7):self.wfile.write(data[i:i+7]);self.wfile.flush()
  except (BrokenPipeError,ConnectionResetError):pass
  except BaseException as e:errors.append(repr(e));self.connection.close()
class Server(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=Server(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
url=f'http://127.0.0.1:{server.server_port}/mcp'.encode();headers=(S*2)(b'Authorization: Bearer PUBLIC_FIXTURE',None)
success=['json','sse','early-hints','trailers','json-field-padding','sse-field-padding','session-field-padding',
         'json-quoted-comma','json-limit','sse-pair']
initialization_failures=['redirect','bad-content','json-padded-suffix','session-interior-tab',
                         'duplicate-content-type','combined-content-type']
modes=[*success,'json-over','json-nul','disconnect','timeout','changed-session','malformed-error','null-method-response','effect-duplicate-content-type',
       *initialization_failures]
selected=sys.argv[2:] or modes
assert all(case in modes for case in selected),selected
for mode in selected:
 io=IO();assert lib.dc_mcp_http_io(url,headers,C.byref(io));client=lib.dc_mcp_open(C.byref(io),None);assert client;control=Control(None,now,cancel,now(None)+5000)
 try:
  call_start=len(calls)
  rc=lib.dc_mcp_initialize(client,C.byref(control))
  if mode in initialization_failures:
   assert rc!=0,(mode,rc,errors)
   assert [call['method'] for call in calls[call_start:]]==['initialize']
   print('PASS',mode,flush=True)
   continue
  assert rc==0,(mode,rc,errors)
  result=P();assert lib.dc_mcp_tools(client,C.byref(control),C.byref(result))==0;allocator.free(result)
  before=effects;result=P();control.deadline=now(None)+(150 if mode=='timeout' else 5000)
  rc=lib.dc_mcp_call(client,b'owned_effect',b'{}',C.byref(control),C.byref(result));assert rc==(0 if mode in success else 7),(mode,rc)
  if result:assert json.loads(C.string_at(result))['content'][0]['text']=='owned HTTP result';allocator.free(result)
  assert effects==before+1
  if mode=='sse-pair':
   lib.dc_mcp_stale.argtypes=[P]
   assert lib.dc_mcp_stale(client)==1
   assert lib.dc_mcp_call(client,b'owned_effect',b'{}',C.byref(control),C.byref(P()))!=0
   assert effects==before+1
  if rc:assert lib.dc_mcp_call(client,b'owned_effect',b'{}',C.byref(control),C.byref(P()))!=0 and effects==before+1
  print('PASS',mode,flush=True)
 finally:lib.dc_mcp_close(client)
for bad in [b'http://192.168.1.1/mcp',b'https://user:password@example.invalid/mcp',url+b'?token=secret',b'https://example.invalid/mcp#fragment']:
 assert not lib.dc_mcp_http_io(bad,None,C.byref(IO()))
for h in [b'Host: foreign',b'Mcp-Session-Id: foreign',b'X-Secret: public\r\nHost: foreign']:
 assert not lib.dc_mcp_http_io(url,(S*2)(h,None),C.byref(IO()))
server.shutdown();server.server_close();assert not errors,errors
print('PASS actual C HTTP JSON and split SSE, only final response headers set session and format, 202 notifications, no redirects, malformed responses/session changes rejected, effect-once disconnect/timeout/invalid response unknown with no replay, endpoint/header isolation; loopback peers only, external HTTPS unverified')
