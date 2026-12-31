#!/usr/bin/env python3
"""C chat projection/live durability with fixed loopback model data; no live account."""
import socketserver
import desktop_fixture_sqlite as fixture_sqlite
import ctypes as C, hashlib, http.server, importlib.util, json, pathlib, sqlite3, sys, tempfile, threading
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_messages',[P,S],P),('dc_read_view',[S,S],P),('dc_run_with_secret',[P,S,S,S,P,S],P)]:
 fn=getattr(lib,name);fn.argtypes=args;fn.restype=result
def enc(v):return json.dumps(v,ensure_ascii=False).encode()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def read(root,**kw):return value(lib.dc_read_view(str(root).encode(),enc(dict(op='chat.messages',**kw))))
with tempfile.TemporaryDirectory(prefix='dunlin-chat-projection-') as tmp:
 root=pathlib.Path(tmp);root.chmod(0o700);db=lib.dc_open(str(root).encode());assert db;assert lib.dc_add_chat(db,b'projection',b'Projection',str(root).encode())
 messages=[dict(role='user',content='Original input'),dict(role='assistant',content='Original answer',reasoning_content='Public plan')]
 with fixture_sqlite.connect(root/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='projection'",(json.dumps(dict(messages=messages)),))
 rows=value(lib.dc_messages(db,b'projection'));assert rows[1].get('reasoning')=='Public plan',('public reasoning missing from native chat DTO',rows)
 assert rows[1]['content']=='Original answer' and rows[1]['sourceHash']==hashlib.sha256(b'Original answer').hexdigest()
 assert read(root,chat='projection',through=0)['data']==rows[:1]
 for bound in [-1,True,'1',1.5,None,2**63]:assert not read(root,chat='projection',through=bound)['ok'],bound
 assert not read(root,chat='projection\x00other')['ok']
 assert read(root,chat='projection',through=1)['data']==rows
 assert read(root,chat='projection',through=100)['data']==rows
 mixed=[dict(role='assistant',content=None,reasoning_content='Public only'),dict(role='assistant',content=None,tool_calls=[]),dict(role='assistant',content='Valid answer',reasoning_content=42)]
 with fixture_sqlite.connect(root/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='projection'",(json.dumps(dict(messages=mixed)),))
 projected=read(root,chat='projection')['data'];assert [m['sequence'] for m in projected]==[0,2] and projected[0]['content']=='' and projected[0]['reasoning']=='Public only'
 assert projected[1]['reasoningUnavailable'] and 'reasoning' not in projected[1] and projected[1]['content']=='Valid answer'
 lib.dc_close(db)
 print('PASS original display/source hash plus public reasoning; typed canonical prefix cursor')
EV=C.CFUNCTYPE(None,P,S,S);AP=C.CFUNCTYPE(C.c_int,P,S,S);CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
spec=importlib.util.spec_from_file_location('protocol_fixtures',pathlib.Path(__file__).with_name('protocol_e2e.py'));fixtures=importlib.util.module_from_spec(spec);spec.loader.exec_module(fixtures)
requests=[];errors=[];events=[];commits=[];protocol='chat';stream=False;stage=0;current_root=None;current_chat=None
block_final=False;blocked=threading.Event();release=threading.Event()
overflow_at=0
cancel_on_receipt=False
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global stage
  try:
   request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append((protocol,request))
   auxiliary=b'DUNLIN_CONTEXT_CHECKPOINT_V1:' in enc(request)
   selected_stage=1 if stage==0 and not auxiliary else 2
   if not auxiliary:stage+=1
   if not auxiliary and stage==overflow_at:
    body=enc(dict(error=dict(code='context_length_exceeded',message='Owned fixture input too large')))
    self.send_response(400);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body);return
   if block_final and selected_stage==2:blocked.set();assert release.wait(10)
   if protocol=='chat':
    message=dict(role='assistant',content=None if selected_stage==1 else fixtures.TEXT,reasoning_content=fixtures.THINKING)
    if selected_stage==1:message['tool_calls']=[dict(id='read-fixture',type='function',function=dict(name='read_file',arguments='{"path":"observed.txt"}'))]
    final=dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if selected_stage==1 else 'stop')])
    if stream:
     delta=dict(message);delta.pop('role',None)
     # Chat streamed tool arrays carry an index; this is real protocol framing.
     if 'tool_calls' in delta:delta['tool_calls'][0]['index']=0
     body=b'data: '+enc(dict(choices=[dict(index=0,delta=delta,finish_reason=None)]))+b'\n\ndata: '+enc(dict(choices=[dict(index=0,delta={},finish_reason=final['choices'][0]['finish_reason'])]))+b'\n\ndata: [DONE]\n\n'
    else:body=enc(final)
   else:body=fixtures.response_payload(protocol,selected_stage,stream)
   self.send_response(200);self.send_header('Content-Type','text/event-stream' if stream and protocol!='ollama' else 'application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
  except BaseException as e:errors.append(repr(e));self.close_connection=True
@EV
def event(_,name,text):
 try:
  name=name.decode();text=text.decode();events.append((name,text))
  if name=='chat.commit':
   notice=json.loads(text);assert set(notice)=={'chat','run','through','settlesModel'};assert notice['chat']==current_chat and isinstance(notice['through'],int) and notice['through']>=0
   reply=read(current_root,chat=current_chat,through=notice['through']);assert reply['ok'],reply;rows=reply['data'];assert all(m['sequence']<=notice['through'] for m in rows)
   with fixture_sqlite.connect(current_root/'conversations.sqlite') as sql:saved=json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(current_chat,)).fetchone()[0])
   assert len(saved['messages'])>notice['through'];assert notice['settlesModel']==(saved['messages'][notice['through']]['role']=='assistant')
   commits.append((notice,rows))
 except BaseException as e:errors.append(repr(e))
