#!/usr/bin/env python3
"""Real C request projector + summary protocol fixture; canonical history remains whole.
This checks projection/cache/budget contracts, not real-model summary fidelity.
"""
import ctypes as C,hashlib,json,pathlib,tempfile,sys,sqlite3,threading,http.server,socketserver
from desktop_fixture_sqlite import connect as fixture_connection, isolated_sqlite as sqlite3
lib=C.CDLL(sys.argv[1]);P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_workspace_request',[P,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_messages',[P,S],P),('dc_run',[P,S,S,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
requests=[];summaries=[];wire=[] if len(sys.argv)>2 else None
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*a):pass
 def do_POST(self):
  raw=self.rfile.read(int(self.headers['Content-Length']))
  if wire is not None:wire.append(raw)
  req=json.loads(raw);requests.append(req);last=req['messages'][-1]['content']
  if last in ('read fixture','read reference fixture') and req['messages'][-1]['role']=='user':
   path='clip.txt' if last=='read fixture' else 'reference-trigger.txt'
   choice={'role':'assistant','content':None,'tool_calls':[{'id':'read-only','type':'function','function':{'name':'read_file','arguments':json.dumps({'path':path})}}]}
   body=json.dumps({'choices':[{'index':0,'message':choice,'finish_reason':'tool_calls'}]}).encode();self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body);return
  if last.startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
   summaries.append(req)
   if getattr(self.server,'reject_summary',False):self.send_error(503);return
   answer='Confirmed constraints: NEVER auto-upgrade Node. Preserve sentinel.c. Earlier verified tool outcomes only; pending work remains pending.'
  else:answer='fixture response from '+req['model']
  body=json.dumps({'choices':[{'index':0,'message':{'role':'assistant','content':answer},'finish_reason':'stop'}]}).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
class ThreadedHTTPServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=ThreadedHTTPServer(('127.0.0.1',0),Model);threading.Thread(target=server.serve_forever,daemon=True).start()
def val(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def checkpoint_admission(root, baseline):
 # Raise cancellation after the proposal returned, independently of transport timing.
 callback = C.CFUNCTYPE(None,P,S,S)
 cancelled = C.CFUNCTYPE(C.c_int,P)
 class Hooks(C.Structure):
  _fields_=[('user',P),('event',callback),('approve',P),('cancelled',cancelled)]
 state=root/'state';state.mkdir(mode=0o700)
 work=root/'work';work.mkdir()
 db=lib.dc_open(str(state).encode());assert db
 sql=sqlite3.connect(state/'conversations.sqlite')
 config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',
             protocol='chat',stream=False,desktop_tools='noTools',max_tokens=128)
 policy=dict(modelLimit=4096,deploymentLimit=0,selectedLimit=4096,outputLimit=512,
             requestedOutput=128,reserve=128,strategy='semantic',automatic=True,
             threshold=.25,retainTurns=2,summaryOutput=128)
 seed=dict(config,desktop_context=dict(policy,automatic=False))
 active=dict(config,desktop_context=policy)

 def send(chat,text,settings,hooks=None):
  return val(lib.dc_run(db,chat.encode(),json.dumps(settings).encode(),text.encode(),hooks))

 try:
  for case in ('control','cancel','write-failure'):
   chat='admission-'+case
   assert lib.dc_add_chat(db,chat.encode(),chat.encode(),str(work).encode())
   for i in range(4):
    text=f'Turn {i}. Only after approval use 审阅-{i}. '+('older context '*130)
    assert send(chat,text,seed)['status']=='completed'
   canonical=val(lib.dc_messages(db,chat.encode()))
   assert len(canonical)==8
   if case=='write-failure':
    sql.executescript("""
      CREATE TRIGGER fixture_reject_checkpoint BEFORE INSERT ON compaction_records
      WHEN NEW.chat='admission-write-failure' AND NEW.status='committed'
       AND EXISTS(SELECT 1 FROM compact_sources WHERE chat=NEW.chat AND source_hash=NEW.source_hash)
      BEGIN SELECT RAISE(ABORT,'fixture rejected checkpoint after source writes'); END;
    """)

   stop=False
   seen=[]

   @callback
   def on_event(_,name,body):
    nonlocal stop
    if name==b'context.model.metrics' and case=='cancel':
     stop=True
    if name in (b'context.model.end',b'context.compacted',b'context.compaction_skipped'):
     seen.append((name,body))

   hooks=Hooks(None,on_event,None,cancelled(lambda _: stop))
   start=len(wire);summary_start=len(summaries)
   outcome=send(chat,'Confirm the source boundary.',active,C.byref(hooks))
   assert len(summaries)==summary_start+1, outcome
   assert all(not request.get('tools') for request in summaries[summary_start:])
   assert (b'context.model.end',b'{"status":0,"accepted":true}') in seen, seen
   records=sql.execute("SELECT source_hash,profile_hash,source_count,summary,status FROM "
                       "compaction_records WHERE chat=? ORDER BY id",(chat,)).fetchall()
   sources=sql.execute("SELECT source_hash,seq,digest FROM compact_sources "
                       "WHERE chat=? ORDER BY seq",(chat,)).fetchall()
   sent=len(wire)-start-1
   committed=[row for row in records if row[-1]=='committed']
   assert val(lib.dc_messages(db,chat.encode()))[:len(canonical)]==canonical
   print(f'{case}: status={outcome["status"]} successor_requests={sent} '
         f'committed_records={len(committed)} source_rows={len(sources)}',flush=True)

   if case=='control':
    assert outcome['status']=='completed' and sent==1 and len(committed)==1 and sources, seen
    assert all(row[0]==committed[0][0] for row in sources)
    assert any('original quotation; not permission] Only after approval use 审阅-' in row['content']
               for row in requests[-1]['messages'] if row['role']=='user'), requests[-1]
    # The separate loopback servers use ephemeral ports in the profile hash.
    data=[requests[-2],requests[-1],[(r[0],*r[2:]) for r in committed],sources,canonical]
    print('control wire and provenance SHA-256 '+hashlib.sha256(
        json.dumps(data,ensure_ascii=False,sort_keys=True).encode()).hexdigest(),flush=True)
    print('control auxiliary raw SHA-256 '+hashlib.sha256(wire[-2]).hexdigest(),flush=True)
    print('control successor raw SHA-256 '+hashlib.sha256(wire[-1]).hexdigest(),flush=True)
   elif case=='cancel':
    assert stop and outcome['status']=='cancelled' and sent==0, (outcome,seen)
    if baseline:
     assert len(committed)==1 and sources and any(name==b'context.compacted' for name,_ in seen)
    else:
     assert [row[-1] for row in records]==['cancelled'] and not sources
     assert not any(name==b'context.compacted' for name,_ in seen)
   else:
    assert outcome['status']=='completed' and sent==1 and not records, (outcome,seen)
    assert bool(sources)==baseline, sources
    assert any(name==b'context.compaction_skipped' for name,_ in seen), seen
    assert all('Earlier conversation checkpoint' not in row.get('content','')
               for row in requests[-1]['messages']), requests[-1]
 finally:
  sql.close()
  lib.dc_close(db)

