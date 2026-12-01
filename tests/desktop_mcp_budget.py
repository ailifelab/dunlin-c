#!/usr/bin/env python3
"""Large unpaginated MCP directory, bounded opt-in and selected model exposure."""
import ctypes as C,http.server,json,os,pathlib,sys,tempfile,threading
def catalog():
 rows=[{'name':'selected','inputSchema':{'type':'object'},'description':'Owned selected tool','outputSchema':{'type':'object','description':'output-only-marker'+('x'*160000)}}]
 for i in range(228):rows.append({'name':'large_'+str(i),'inputSchema':{'type':'object'},'description':'padding '+('x'*14000)})
 response={'jsonrpc':'2.0','id':2,'result':{'tools':rows}};extra=3505011-len(json.dumps(response).encode());assert extra>0;rows[-1]['description']+='x'*extra;return rows
rows=catalog()
def rpc(q):
 method=q.get('method')
 if method=='initialize':value={'protocolVersion':'2025-11-25','serverInfo':{'name':'owned-large-directory','version':'1'},'capabilities':{'tools':{}}}
 elif method=='tools/list':value={'tools':rows}
 else:value={'content':[{'type':'text','text':'unused'}]}
 return {'jsonrpc':'2.0','id':q['id'],'result':value}
if len(sys.argv)>1 and sys.argv[1]=='--peer':
 for line in sys.stdin:
  q=json.loads(line)
  if 'id' in q:sys.stdout.write(json.dumps(rpc(q))+'\n');sys.stdout.flush()
 sys.exit(0)
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_workspace_request',[P,S],P),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
requests=[];errors=[]
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
   if self.path=='/mcp':
    if 'id' not in q:self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
    response=rpc(q)
   else:
    requests.append(q);response={'choices':[{'index':0,'message':{'role':'assistant','content':'selected-schema-only'},'finish_reason':'stop'}]}
   raw=json.dumps(response).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except (BrokenPipeError,ConnectionResetError):pass
  except BaseException as e:errors.append(repr(e))
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);server.daemon_threads=True;threading.Thread(target=server.serve_forever,daemon=True).start()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
with tempfile.TemporaryDirectory(prefix='dunlin-mcp-budget-') as tmp:
 root=pathlib.Path(tmp);work=root/'work';work.mkdir()
 for transport in ['streamable-http','stdio']:
  store=root/transport;store.mkdir(mode=0o700);db=lib.dc_open(str(store).encode());assert db
  try:
   def request(op,**kwargs):return value(lib.dc_workspace_request(db,json.dumps(dict(op=op,**kwargs)).encode()))
   config={'serverName':'owned','transport':transport,'enabled':True,'toolCallTimeoutMs':10000}
   if transport=='stdio':config.update(command=str(pathlib.Path(sys.executable).resolve()),args=[str(pathlib.Path(__file__).resolve()),'--peer'],cwd=str(work),env={})
   else:config['url']=f'http://127.0.0.1:{server.server_port}/mcp'
   def save(config):return request('mcp.save',revision=request('mcp.list')['data']['revision'],servers=[config])
   assert save(config)['ok'];r=request('mcp.probe');assert not r['ok'] and r['error']=='mcp_catalog_limit',r
   assert r['diagnostic']['messageBytes']==1048576 and r['diagnostic']['phase']=='tools/list',r
   config.update(messageBytes=4194304,catalogBytes=8388608);assert save(config)['ok'];r=request('mcp.probe');assert not r['ok'] and r['error']=='mcp_tool_selection_required',r
   assert len(r['data'])==229 and len(json.dumps(r['data']))<65536 and 'padding' not in json.dumps(r['data'])
   config['allowedTools']=['selected'];assert save(config)['ok'];r=request('mcp.probe');assert r['ok'] and len(r['data'])==1 and r['data'][0]['alias']=='mcp__owned__selected',r
   assert len(json.dumps(r))<8192 and 'padding' not in json.dumps(r) and 'output-only-marker' not in json.dumps(r) and r['data'][0]['definitionHash']
   assert lib.dc_add_chat(db,b'chat',b'chat',str(work).encode());cfg=json.dumps({'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':'fixture','protocol':'chat','stream':False,'desktop_tools':'ask'}).encode()
   result=value(lib.dc_run(db,b'chat',cfg,b'Inspect the tool schema only; do not call tools.',None));assert result['status']=='completed',result
   mcp=[x for x in requests[-1]['tools'] if x['function']['name'].startswith('mcp__')];assert len(mcp)==1 and mcp[0]['function']['name']=='mcp__owned__selected' and 'padding' not in json.dumps(requests[-1])
   for key,bad in [('messageBytes',4194305),('catalogBytes',8388609),('allowedTools',['name'+str(x) for x in range(65)])]:
    invalid=dict(config);invalid[key]=bad;assert not save(invalid)['ok']
   config['allowedTools']=['missing'];assert save(config)['ok'];r=request('mcp.probe');assert not r['ok'] and r['error']=='mcp_selected_tool_missing'
  finally:lib.dc_close(db)
server.shutdown();server.server_close();assert not errors,errors
print('PASS actual C stdio and HTTP 3505011-byte/229-tool unpaginated directory: small defaults reject with diagnostics, explicit 4MiB/8MiB caps load bounded catalog, allowlist exposes one schema only to model, missing names and over-hard-cap configurations reject; no external plugin dependency')