@AP
def approval(*_):errors.append('unexpected approval in fixed read-only fixture');return 0
@CA
def cancelled(_):
 return int(cancel_on_receipt and bool(commits) and commits[-1][1][-1]['role']=='tool')

for name,args,result_type in [('json_tokener_parse',[S],P),('json_object_put',[P],C.c_int),
                              ('dc_context_text_tokens',[P],C.c_size_t),('dc_context_tool_tokens',[P],C.c_size_t)]:
 function=getattr(lib,name);function.argtypes=args;function.restype=result_type

def estimate(rows,measure):
 # 与 desktop_context.py 一致，通过同一测试库分配、计量和释放 JSON。
 node=lib.json_tokener_parse(enc(rows))
 assert node
 try:return measure(node)
 finally:lib.json_object_put(node)

def projection_cost(request,extra=()):
 # 使用协议转换前的工具目录。Responses 线上工具格式与计费所用的目录不同。
 tools=request['tools']
 assert tools and request['protocol']=='responses'
 rows=request['messages']+list(extra)
 assert all(isinstance(row.get('content'),str) and not row.get('tool_calls') for row in rows)
 return estimate(tools,lib.dc_context_tool_tokens)+estimate(rows,lib.dc_context_text_tokens)

hooks=Hooks(None,event,approval,cancelled)
class ThreadServer(socketserver.ThreadingMixIn,http.server.HTTPServer):daemon_threads=True
server=ThreadServer(('127.0.0.1',0),Model);thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
try:
 with tempfile.TemporaryDirectory(prefix='dunlin-chat-wire-') as tmp:
  root=pathlib.Path(tmp);root.chmod(0o700);current_root=root;work=root/'project';work.mkdir();(work/'observed.txt').write_text(fixtures.TEXT);db=lib.dc_open(str(root).encode());assert db
  def run(config,prompt):return value(lib.dc_run_with_secret(db,current_chat.encode(),enc(config),prompt.encode(),C.byref(hooks),b''))
  for protocol in ['chat','responses','anthropic','ollama','gemini']:
   for stream in [False,True]:
    current_chat=protocol+('-stream' if stream else '-json');assert lib.dc_add_chat(db,current_chat.encode(),current_chat.encode(),str(work).encode());stage=0;events.clear();commits.clear();requests.clear()
    config=dict(base_url=f'http://127.0.0.1:{server.server_port}/'+('api' if protocol=='ollama' else 'v1'),model='fixture',protocol=protocol,stream=stream,max_tokens=256,show_reasoning=True,desktop_tools='readOnly')
    result=run(config,'Read the owned fixture');assert result['status']=='completed',(protocol,stream,result,errors)
    rows=read(root,chat=current_chat)['data'];reasoning_rows=[m for m in rows if m['role']=='assistant'];assert len(reasoning_rows)==2,(protocol,rows);assert all(m.get('modelName')=='fixture' for m in reasoning_rows),(protocol,rows)
    assert all(m.get('reasoning')==fixtures.THINKING for m in reasoning_rows),(protocol,rows)
    assert all(m['reasoningKind']==('summary' if protocol=='responses' else 'reasoning') for m in reasoning_rows)
    assert len([m for m in rows if m['role']=='tool'])==1 and fixtures.TEXT in rows[-1]['content'];assert fixtures.OPAQUE not in json.dumps(rows)
    assert len([n for n,_ in commits if n['settlesModel']])==2,(protocol,commits)
    assert any(name in ['reasoning.delta','reasoning.summary'] and text==fixtures.THINKING for name,text in events),(protocol,events)
    assert all(a[0]['through']<b[0]['through'] for a,b in zip(commits,commits[1:]));first=list(rows)
    with fixture_sqlite.connect(root/'conversations.sqlite') as sql:canonical_before=json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(current_chat,)).fetchone()[0])['messages']
    if protocol in ['responses','anthropic','gemini']:assert fixtures.OPAQUE in json.dumps(canonical_before)
    with fixture_sqlite.connect(root/'conversations.sqlite') as sql:assert not any(fixtures.THINKING in row[0] for row in sql.execute('SELECT text FROM index_jobs WHERE chat=?',(current_chat,)))
    # Native display visibility is local UI state; its transport show_reasoning
    # stays true. Verify exact-profile continuation before separately exercising
    # the legacy C callback switch (which is a different frozen configuration).
    result=run(config,'Same frozen model configuration, local display may be hidden');assert result['status']=='completed',(protocol,result)
    if protocol in ['responses','anthropic','gemini']:assert fixtures.OPAQUE in json.dumps(requests[-1][1]),(protocol,requests[-1])
    if protocol=='chat':assert any(m.get('reasoning_content')==fixtures.THINKING for m in requests[-1][1]['messages'])
    events.clear();commits.clear();result=run(dict(config,show_reasoning=False),'Preserve context while reasoning display is hidden');assert result['status']=='completed',(protocol,result)
    assert not any(name.startswith('reasoning.') for name,_ in events);assert read(root,chat=current_chat)['data'][:len(first)]==first
    # Route change retains canonical original capsules but sends only portable history.
    old_protocol=protocol;old_stream=stream;protocol='chat';stream=False;stage=1;result=run(dict(config,protocol='chat',model='fixture-other',base_url=f'http://127.0.0.1:{server.server_port}/v1',stream=False,show_reasoning=False),'Switch model and retain original context');protocol=old_protocol;stream=old_stream
    assert result['status']=='completed',(protocol,result);assert all('reasoning_content' not in m for m in requests[-1][1]['messages']),('provider-specific reasoning field crossed to another model',requests[-1]);assert fixtures.OPAQUE not in json.dumps(requests[-1][1]);assert 'Read the owned fixture' in json.dumps(requests[-1][1]);assert read(root,chat=current_chat)['data'][:len(first)]==first;assert read(root,chat=current_chat)['data'][-1].get('modelName')=='fixture-other'
    with fixture_sqlite.connect(root/'conversations.sqlite') as sql:after=json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(current_chat,)).fetchone()[0])['messages']
    assert after[:len(canonical_before)]==canonical_before;assert not errors,errors
    print('PASS actual '+protocol+(' stream' if stream else ' JSON')+': public reasoning, live durable tool/answer commits, hidden reasoning toggle, private continuation and portable model switch')
  (work/'observed.txt').write_text('Owned receipt start. '+('Complete synthetic observation. '*340)+' Owned receipt end.')
  protocol='responses';stream=False
  prompt='Read the owned fixture while preserving earlier context.'
  projection_cases=[
   ('fixed-window',55,14000,.42),
   ('crossing',55,14000,.42),
   ('previous-compact',530,16384,.25),
   ('hard-limit',55,8000 if sys.platform=='darwin' else 6200,.95),
   ('cancelled',55,14000,.42),
  ]
  if sys.platform=='darwin':
   projection_cases.extend([('native-excerpt',55,8000,.95),('native-too-small',55,8000,.95)])
  for case,early_repeat,limit,threshold in projection_cases:
   current_chat='active-projection-'+case
   assert lib.dc_add_chat(db,current_chat.encode(),b'Active projection',str(work).encode())
   config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol=protocol,
               stream=False,max_tokens=256,desktop_tools='readOnly')
   stage=1
   for i in range(3):
    result=run(config,f'Prior owned input {i}. '+('Earlier sample words. '*early_repeat))
    assert result['status']=='completed',result
   # 最后一条种子请求还没有它的回复和本轮问题。先独立计量，再决定是否需要预留间距。
   seed=json.loads(next(data for name,data in reversed(events) if name=='model.request'))
   assert result['text']==fixtures.TEXT
   full=projection_cost(seed,[dict(role='assistant',content=result['text']),dict(role='user',content=prompt)])
   # 原硬上限必须在禁止恢复时拦住完整页。另以默认恢复策略分别测能放下和放不下摘录的窗口。
   if sys.platform=='darwin' and case=='hard-limit':
    config['desktop_context_recovery']=False
   if case=='native-too-small':
    limit=full*100//95+2+256+128
   stage=0;events.clear();commits.clear();requests.clear()
   policy=dict(modelLimit=limit,deploymentLimit=0,selectedLimit=limit,outputLimit=512,
               requestedOutput=256,reserve=128,strategy='semantic',automatic=True,
               threshold=threshold,retainTurns=1,summaryOutput=128)
   budget=limit-policy['requestedOutput']-policy['reserve']
   if case in ('crossing','cancelled'):
    # 固定窗口照常复验。另使跨线场景在首请求和约 2700 词元的回执之间触发。
    policy['threshold']=(full+1024)/budget
    assert .25<=policy['threshold']<=.95
   trigger=budget*policy['threshold']
   initial_compaction=full>=trigger
   print(f'Projection preflight {case}: input={full}, trigger={trigger:.2f}, hard={budget}, tools={len(seed["tools"])}',flush=True)
   cancel_on_receipt=case=='cancelled'
   try:
    result=run(dict(config,desktop_context=policy),prompt)
   finally:
    cancel_on_receipt=False
   assert not errors,errors
   phases=['auxiliary' if b'DUNLIN_CONTEXT_CHECKPOINT_V1:' in enc(req) else 'primary'
           for _,req in requests]
   primary=[req for (_,req),phase in zip(requests,phases) if phase=='primary']
   consistent=len(primary)<2 or primary[1]['input'][:len(primary[0]['input'])]==primary[0]['input']
   print(f'Active projection {case}: {phases}, same prefix={consistent}, terminal status {result["status"]}',flush=True)
   if case in ('hard-limit','native-too-small'):
    assert result['status']=='budget' and phases==['primary'],(result,phases)
   elif case=='cancelled':
    assert result['status']=='cancelled' and phases==['primary'],(result,phases)
   else:
    expected=['auxiliary','primary','primary'] if case=='previous-compact' else ['primary','primary']
    if case=='fixed-window' and initial_compaction:
     expected=['auxiliary','primary','primary']
    assert result['status']=='completed' and phases==expected and consistent,(result,phases,consistent)
    assert fixtures.OPAQUE in json.dumps(primary[1]['input'])
   assert phases.count('auxiliary')==int(initial_compaction)
   assert sum(name=='context.compacting' for name,_ in events)==int(initial_compaction)
   first=json.loads(next(data for name,data in events if name=='model.request'))
   if not initial_compaction:
    assert projection_cost(first)==full
    assert [row['content'] for row in first['messages'] if row['role']=='user']==[
        f'Prior owned input {i}. '+('Earlier sample words. '*early_repeat) for i in range(3)]+[prompt]
   with fixture_sqlite.connect(root/'conversations.sqlite') as sql:
    [(stage_name,receipt)]=sql.execute('SELECT stage,result FROM tool_records WHERE chat=?',(current_chat,))
   assert stage_name=='committed' and json.loads(receipt)['text']==(work/'observed.txt').read_text()
   if len(primary)==2:
    sent=[(item['call_id'],item['output']) for item in primary[1]['input'] if item.get('type')=='function_call_output']
    if case=='native-excerpt':
     assert len(sent)==1 and sent[0][0]=='call_read'
     page=json.loads(sent[0][1]);canonical=json.loads(receipt)
     text=canonical.pop('text').encode()
     assert page.pop('pageTextCompacted') is True
     head,tail=page.pop('headText').encode(),page.pop('tailText').encode()
     assert head and tail and text.startswith(head) and text.endswith(tail)
     assert page.pop('omittedBytes')==len(text)-len(head)-len(tail)>0
     quotes=page.pop('interiorQuotations')
     assert quotes and len({q['pageByte'] for q in quotes})==len(quotes)
     for q in quotes:
      offset,fragment=q['pageByte'],q['quote'].encode()
      assert fragment and len(head)<=offset and offset+len(fragment)<=len(text)-len(tail)
      assert text[offset:offset+len(fragment)]==fragment
     assert page==canonical and page['sha256']==hashlib.sha256(text).hexdigest()
     outgoing=[json.loads(data) for name,data in events if name=='model.request']
     assert len(outgoing)==2 and outgoing[1]['messages'][-1]['content']==sent[0][1]
     actual=estimate(outgoing[1]['messages'],lib.dc_context_text_tokens)+estimate(outgoing[1]['tools'],lib.dc_context_tool_tokens)
     assert full<actual<budget and sum(name=='context.compacted' for name,_ in events)==1
     print(f'PASS exact native excerpt, input={actual}, hard={budget}, quotes={len(quotes)}, local bytes={len(text)}',flush=True)
    else:
     assert sent==[('call_read',receipt)],'续接请求必须逐字保留唯一的已提交回执'
   # 只加回执就能证明越线，无需假设未计入的工具调用元数据大小。
   lower_bound=full+estimate([dict(role='tool',content=receipt)],lib.dc_context_text_tokens)
   if case in ('crossing','cancelled'):
    assert full<trigger<=lower_bound<budget,(full,trigger,lower_bound,budget)
   if case in ('hard-limit','native-excerpt','native-too-small'):
    assert full<trigger<budget<=lower_bound,(full,trigger,budget,lower_bound)
   print(f'PASS projection {case}: receipt lower bound={lower_bound}, one exact committed receipt',flush=True)
  for protocol in ('responses','anthropic','gemini'):
   stream=False;stage=0;overflow_at=2;events.clear();commits.clear();requests.clear()
   current_chat=protocol+'-private-overflow'
   assert lib.dc_add_chat(db,current_chat.encode(),b'Private overflow',str(work).encode())
   config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol=protocol,
               stream=False,max_tokens=256,desktop_tools='readOnly')
   result=run(config,'Read the owned fixture and summarize it')
   assert not errors,errors
   request_count=len(requests)
   assert request_count>=2
   sent=json.dumps(requests[1][1])
   assert all(text in sent for text in (fixtures.OPAQUE,'Owned receipt start.','Owned receipt end.'))
   with fixture_sqlite.connect(root/'conversations.sqlite') as sql:
    saved=json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(current_chat,)).fetchone()[0])
    [(stage_name,receipt)]=sql.execute('SELECT stage,result FROM tool_records WHERE chat=?',(current_chat,))
   assert stage_name=='committed' and json.loads(receipt)['text']==(work/'observed.txt').read_text()
   assert fixtures.OPAQUE in json.dumps(saved['messages'])
   assert [row['content'] for row in saved['messages'] if row['role']=='tool']==[receipt]
   print(f'Private {protocol} overflow: {request_count} requests; terminal status {result["status"]}',flush=True)
   assert request_count==2 and result['status']=='budget',(request_count,result)
   assert fixtures.OPAQUE not in json.dumps(read(root,chat=current_chat))
   assert any(name=='context.compaction_skipped' and '续接状态' in body for name,body in events)
   print(f'PASS active {protocol} continuation and exact paired receipt retained with no auxiliary or reduced request')
  (work/'observed.txt').write_text(fixtures.TEXT)
  overflow_at=0
  protocol='chat';stream=False;stage=0;events.clear();commits.clear();requests.clear();current_chat='live-prefix';assert lib.dc_add_chat(db,current_chat.encode(),b'Live prefix',str(work).encode());block_final=True;blocked.clear();release.clear();answers=[]
  config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',stream=False,show_reasoning=True,desktop_tools='readOnly')
  worker=threading.Thread(target=lambda:answers.append(run(config,'Read while final answer is blocked')));worker.start()
  try:
   assert blocked.wait(10);visible=read(root,chat=current_chat)['data'];assert any(m['role']=='tool' for m in visible) and visible[-1]['role']=='tool';assert len(commits)>=3
   notice=commits[0][0];assert read(root,chat=current_chat,through=notice['through'])['data']==commits[0][1]
  finally:release.set();worker.join(12);block_final=False
  assert not worker.is_alive() and answers[0]['status']=='completed';assert read(root,chat=current_chat,through=notice['through'])['data']==commits[0][1]
  print('PASS WAL prefix visible while model/writer run is blocked; old prefix remains identical after later commits')
  current_chat='commit-fault';stage=1;commits.clear();assert lib.dc_add_chat(db,current_chat.encode(),b'Fault',str(work).encode())
  with fixture_sqlite.connect(root/'conversations.sqlite') as sql:sql.execute("CREATE TRIGGER reject_answer BEFORE UPDATE OF state ON chats WHEN NEW.id='commit-fault' AND json_array_length(json_extract(NEW.state,'$.messages'))>1 BEGIN SELECT RAISE(ABORT,'owned final commit failure');END")
  result=run(config,'Do not claim a failed answer was committed');assert result['status']!='completed' and commits and not any(n['settlesModel'] for n,_ in commits),(result,commits)
  assert not any(m['role']=='assistant' for m in read(root,chat=current_chat)['data']);assert not errors,errors;lib.dc_close(db)
  print('PASS failed SQL answer commit emits no successful answer notification and no visible fabricated answer')
finally:server.shutdown();server.server_close();thread.join(2)