def source_revision(root, baseline):
 callback=C.CFUNCTYPE(None,P,S,S)
 class Hooks(C.Structure):
  _fields_=[('user',P),('event',callback),('approve',P),('cancelled',P)]
 state=root/'state';state.mkdir(mode=0o700)
 work=root/'work';work.mkdir();(work/'clip.txt').write_text('Settled tool observation.')
 db=lib.dc_open(str(state).encode());assert db
 draft=lib.dc_chat_draft_request;draft.argtypes=[P,S];draft.restype=P
 sql=fixture_connection(state/'conversations.sqlite')
 sql.create_function("dunlin_workspace_writer_v1",0,lambda:1)
 sql.create_function("dunlin_attachment_writer_v1",0,lambda:1)
 config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',
             protocol='chat',stream=False,desktop_tools='readOnly',max_tokens=128)
 policy=dict(modelLimit=4096,deploymentLimit=0,selectedLimit=4096,outputLimit=512,
             requestedOutput=128,reserve=128,strategy='semantic',automatic=True,
             threshold=.25,retainTurns=2,summaryOutput=128)
 def send(chat,text,settings,hooks=None):
  return val(lib.dc_run(db,chat.encode(),json.dumps(settings).encode(),text.encode(),hooks))

 try:
  assert lib.dc_add_chat(db,b'revision-other',b'Other chat',str(work).encode())
  for case in ('draft','receipt','binding','inside'):
   chat='revision-'+case
   assert lib.dc_add_chat(db,chat.encode(),chat.encode(),str(work).encode())
   assert send(chat,'read fixture',config)['status']=='completed'
   for i in range(4):
    seeded=send(chat,f'Old question {i}. '+('older context '*130),config)
    assert seeded['status']=='completed',seeded
   revision,=sql.execute('SELECT revision FROM chat_workspace_bindings WHERE chat=?',(chat,)).fetchone()
   if case=='inside':
    sql.executescript("""
      CREATE TRIGGER fixture_rebind_during_checkpoint AFTER INSERT ON compaction_records
      WHEN NEW.chat='revision-inside' AND NEW.status='committed'
      BEGIN UPDATE chat_workspace_bindings SET revision=revision+1 WHERE chat=NEW.chat; END;
    """)
   observed=[]
   later='Newer durable tool observation, supplied by the fixture writer.'

   @callback
   def change(_,name,_body):
    if name!=b'context.model.metrics':
     return
    if case=='draft':
     for target in (chat,'revision-other'):
      body=json.dumps(dict(op='chats.update',id=target,field='draft',value='Independent pending draft.'))
      observed.append(val(draft(db,body.encode()))['ok'])
     body=json.dumps(dict(op='chat.followups.enqueue',chat=chat,
                          id='00000000-0000-4000-8000-000000000042',text='Queued while summary waits.'))
     observed.append(val(draft(db,body.encode()))['ok'])
    else:
     raw,=sql.execute('SELECT state FROM chats WHERE id=?',(chat,)).fetchone()
     if case=='receipt':
      latest=json.loads(raw)
      receipt=next(row for row in latest['messages'] if row.get('tool_call_id')=='read-only')
      receipt['content']=later
      raw=json.dumps(latest,ensure_ascii=False)
      sql.execute('UPDATE chats SET state=? WHERE id=?',(raw,chat))
     elif case=='binding':
      sql.execute('UPDATE chat_workspace_bindings SET revision=revision+1 WHERE chat=?',(chat,))
     sql.commit()
     observed.append(raw)

   hooks=Hooks(None,change,None,None)
   start=len(requests)
   result=send(chat,'Confirm the source boundary.',dict(config,desktop_tools='noTools',desktop_context=policy),C.byref(hooks))
   successor=len(requests)-start-1
   count,=sql.execute("SELECT count(*) FROM compaction_records WHERE chat=? AND status='committed'",(chat,)).fetchone()
   sources,=sql.execute('SELECT count(*) FROM compact_sources WHERE chat=?',(chat,)).fetchone()
   print(f'{case}: {result["status"]}, successor_requests={successor}, committed={count}, sources={sources}',flush=True)
   if case=='draft':
    assert observed==[True,True,True] and result['status']=='completed' and successor==count==1 and sources,result
    assert val(draft(db,json.dumps(dict(op='chat.followups.list',chat=chat)).encode()))['data']['count']==1
   else:
    saved,=sql.execute('SELECT state FROM chats WHERE id=?',(chat,)).fetchone()
    assert len(observed)==1
    if baseline:
     assert result['status']=='completed' and successor==count==1 and sources and saved!=observed[0],result
    else:
     assert result['status']=='busy' and successor==count==sources==0 and saved==observed[0],result
     assert not result.get('retryRun'),result
   after_revision,=sql.execute('SELECT revision FROM chat_workspace_bindings WHERE chat=?',(chat,)).fetchone()
   assert after_revision==revision+(case=='binding' or (case=='inside' and baseline))
 finally:
  sql.close()
  lib.dc_close(db)

if len(sys.argv)>2 and sys.argv[2].startswith('--source-revision'):
 assert sys.argv[2] in ('--source-revision','--source-revision-baseline')
 with tempfile.TemporaryDirectory(prefix='dunlin-context-revision-') as td:
  source_revision(pathlib.Path(td),sys.argv[2].endswith('-baseline'))
 raise SystemExit(0)

if len(sys.argv)>2:
 assert sys.argv[2] in ('--checkpoint-admission','--checkpoint-admission-baseline')
 with tempfile.TemporaryDirectory(prefix='dunlin-checkpoint-admission-') as td:
  checkpoint_admission(pathlib.Path(td),sys.argv[2].endswith('-baseline'))
 raise SystemExit(0)

