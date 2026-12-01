#!/usr/bin/env python3
"""C model loop + native MCP HTTP, exact approval/audit and actual owned effects."""
import base64,ctypes as C,http.server,json,os,pathlib,shutil,socketserver,subprocess,sys,tempfile,threading
import desktop_fixture_sqlite as fixture_sqlite
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_workspace_request',[P,S],P),('dc_read_view',[S,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_run',[P,S,S,S,P],P),('dc_messages',[P,S],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
resource_attachments='--resource-attachments' in sys.argv[2:]
crash_child=sys.argv[2:3]==['--resource-crash']
ptc=() if resource_attachments else tuple(str(pathlib.Path(arg).resolve()) for arg in sys.argv[2:4])
lib.dc_extensions_call.argtypes,lib.dc_extensions_call.restype=[P,S,P],P
Event=C.CFUNCTYPE(None,P,S,S);Approve=C.CFUNCTYPE(C.c_int,P,S,S);Cancel=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',Event),('approve',Approve),('cancelled',Cancel)]
allowed=True;proposals=[];mode='normal';effects=0;requests=[];errors=[];resource_reads=[]
@Event
def event(_,name,body):
 if crash_child and name==b'chat.commit' and json.loads(body)['through']>=2:
  os._exit(77)
@Approve
def approve(_,name,args):proposals.append((name.decode(),json.loads(args)));return int(allowed)
@Cancel
def cancel(_):return 0
hooks=Hooks(None,event,approve,cancel)
if crash_child:
 db=lib.dc_open(sys.argv[3].encode());assert db
 lib.dc_run(db,b'recover-resource',sys.argv[4].encode(),b'read owned resource',C.byref(hooks))
 raise SystemExit(76)
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global effects
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
   if self.path in ('/mcp','/resources'):
    method=q.get('method')
    if not q.get('id'):self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
    if method=='initialize':result={'protocolVersion':'2025-11-25','capabilities':{'resources' if self.path=='/resources' else 'tools':{}},'serverInfo':{'name':'owned','version':'1'}}
    elif self.path=='/resources':
     if method=='resources/list':result={'resources':[dict(uri='fixture://owned/doc',name='Owned document')]}
     elif method=='resources/templates/list':result={'resourceTemplates':[dict(uriTemplate='fixture://owned/{id}',name='Owned template')]}
     else:
      assert method=='resources/read' and q['params']=={'uri':'fixture://owned/doc'}
      resource_reads.append(q['params']['uri'])
      result={'contents':[dict(uri='fixture://owned/doc',text='owned resource'),dict(uri='fixture://owned/blob',blob='AAE=')]}
      if resource_attachments:
       result['contents'][1]['mimeType']='application/octet-stream'
       result['contents'].append(dict(uri='fixture://owned/second',blob='AP/+aQ==',mimeType='application/x-owned'))
       result['contents'].append(dict(uri='fixture://owned/text-like-blob',
           blob=base64.b64encode(b'OPAQUE_MCP_BYTES').decode(),mimeType='text/plain'))
       if mode=='attachment-cap':
        result['contents']=[dict(uri=f'fixture://owned/{i}',blob='AAE=') for i in range(64)]
    elif method=='tools/list':
     result={'tools':[{'name':'append','description':'Append the explicit value to this owned test fixture','inputSchema':{'type':'object','properties':{'value':{'type':'string'}},'required':['value'],'additionalProperties':False}}]}
     if ptc:result['tools'].append(dict(name='unlisted',inputSchema=dict(type='object')))
    elif method=='tools/call':
     assert q['params']=={'name':'append','arguments':{'value':'owned'}};effects+=1
     with effect_path.open('a') as out:out.write('owned\n')
     if mode=='disconnect':self.connection.close();return
     result={'content':[{'type':'text','text':'append-confirmed'}]}
    else:result={}
    response={'jsonrpc':'2.0','id':q['id'],'result':result}
   else:
    requests.append(q);schemas=q.get('tools',[])
    if not ptc:assert any(x['function']['name']=='mcp__owned__append' for x in schemas),schemas
    prompt=next(x['content'] for x in reversed(q['messages']) if x['role']=='user')
    if ptc:
     assert {x['function']['name'] for x in schemas}=={'run_code'},schemas
     nested=json.loads(schemas[0]['function']['description'].split('Frozen project SDK: ',1)[1])
     names={x['name'] for x in nested}
     assert 'mcp__owned__unlisted' not in names,names
     if prompt=='read-only scope':assert not any(name.startswith('mcp__') for name in names),names
     else:assert 'mcp__owned__append' in names and any(name.startswith('mcp__resource_read_') for name in names),names
     if q['messages'][-1]['role']=='tool':
      program=json.loads(q['messages'][-1]['content'])
      assert program['stopReason']=='completed',program
      projected=program['value']
      if prompt=='read owned resource':
       assert projected['serverName']=='docs' and projected['contents'][0]['text']=='owned resource',projected
       assert projected['contents'][1]['binaryBytes']==2 and 'blob' not in projected['contents'][1]
      elif prompt=='read-only scope':assert projected is True
      elif prompt=='deny this append':assert projected=='denied'
      else:assert projected['content']==[dict(type='text',text='append-confirmed')],projected
      message={'role':'assistant','content':'verified resource' if prompt=='read owned resource' else 'verified owned task'};finish='stop'
     else:
      if prompt=='read-only scope':code="return typeof tools.mcp__owned__append === 'undefined'"
      elif prompt=='read owned resource':
       name=next(name for name in names if name.startswith('mcp__resource_read_'))
       code=f"return await tools.{name}({{uri:'fixture://owned/doc'}})"
      else:
       code="try { return await tools.mcp__owned__append({value:'owned'}) } catch(e) { return e.status }"
       if prompt=='unknown append':
        code="""try { await tools.mcp__owned__append({value:'owned'}) } catch {}
                try { await tools.mcp__owned__append({value:'owned'}) } catch {}"""
      message={'role':'assistant','content':None,'tool_calls':[dict(id='owned-ptc',type='function',
               function=dict(name='run_code',arguments=json.dumps(dict(description='Owned MCP fixture',code=code))))]}
      finish='tool_calls'
    elif prompt=='continue without quoting the opaque blob':
     assert 'OPAQUE_MCP_BYTES' not in json.dumps(q)
     message={'role':'assistant','content':'previous receipt retained'};finish='stop'
    elif prompt=='read owned resource':
     if q['messages'][-1]['role']=='tool':
      projected=json.loads(q['messages'][-1]['content']);assert projected['serverName']=='docs',projected
      assert projected['contents'][0]['text']=='owned resource' and projected['contents'][1]['binaryBytes']==2
      assert 'blob' not in projected['contents'][1]
      message={'role':'assistant','content':'verified resource'};finish='stop'
     else:
      name=next(x['function']['name'] for x in schemas if x['function']['name'].startswith('mcp__resource_read_'))
      message={'role':'assistant','content':None,'tool_calls':[{'id':'owned-read','type':'function','function':{'name':name,'arguments':'{"uri":"fixture://owned/doc"}'}}]};finish='tool_calls'
    elif q['messages'][-1]['role']=='tool':message={'role':'assistant','content':'verified owned task'};finish='stop'
    else:message={'role':'assistant','content':None,'tool_calls':[{'id':'owned-call','type':'function','function':{'name':'mcp__owned__append','arguments':'{"value":"owned"}'}}]};finish='tool_calls'
    response={'choices':[{'index':0,'message':message,'finish_reason':finish}]}
   data=json.dumps(response).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
  except (BrokenPipeError,ConnectionResetError):pass
  except BaseException as e:errors.append(repr(e));self.connection.close()
class Server(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=Server(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
with tempfile.TemporaryDirectory(prefix='dunlin-desktop-mcp-') as tmp:
 root=pathlib.Path(tmp);store=root/'store';store.mkdir(mode=0o700);work=root/'work';work.mkdir();effect_path=root/'owned-effects.txt';db=lib.dc_open(str(store).encode());assert db
 try:
  def request(op,**kwargs):return value(lib.dc_workspace_request(db,json.dumps(dict(op=op,**kwargs)).encode()))
  current=request('mcp.list');assert current['ok'] and current['data']['servers']==[]
  config=[{'serverName':'owned','transport':'streamable-http','enabled':True,'url':f'http://127.0.0.1:{server.server_port}/mcp','toolCallTimeoutMs':3000},
          {'serverName':'docs','transport':'streamable-http','enabled':True,'url':f'http://127.0.0.1:{server.server_port}/resources','toolCallTimeoutMs':3000}]
  if ptc:
   config[0]['allowedTools']=['append']
   if len(sys.argv)>4:
    compatibility=store/'Compatibility';compatibility.mkdir(mode=0o700,exist_ok=True)
    runtime=compatibility/'dsh';runtime.mkdir(mode=0o700,exist_ok=True)
    archive=pathlib.Path(sys.argv[4]);staged=runtime/archive.name
    shutil.copyfile(str(archive),str(staged));staged.chmod(0o600)
   for body in (dict(op='extensions.assets',path=ptc[0]),dict(op='compat.enable',node=ptc[1])):
    reply=value(lib.dc_extensions_call(db,json.dumps(body).encode(),None));assert reply['ok'],reply
  assert request('mcp.save',revision=current['data']['revision'],servers=config)['ok']
  for op in ['mcp.save','mcp.probe']:
   readonly=value(lib.dc_read_view(str(store).encode(),json.dumps({'op':op,'revision':2,'servers':[]}).encode()))
   assert not readonly['ok'] and readonly['error']=='unsupported_read_view'
  assert request('mcp.list')['data']['servers']==config and effects==0
  assert request('mcp.resources.list',serverName='docs')['data'][0]['uri']=='fixture://owned/doc'
  assert request('mcp.resources.templates',serverName='docs')['data'][0]['uriTemplate']=='fixture://owned/{id}'
  assert request('mcp.resources.read',serverName='docs',uri='fixture://owned/doc')['data'][1]['blob']=='AAE='
  assert request('mcp.resources.list',serverName='owned')['error']=='mcp_resources_unsupported'
  assert request('mcp.resources.list',serverName='missing')['error']=='mcp_server_unavailable'
  assert not request('mcp.save',revision=current['data']['revision'],servers=config)['ok'],'revision race must reject'
  config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',stream=False)
  if ptc:config['desktop_ptc_only']=True
  def run(chat,prompt,policy='ask'):
   cfg=json.dumps(dict(config,desktop_tools=policy)).encode()
   return value(lib.dc_run(db,chat.encode(),cfg,prompt.encode() if prompt else None,C.byref(hooks)))
  if ptc:
   assert lib.dc_add_chat(db,b'readonly',b'readonly',str(work).encode())
   r=run('readonly','read-only scope','readOnly');assert r['status']=='completed' and not proposals,(r,errors)
  assert lib.dc_add_chat(db,b'resource',b'resource',str(work).encode())
  r=run('resource','read owned resource');assert r['status']=='completed' and r['text']=='verified resource',(r,errors)
  assert proposals[-1][0].startswith('mcp__resource_read_') and proposals[-1][1]=={'uri':'fixture://owned/doc'}
  assert effects==0
  if resource_attachments:
   lib.dc_close(db);db=lib.dc_open(str(store).encode());assert db
   rows=value(lib.dc_messages(db,b'resource'))
   receipt=next(row for row in rows if row['role']=='tool')
   attached=receipt.get('attachments',[])
   assert len(attached)==3,receipt
   projected=json.loads(receipt['content'])
   assert [row['uri'] for row in projected['contents']]==[
       'fixture://owned/doc','fixture://owned/blob','fixture://owned/second','fixture://owned/text-like-blob']
   assert [row['mimeType'] for row in projected['contents'][1:]]==[
       'application/octet-stream','application/x-owned','text/plain']
   assert all(row['attachment']['id']==meta['id'] for row,meta in zip(projected['contents'][1:],attached))
   assert 'AAE=' not in json.dumps(requests) and 'AP/+aQ==' not in json.dumps(requests)
   assert lib.dc_add_chat(db,b'other',b'other',str(work).encode())
   for meta,wanted in zip(attached,(b'\x00\x01',b'\x00\xff\xfei',b'OPAQUE_MCP_BYTES')):
    scope=dict(sequence=receipt['sequence'],canonicalHash=meta['canonicalHash'],attachmentID=meta['id'])
    result=request('attachments.read',chat='resource',**scope)
    assert result['ok'],result
    data=result['data']
    actual=data['text'].encode() if meta['format']=='text' else base64.b64decode(
        data['dataURL'].split(',',1)[1],validate=True)
    assert actual==wanted
    assert not request('attachments.read',chat='other',**scope)['ok']
   assert lib.dc_add_chat(db,b'denied-resource',b'denied-resource',str(work).encode())
   before=len(resource_reads);allowed=False
   assert run('denied-resource','read owned resource')['status']=='denied'
   assert len(resource_reads)==before
   allowed=True
   assert lib.dc_add_chat(db,b'cap-resource',b'cap-resource',str(work).encode())
   mode='attachment-cap'
   capped=run('cap-resource','read owned resource')
   assert capped['status']=='budget',capped
   mode='normal'
   assert lib.dc_add_chat(db,b'atomic-resource',b'atomic-resource',str(work).encode())
   with fixture_sqlite.connect(store/'conversations.sqlite') as sql:
    sql.execute("CREATE TRIGGER fail_mcp_attachment BEFORE INSERT ON attachment_messages "
                "WHEN NEW.owner='atomic-resource' AND NEW.position=1 BEGIN SELECT RAISE(ABORT,'owned fixture'); END")
   before=len(requests)
   assert run('atomic-resource','read owned resource')['status']=='failed'
   assert len(requests)==before+1
   with fixture_sqlite.connect(store/'conversations.sqlite') as sql:
    assert sql.execute("SELECT count(*) FROM attachment_messages WHERE owner='atomic-resource'").fetchone()==(0,)
   assert not any(row['role']=='tool' for row in value(lib.dc_messages(db,b'atomic-resource')))
   assert run('resource','continue without quoting the opaque blob')['status']=='completed'
   assert lib.dc_add_chat(db,b'recover-resource',b'recover-resource',str(work).encode())
   before=len(resource_reads)
   request_count=len(requests)
   lib.dc_close(db)
   child=subprocess.run([os.environ.get('DUNLIN_TEST_PYTHON_RUNNER',sys.executable),__file__,sys.argv[1],'--resource-crash',
       str(store),json.dumps(dict(config,desktop_tools='ask'))],timeout=15)
   assert child.returncode==77 and len(requests)==request_count+1
   assert len(resource_reads)==before+1
   db=lib.dc_open(str(store).encode());assert db
   resumed=run('recover-resource',None)
   assert resumed['status']=='completed',resumed
   assert len(resource_reads)==before+1
   assert 'OPAQUE_MCP_BYTES' not in json.dumps(requests)
   print('PASS MCP raw ordered attachments, canonical receipt and source scope, exact reopen read, no model bytes and atomic rollback')
  assert lib.dc_add_chat(db,b'allowed',b'allowed',str(work).encode());r=run('allowed','perform the owned append');assert r['status']=='completed',r
  assert effects==1 and effect_path.read_text()=='owned\n' and proposals[-1]==('mcp__owned__append',{'value':'owned'})
  assert any(x['role']=='tool' and 'append-confirmed' in x['content'] for x in value(lib.dc_messages(db,b'allowed')))
  allowed=False;assert lib.dc_add_chat(db,b'denied',b'denied',str(work).encode());r=run('denied','deny this append');assert r['status']==('completed' if ptc else 'denied') and effects==1,r
  allowed=True;mode='disconnect';assert lib.dc_add_chat(db,b'unknown',b'unknown',str(work).encode())
  previous=len(proposals);r=run('unknown','unknown append')
  assert r['status']=='unknown' and effects==2 and len(proposals)==previous+1,r
  before=effects;r=run('unknown',None);assert effects==before and r['status']!='completed',r
  settings=request('mcp.list')['data'];blocked=request('mcp.save',revision=settings['revision'],servers=[]);assert not blocked['ok'] and blocked['error']=='mcp_pending_turn_requires_resolution','unresolved pending blocks rebinding';assert blocked['data']==settings,'failed save must return actual unchanged settings for native UI'
  records=request('tools.list',chat='allowed');assert records['ok'],records
  if ptc:
   for chat,status in [('resource','completed'),('allowed','completed'),('denied','denied'),('unknown','unknown')]:
    outer,=request('tools.list',chat=chat,query='run_code')['data']['items']
    receipt,=request('tools.detail',chat=chat,id=outer['id'])['data']['subcalls']
    assert receipt['status']==status and receipt.get('grantID'),receipt
 finally:lib.dc_close(db)
server.shutdown();server.server_close();assert not errors,errors
print('PASS native MCP tool and resource schemas, exact approval, projection, denial and unknown/no replay'+(' inside PTC' if ptc else ' through the ordinary C loop'))
