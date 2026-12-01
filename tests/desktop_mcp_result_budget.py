#!/usr/bin/env python3
"""Actual tool result delivery and durable unknown with separately opted-in caps."""
import ctypes as C,http.server,json,pathlib,sys,tempfile,threading,sqlite3
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_workspace_request',[P,S],P),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
payload={'_meta':{'fixture':'owned'},'content':[{'type':'text','text':'owned full result'}],'structuredContent':{'payload':''}}
payload['structuredContent']['payload']='x'*(137141-len(json.dumps(payload,separators=(',',':')).encode()))
assert len(json.dumps(payload,separators=(',',':')).encode())==137141
Event=C.CFUNCTYPE(None,P,S,S);Approve=C.CFUNCTYPE(C.c_int,P,S,S);Cancel=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',Event),('approve',Approve),('cancelled',Cancel)]
@Event
def event(*_):pass
@Approve
def approve(_,name,args):assert name==b'mcp__owned__effect' and json.loads(args)=={};return 1
@Cancel
def cancel(_):return 0
hooks=Hooks(None,event,approve,cancel);effects=0;errors=[];delivered=[]
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global effects
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
   if self.path=='/mcp':
    method=q.get('method')
    if 'id' not in q:self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
    if method=='initialize':r={'protocolVersion':'2025-11-25','capabilities':{'tools':{}},'serverInfo':{'name':'owned','version':'1'}}
    elif method=='tools/list':r={'tools':[{'name':'effect','inputSchema':{'type':'object'}}]}
    elif method=='tools/call':effects+=1;r=payload
    else:r={}
    response={'jsonrpc':'2.0','id':q['id'],'result':r}
   else:
    if q['messages'][-1]['role']=='tool':
     received=json.loads(q['messages'][-1]['content']);assert received==payload,'full response not delivered';delivered.append(True);message={'role':'assistant','content':'full owned result received'};finish='stop'
    else:message={'role':'assistant','content':None,'tool_calls':[{'id':'owned-call','type':'function','function':{'name':'mcp__owned__effect','arguments':'{}'}}]};finish='tool_calls'
    response={'choices':[{'index':0,'message':message,'finish_reason':finish}]}
   raw=json.dumps(response,separators=(',',':')).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except (BrokenPipeError,ConnectionResetError):pass
  except BaseException as e:errors.append(repr(e));self.send_error(500)
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);server.daemon_threads=True;threading.Thread(target=server.serve_forever,daemon=True).start()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
with tempfile.TemporaryDirectory(prefix='dunlin-mcp-result-') as tmp:
 root=pathlib.Path(tmp);work=root/'work';work.mkdir()
 for large in [False,True]:
  store=root/str(large);store.mkdir(mode=0o700);db=lib.dc_open(str(store).encode());assert db
  try:
   def request(op,**kwargs):return value(lib.dc_workspace_request(db,json.dumps(dict(op=op,**kwargs)).encode()))
   config={'serverName':'owned','transport':'streamable-http','enabled':True,'url':f'http://127.0.0.1:{server.server_port}/mcp','allowedTools':['effect']}
   if large:config['toolResultBytes']=262144
   assert request('mcp.save',revision=1,servers=[config])['ok'];assert lib.dc_add_chat(db,b'chat',b'owned',str(work).encode())
   cfg=json.dumps({'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':'fixture','protocol':'chat','stream':False,'desktop_tools':'ask'}).encode();before=effects
   result=value(lib.dc_run(db,b'chat',cfg,b'Perform this single owned fixture effect.',C.byref(hooks)));assert effects==before+1
   if not large:
    assert result['status']=='unknown',result
    records=request('tools.list',chat='chat')['data']['items'];assert len(records)==1,records
    detail=request('tools.detail',chat='chat',id=records[0]['id'])['data'];assert detail['diagnostic']['cause']=='result_limit' and detail['diagnostic']['budgetMs']>0 and detail['diagnostic']['waitMs']>=0,detail
    assert detail['stage']=='unknown' and 'result' not in detail and 'resultSequence' not in detail,detail
    assert 'mcp_result_exceeds_limit' in result['text'] and '137141' in result['text'] and '16384' in result['text'],result
    lib.dc_close(db);db=lib.dc_open(str(store).encode());assert db
    detail=request('tools.detail',chat='chat',id=records[0]['id'])['data'];assert detail['diagnostic']['cause']=='result_limit' and detail['unknownEffect']
    before=effects;again=value(lib.dc_run(db,b'chat',cfg,None,C.byref(hooks)));assert again['status']!='completed' and effects==before,'no oversized effect replay'
   else:
    assert result['status']=='completed' and result['text']=='full owned result received',result
    bad=dict(config);bad['toolResultBytes']=262145;assert not request('mcp.save',revision=2,servers=[bad])['ok']
  finally:lib.dc_close(db)
server.shutdown();server.server_close();assert len(delivered)==1 and not errors,(delivered,errors)
print('PASS actual C MCP 137141-byte semantic result: default16KiB remains durable unknown/no replay; explicit256KiB delivers full content/structuredContent/meta through bounded message/context; over-hard-cap setting rejects; no result rewriting')