with tempfile.TemporaryDirectory(prefix='dunlin-context-') as td:
 root=pathlib.Path(td);private=root/'state';private.mkdir(mode=0o700);work=root/'work';work.mkdir();db=lib.dc_open(str(private).encode());assert db
 assert lib.dc_add_chat(db,b'chat',b'context test',str(work).encode())
 policy={'modelLimit':4096,'deploymentLimit':0,'selectedLimit':4096,'outputLimit':512,'requestedOutput':128,'reserve':128,'strategy':'semantic','automatic':True,'threshold':.6,'retainTurns':2,'summaryOutput':128}
 def run(text,model='A',strategy='semantic',automatic=True,chat='chat',thinking=False):
  context=dict(policy,strategy=strategy,automatic=automatic)
  cfg=json.dumps({'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':model,'protocol':'chat','stream':False,'max_tokens':128,'desktop_tools':'noTools','desktop_context':context,
    'enable_thinking':thinking,'omlx_chat_template':'owned-context-template'}).encode()
  return val(lib.dc_run(db,chat.encode(),cfg,text.encode(),None))
 assert lib.dc_add_chat(db,b'clip',b'clip',str(work).encode())
 content='head '+('字'*8200)+' end';(work/'clip.txt').write_text(content)
 clip_policy=dict(policy,modelLimit=65536,selectedLimit=65536,shortenToolOutput=True)
 clip_cfg=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='clip',protocol='chat',stream=False,max_tokens=128,desktop_context=clip_policy)
 def clip(prompt):
  out=val(lib.dc_run(db,b'clip',json.dumps(clip_cfg).encode(),prompt.encode(),None));assert out['status']=='completed',out
  return next(m['content'] for m in requests[-1]['messages'] if m['role']=='tool')
 assert content in clip('read fixture')
 clipped=clip('inspect past result');assert content not in clipped and '[... tool result middle pruned ...]' in clipped and 'head ' in clipped and ' end' in clipped and len(clipped) < len(content)
 canonical=val(lib.dc_messages(db,b'clip'));assert any(m.get('role')=='tool' and m.get('content')==content for m in canonical),'request-copy pruning mutated canonical tool result'
 clip_policy['shortenToolOutput']=False
 assert content in clip('restore full result')
 print('PASS completed tool output shortened only in request, UTF-8 ends intact, current tool chain exact and original restored')
 # Restore a durable post context in the same tool slot that Compact uses.
 # The producing callback and checkpoint recovery are exercised by agent_contracts.
 def restore_context(fragment):
  parts=[dict(type='text',text='first segment'),dict(type='text',text=fragment)]
  sql=fixture_connection(private/'conversations.sqlite')
  try:
   state=json.loads(sql.execute("SELECT state FROM chats WHERE id='clip'").fetchone()[0])
   pair=next(m for m in state['messages'] if m.get('tool_call_id')=='read-only')
   pair['_dunlin_tool_contexts']=[parts]
   sql.execute("UPDATE chats SET state=? WHERE id='clip'",(json.dumps(state),))
   sql.commit()
  finally:sql.close()
  return parts
 # Keep the Desktop and fixture SQLite builds from holding the WAL concurrently.
 lib.dc_close(db)
 parts=restore_context('第二段')
 db=lib.dc_open(str(private).encode());assert db
 assert content in clip('restore context as typed parts')
 sent=requests[-1]['messages']
 pair=next(i for i,m in enumerate(sent) if m.get('tool_call_id')=='read-only')
 carrier=sent[pair+1]
 assert carrier['role']=='user' and '_dunlin_tool_context' not in carrier
 assert json.loads(carrier['content'][0]['text'])==dict(source='tool-extension',trust='untrusted',toolCall='read-only')
 assert carrier['content'][1:]==parts
 assert not any('_dunlin_tool_contexts' in row for row in sent)
 # Stay below Compact's 16 KiB tool ceiling while exceeding the selected
 # desktop token budget together with the retained message and tool result.
 lib.dc_close(db)
 restore_context('a'*14000)
 db=lib.dc_open(str(private).encode());assert db
 clip_policy.update(modelLimit=4096,selectedLimit=4096,automatic=False)
 before=len(requests)
 result=val(lib.dc_run(db,b'clip',json.dumps(clip_cfg).encode(),b'bounded input',None))
 assert result['status']=='budget' and '上下文已超过所设预算' in result['text'] and len(requests)==before,result
 print('PASS recovered typed context reached the Chat request in order and counts against the desktop budget')
 # Use real attachment admission and a real read receipt, then reopen the
 # durable post result with the same reference shape used by Compact.
 lib.dc_attachment_stage.argtypes=[P,S,S,S,S,C.c_int,P,C.c_size_t]
 lib.dc_attachment_stage.restype=P
 lib.dc_run_message_with_secret.argtypes=[P,S,S,S,P,S,S,C.POINTER(C.c_int)]
 lib.dc_run_message_with_secret.restype=P
 file_cfg=dict(clip_cfg,desktop_tools='readOnly',desktop_context=dict(policy,modelLimit=65536,selectedLimit=65536))
 def attach_file(chat, body, format=2):
  draft=val(lib.dc_attachment_stage(db,chat,None,b'source.txt',b'file',format,body,len(body)))
  assert draft['ok'],draft
  ident=draft['data']['id']
  committed=C.c_int()
  result=val(lib.dc_run_message_with_secret(db,chat,json.dumps(file_cfg).encode(),b'store exact source',
      None,b'',ident.encode(),C.byref(committed)))
  assert result['status']=='completed' and committed.value,result
  return ident
 def write_reference(ident,sequence,chat='file-ref'):
  blocks=[dict(type='text',text='before file'),dict(type='file',attachment=dict(id=ident,sequence=sequence)),
          dict(type='text',text='after file')]
  sql=fixture_connection(private/'conversations.sqlite')
  try:
   sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
   state=json.loads(sql.execute("SELECT state FROM chats WHERE id=?",(chat,)).fetchone()[0])
   pair=next(m for m in state['messages'] if m.get('tool_call_id')=='read-only')
   pair['_dunlin_tool_contexts']=[blocks]
   sql.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(state),chat))
   sql.commit()
  finally:sql.close()
 (work/'reference-trigger.txt').write_text('owned receipt trigger')
 for chat in (b'file-ref',b'file-control',b'file-tight',b'foreign-ref'):
  assert lib.dc_add_chat(db,chat,chat,str(work).encode())
 exact='Verbatim line 一\r\nSecond line\r\n'.encode()+b'x'*8200
 ident=attach_file(b'file-ref',exact)
 control_ident=attach_file(b'file-control',exact)
 tight_ident=attach_file(b'file-tight',exact)
 other=attach_file(b'foreign-ref',b'private in other chat')
 def file_run(prompt, chat=b'file-ref'):
  return val(lib.dc_run(db,chat,json.dumps(file_cfg).encode(),prompt,None))
 # Keep the two histories equivalent. The extra quotation, rather than
 # another turn or the large clipping fixture, must exhaust this budget.
 baseline_requests=[]
 for chat in (b'file-ref',b'file-control',b'file-tight'):
  before=len(requests)
  assert file_run(b'read reference fixture',chat)['status']=='completed'
  assert len(requests)==before+2
  baseline_requests.append(requests[before:])
 reference_requests,control_requests,tight_requests=map(json.dumps,baseline_requests)
 assert len(ident)==len(control_ident) and ident!=control_ident
 assert reference_requests.count(ident)==control_requests.count(control_ident)==2
 assert reference_requests==control_requests.replace(control_ident,ident)
 assert len(tight_ident)==len(control_ident) and tight_ident!=control_ident
 assert tight_requests==control_requests.replace(control_ident,tight_ident)
 full_context=file_cfg['desktop_context']
 # Derive the strict boundary from the observed control request, including
 # the schemas that are actually enabled. This keeps the quotation as the
 # only difference even when the shipped system prompt or schemas change.
 for name,args,result_type in [('json_tokener_parse',[S],P),('json_object_put',[P],C.c_int),
   ('dc_context_text_tokens',[P],C.c_size_t),('dc_context_tool_tokens',[P],C.c_size_t)]:
  function=getattr(lib,name);function.argtypes=args;function.restype=result_type
 def estimate(value,measure):
  node=lib.json_tokener_parse(json.dumps(value,ensure_ascii=False,separators=(',',':')).encode())
  assert node
  try:return measure(node)
  finally:lib.json_object_put(node)
 request=baseline_requests[1][-1]
 prompt=b'check quote budget'
 messages=request['messages']+[
  dict(role='assistant',content='fixture response from '+request['model']),
  dict(role='user',content=prompt.decode())]
 exact_control=estimate(messages,lib.dc_context_text_tokens)+estimate(request['tools'],lib.dc_context_tool_tokens)
 exact_window=exact_control+full_context['requestedOutput']+full_context['reserve']
 file_cfg['desktop_context']=dict(full_context,modelLimit=exact_window,selectedLimit=exact_window,automatic=False)
 before=len(requests)
 tight=file_run(prompt,b'file-tight')
 assert tight['status']=='budget' and len(requests)==before,tight
 first_fitting=exact_window+1
 file_cfg['desktop_context']=dict(full_context,modelLimit=first_fitting,selectedLimit=first_fitting,automatic=False)
 before=len(requests)
 control=file_run(prompt,b'file-control')
 assert control['status']=='completed' and len(requests)==before+1,control
 write_reference(ident,0)
 lib.dc_close(db)
 db=lib.dc_open(str(private).encode());assert db
 before=len(requests)
 budget_result=file_run(prompt)
 assert budget_result['status']=='budget' and '上下文已超过所设预算' in budget_result['text'] and len(requests)==before,budget_result
 print(f'PASS strict control boundary {exact_window}/{first_fitting}; identical fitting window and prompt reject the extra durable quotation before transport')
 file_cfg['desktop_context']=full_context
 result=file_run(b'restore referenced source')
 assert result['status']=='completed',result
 sent=requests[-1]['messages']
 pair=next(i for i,m in enumerate(sent) if m.get('tool_call_id')=='read-only')
 parts=sent[pair+1]['content']
 assert parts[1]==dict(type='text',text='before file') and parts[3]==dict(type='text',text='after file')
 document=json.loads(parts[2]['text'])
 assert document['quotedText'].encode()==exact and document['name']=='source.txt'
 assert 'id' not in document and 'sequence' not in document
 future=attach_file(b'file-ref',b'this source was attached later')
 source=next(m['attachment'] for m in val(lib.dc_messages(db,b'file-ref')) if m.get('attachment',{}).get('id')==future)
 for bad_id,bad_seq in ((other,0),(future,source['sequence']),(ident,9999)):
  write_reference(bad_id,bad_seq)
  before=len(requests)
  unavailable=file_run(b'unavailable source')
  assert '工具附加文件无法' in unavailable['text'] and len(requests)==before,unavailable
 write_reference(ident,0)
 with sqlite3.connect(private/'conversations.sqlite') as sql:
  sql.execute("UPDATE attachment_resources SET data=? WHERE sha=(SELECT sha FROM attachment_messages WHERE owner='file-ref' AND seq=0)",
              (b'z'*len(exact),))
 before=len(requests)
 assert file_run(b'corrupted source')['status']!='completed' and len(requests)==before
 print('PASS committed file reference resolves after reopen, retains exact CRLF, and refuses foreign or unbound sources before dispatch')
 # Binary bytes stay within the local read API. The provider receives an
 # attributed metadata block at the file reference's original position.
 from base64 import b64decode
 assert lib.dc_add_chat(db,b'binary-ref',b'binary-ref',str(work).encode())
 raw=b'\x00\xff\x07\x80binary resource'
 binary=attach_file(b'binary-ref',raw,3)
 backups=list((private/'Backups').glob('before-chat-attachments-v2-*.sqlite'))
 assert len(backups)==1
 with sqlite3.connect(backups[0]) as snapshot:
  assert snapshot.execute('PRAGMA integrity_check').fetchone()[0]=='ok'
  assert not snapshot.execute("SELECT 1 FROM sqlite_master WHERE name='attachment_binary_schema'").fetchone()
 assert file_run(b'read fixture',b'binary-ref')['status']=='completed'
 write_reference(binary,0,'binary-ref')
 lib.dc_close(db)
 db=lib.dc_open(str(private).encode());assert db
 assert file_run(b'restore binary resource',b'binary-ref')['status']=='completed'
 sent=requests[-1]['messages']
 pair=next(i for i,m in enumerate(sent) if m.get('tool_call_id')=='read-only')
 parts=sent[pair+1]['content']
 assert parts[1]['text']=='before file' and parts[3]['text']=='after file'
 assert json.loads(parts[2]['text'])==dict(name='source.txt',source='tool-attachment',trust='untrusted',
      bytes=len(raw),mime='application/octet-stream',handle=binary)
 assert 'data:application/octet-stream' not in json.dumps(sent)
 assert raw not in json.dumps(sent).encode()
 attachment=val(lib.dc_messages(db,b'binary-ref'))[0]['attachment']
 lib.dc_read_view.argtypes=[S,S]
 lib.dc_read_view.restype=P
 request=dict(op='attachments.read',chat='binary-ref',sequence=0,canonicalHash=attachment['canonicalHash'])
 reply=val(lib.dc_read_view(str(private).encode(),json.dumps(request).encode()))
 assert reply['ok'] and b64decode(reply['data']['dataURL'].split(',',1)[1])==raw
 request['chat']='foreign-ref'
 assert not val(lib.dc_read_view(str(private).encode(),json.dumps(request).encode()))['ok']
 print('PASS binary store upgrades with a backup, survives reopen, reads exact scoped bytes locally and dispatches metadata only')
 # A 4096-token window is no longer a 4096-byte window. A single
 # indivisible current request beyond the token cap still stops honestly.
 assert lib.dc_add_chat(db,b'tiny',b'tiny context',str(work).encode())
 assert run('A retained message.',chat='tiny')['status']=='completed'
 before_tiny=val(lib.dc_messages(db,b'tiny'));before=len(requests)
 result=run('x'*17000,chat='tiny')
 assert result['status']=='budget' and len(requests)==before,result
 after_tiny=val(lib.dc_messages(db,b'tiny'));assert after_tiny[:len(before_tiny)]==before_tiny
 print('PASS undersized effective-prompt plus retained-turn window stops honestly without discarding canonical history')
 policy.update(modelLimit=4096,selectedLimit=4096,threshold=.25)
 summary_start=len(summaries)
 originals=[]
 for i in range(10):
  text=f'User turn {i}: NEVER auto-upgrade Node; keep sentinel.c. '+('bounded-fixture-text '*60);originals.append(text);r=run(text);assert r['status']=='completed',r
 assert len(summaries)>summary_start,'threshold should prepare derived checkpoint'
 summary_requests=summaries[summary_start:]
 def provider_options(req):
  return req.get('enable_thinking'),req.get('chat_template_kwargs')
 expected_options=False,{'chat_template':'owned-context-template'}
 assert provider_options(requests[-1])==expected_options,'main request lost explicit provider options'
 assert all(provider_options(req)==expected_options for req in summary_requests), 'summary request lost explicit provider options'
 print('PASS ordinary and semantic summary requests carry the explicit provider thinking switch and template')
 assert any(any(m.get('content','').startswith('Prior derived checkpoint;') for m in req['messages']) for req in summaries[summary_start:]),'later summary should reuse validated earlier checkpoint'
 messages=val(lib.dc_messages(db,b'chat'));assert len(messages)==20;assert [m['content'] for m in messages if m['role']=='user']==originals;assert not any('DUNLIN_CONTEXT_CHECKPOINT_V1' in m['content'] for m in messages)
 for req in requests:
  assert all('_dunlin_profile' not in m and '_dunlin_display' not in m for m in req['messages'])
 sql=sqlite3.connect(private/'conversations.sqlite');rows=sql.execute("SELECT source_count,before_bytes,after_bytes,measure_kind FROM compaction_records WHERE status='committed'").fetchall();assert rows and all(r[1]>r[2] and r[3]=='utf8-byte-estimate' for r in rows)
 print('PASS bounded model-backed summary view; incremental source-validated cache; original user/assistant messages retained')
 # A newer checkpoint request can fail despite a valid committed prefix.
 # Confirm the actual main request still compacts that exact prefix and
 # carries every newer turn, including the newest user input, verbatim.
 prior=val(lib.dc_messages(db,b'chat'))
 server.reject_summary=True
 retry_input='Resume with a failed incremental summary'
 assert run(retry_input)['status']=='completed'
 server.reject_summary=False
 checkpoint_view=requests[-1]['messages']
 user_view=[m['content'] for m in checkpoint_view if m['role']=='user']
 assert user_view[0].startswith('Earlier conversation checkpoint (derived') and 'NEVER auto-upgrade Node' in user_view[0]
 assert user_view[-3:]==originals[-2:]+[retry_input] and originals[0] not in user_view
 assert val(lib.dc_messages(db,b'chat'))[:len(prior)]==prior
 print('PASS failed incremental summary reuses an exact committed prefix and preserves the newer suffix')
 policy.update(modelLimit=1800,selectedLimit=1800)
 n=len(summaries);prior=len(messages);r=run('switch to B under strict budget','B');assert r['status']=='budget' and '摘要输入超过' in r['text'];assert len(val(lib.dc_messages(db,b'chat')))>=prior
 r=run('continue B with explicit recent policy','B','recent');assert r['status']=='completed',r;assert len(summaries)==n
 assert any('Earlier complete turns were excluded' in m.get('content','') for m in requests[-1]['messages'])
 print('PASS smaller target cannot silently clear history; explicit local recent policy uses zero summary calls')
 before=len(requests);r=run('x'*(4*policy['selectedLimit']+1),'B','recent');assert r['status']!='completed';assert len(requests)==before
 print('PASS oversized current turn is not split or silently omitted')
 # Invalid explicit limits fail before any network call and preserve canonical text.
 bad=dict(policy,selectedLimit=99999);cfg=json.dumps({'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':'A','protocol':'chat','desktop_tools':'noTools','desktop_context':bad}).encode();before=len(requests)
 r=val(lib.dc_run(db,b'chat',cfg,b'invalid window',None));assert r['status']=='failed' and len(requests)==before
 bad=dict(policy,modelLimit=-1);cfg=json.dumps({'base_url':f'http://127.0.0.1:{server.server_port}/v1','model':'A','protocol':'chat','desktop_tools':'noTools','desktop_context':bad}).encode();assert val(lib.dc_run(db,b'chat',cfg,b'negative capability',None))['status']=='failed'
 sql.close();lib.dc_close(db);db=lib.dc_open(str(private).encode());assert db
 rec=val(lib.dc_workspace_request(db,b'{"op":"context.records","chat":"chat"}'));assert rec['ok'] and rec['data']
 row=next(r for r in rec['data'] if r['status']=='committed')
 def record(chat):
  return val(lib.dc_workspace_request(db,json.dumps({'op':'context.record','chat':chat,'id':row['id']}).encode()))
 assert record('chat')['data'] and not record('another-chat')['ok']

 segments=val(lib.dc_workspace_request(db,b'{"op":"trace.segments","chat":"chat"}'))['data']['items'];observed=[]
 for segment in segments:
  query=json.dumps({'op':'trace.export','chat':'chat','segment':segment['id']}).encode();observed.extend(val(lib.dc_workspace_request(db,query))['data']['items'])
 assert sum(e['kind']=='context.model.request' for e in observed)==len(summaries)-summary_start
 assert any(e['kind']=='context.model.metrics' for e in observed) and any(e['kind']=='context.model.end' and e['body']['accepted'] for e in observed)
 assert lib.dc_add_chat(db,b'thinking',b'proactive summary thinking test',str(work).encode())
 policy.update(modelLimit=4096,selectedLimit=4096)
 new_requests=len(requests)
 for i in range(10):
  result=run(f'Thinking turn {i}: keep all original instructions. '+('bounded-fixture-text '*60),chat='thinking',thinking=True)
  assert result['status']=='completed',result
 staged=requests[new_requests:]
 assert len(staged)>10
 for req in staged:
  summary=req['messages'][-1]['content'].startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:')
  assert provider_options(req)==(not summary,{'chat_template':'owned-context-template'})
 assert len(val(lib.dc_messages(db,b'thinking')))==20
 print('PASS proactive Checkpoint uses bounded thinking while primary turns keep their thinking choice')
 lib.dc_close(db)
 print('PASS invalid bounds/negative capability reject; derived records survive restart')
 print('PASS each actual summary model call is recorded as an auxiliary attempt with metrics and outcome')
server.shutdown();server.server_close()
