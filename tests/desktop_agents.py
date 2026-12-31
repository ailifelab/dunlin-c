#!/usr/bin/env python3
"""Actual C task execution, canonical inbox commit and tool effects against owned HTTP fixture."""
import ctypes as C, pathlib, json, sys, tempfile, threading, http.server, hashlib, socketserver, os, subprocess
import desktop_fixture_sqlite as fixture_sqlite
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for name,args,out in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_workspace_request',[P,S],P),('dc_agent_execute',[P,S,S,S,P],P),('dc_run_message_with_secret',[P,S,S,S,P,S,S,C.POINTER(C.c_int)],P),('dc_messages',[P,S],P),('dc_delete_chat',[P,S],C.c_int)]:
 f=getattr(lib,name);f.argtypes=args;f.restype=out
lib.dc_run.argtypes=[P,S,S,S,P];lib.dc_run.restype=P
lib.dc_open_agent_worker.argtypes=[P];lib.dc_open_agent_worker.restype=P
lib.dc_agent_mail_request.argtypes=[P,S];lib.dc_agent_mail_request.restype=P
lib.dc_attachment_stage.argtypes=[P,S,S,S,S,C.c_int,P,C.c_size_t];lib.dc_attachment_stage.restype=P
def enc(x):return json.dumps(x,ensure_ascii=False).encode()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
EV=C.CFUNCTYPE(None,P,S,S);AP=C.CFUNCTYPE(C.c_int,P,S,S);CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
child_counts=[]
requests=[];approvals=[];approval_origins=[];latest_origin=None;allow=True;stop=False
active_mail=None
cancel_claim=False
cancel_settlement=False
retry_mail=None
loop_timeline=None
after_turn=None
auto_exit=sys.argv[5] if sys.argv[2:3]==['--crash-auto-inbox'] else None
auto_boundary=False
direct_entered=threading.Event()
direct_release=threading.Event()
inbox_knowledge='--inbox-knowledge-queued' in sys.argv or '--inbox-knowledge-wake' in sys.argv
embeddings=[]
embedding_entered=threading.Event()
embedding_release=threading.Event()
hold_embedding=False
wake_body='DIRECT_CHILD_CONTINUATION'
@EV
def event(_,name,data):
 global latest_origin,stop,after_turn
 if '--crash-claim' in sys.argv and name==b"agent.inbox.claimed":
  assert data==b"1"
  os._exit(73)
 if '--crash-settlement' in sys.argv and name==b"model.request":os._exit(76)
 if auto_boundary and name==b"agent.inbox.claimed" and auto_exit=='claim':os._exit(82)
 if auto_boundary and name==b"model.request" and auto_exit=='committed':os._exit(83)
 if name==b"agent.children":child_counts.append(json.loads(data))
 if name==b"agent.approval":latest_origin=json.loads(data)
 if cancel_claim and name==b"agent.inbox.claimed":stop=True
 if cancel_settlement and name==b"model.request":stop=True
 if loop_timeline is not None and name in (b'turn.start',b'turn.end',b'agent.inbox.claimed',b'chat.commit',b'tool.result'):
  loop_timeline.append(name.decode())
 if name==b'turn.end' and after_turn:
  callback=after_turn
  after_turn=None
  callback()
@AP
def approve(_,tool,args):
 approvals.append((tool.decode(),json.loads(args)));approval_origins.append(latest_origin);return int(allow)
@CA
def cancelled(_):return int(stop)
hooks=Hooks(None,event,approve,cancelled)
if sys.argv[2:3]==['--crash-claim']:
 db=lib.dc_open(os.fsencode(sys.argv[3]));assert db
 value(lib.dc_run(db,b'agent-claim-crash',sys.argv[4].encode(),b'crash before source append',C.byref(hooks)))
 raise SystemExit(72)
if sys.argv[2:3]==['--crash-settlement']:
 db=lib.dc_open(os.fsencode(sys.argv[3]));assert db
 value(lib.dc_agent_execute(db,sys.argv[4].encode(),sys.argv[5].encode(),b'',C.byref(hooks)))
 raise SystemExit(75)
if auto_exit:
 db=lib.dc_open(os.fsencode(sys.argv[3]));assert db
 receiver='agent-auto-crash-'+auto_exit
 def seed_auto_inbox():
  global auto_boundary
  for index,body in enumerate(('FIRST_AUTO_CRASH','SECOND_AUTO_CRASH')):
   mail=dict(op='agents.send',project='project',sender='agent-auto-crash-sender',
             receiver=receiver,id=f'auto-crash-{auto_exit}-{index}',target='next-turn',text=body)
   if not value(lib.dc_agent_mail_request(db,enc(mail)))['ok']:os._exit(89)
  if auto_exit=='queued':os._exit(81)
  auto_boundary=True
 after_turn=seed_auto_inbox
 value(lib.dc_run(db,receiver.encode(),sys.argv[4].encode(),b'Root before interrupted handoff',C.byref(hooks)))
 raise SystemExit(88)
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global retry_mail
  r=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
  if self.path=='/v1/embeddings':
   assert inbox_knowledge
   embeddings.append((self.headers.get('Authorization'),r))
   if hold_embedding:
    embedding_entered.set()
    assert embedding_release.wait(8)
    return
   body=enc(dict(object='list',model=r['model'],data=[dict(object='embedding',index=0,embedding=[1,0])]))
   self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
   return
  requests.append(r);m=r['messages'];last=m[-1]
  if loop_timeline is not None:loop_timeline.append('model:request')
  if retry_mail and last['role']=='user' and 'LIVE_ASYNC_INBOX_retry' in last['content']:
   retry_mail()
   retry_mail=None
   self.send_response(429);self.send_header('Retry-After','1');self.send_header('Content-Length','0');self.end_headers()
   return
  if last['role']=='user' and last['content']=='project parallel delegation':
   assert any(t['function']['name']=='delegate_parallel' for t in r['tools'])
   message=dict(role='assistant',content=None,tool_calls=[dict(id='pair',type='function',
       function=dict(name='delegate_parallel',arguments=json.dumps(dict(tasks=['left project','right project']))))])
   finish='tool_calls'
  elif last['role']=='user' and last['content'] in ('left project','right project'):
   assert not r.get('tools')
   project_pair.wait(timeout=6)
   message=dict(role='assistant',content=last['content']+' result');finish='stop'
  elif last['role']=='user' and last['content']=='exercise live text inbox':
   assert active_mail is not None
   active_mail()
   message=dict(role='assistant',content='First plain reply');finish='stop'
  elif last['role']=='user' and last['content']=='exercise live inbox':
   assert active_mail is not None
   active_mail()
   message=dict(role='assistant',content=None,tool_calls=[
    dict(id=f'live-{index}',type='function',function=dict(name='read_file',arguments=json.dumps(dict(path='agent.txt'))))
    for index in range(2)])
   finish='tool_calls'
  elif last['role']=='user' and ('DRAIN_WRITE_FIRST' in last['content'] or 'DRAIN_WRITE_SECOND' in last['content']):
   suffix='first' if 'DRAIN_WRITE_FIRST' in last['content'] else 'second'
   message=dict(role='assistant',content=None,tool_calls=[dict(id='drain-write-'+suffix,type='function',
      function=dict(name='write_file',arguments=json.dumps(dict(path='drain-'+suffix+'.txt',
                    text='approved '+suffix,expected_sha256='new'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content']=='send peer message':
   assert {'list_project_agents','send_agent_message'} <= {t['function']['name'] for t in r['tools']}
   message=dict(role='assistant',content=None,tool_calls=[dict(id='peer-owned',type='function',function=dict(name='send_agent_message',arguments=json.dumps(dict(receiver='agent-first',id='model-peer',text='请保留文件，不要覆盖。'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content']=='recursive delegation':
   message=dict(role='assistant',content=None,tool_calls=[dict(id='recursive-owned',type='function',function=dict(name='delegate_agent',arguments=json.dumps(dict(task='recursive delegation'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content']=='delegate child write':
   assert any(t['function']['name']=='delegate_agent' for t in r['tools'])
   message=dict(role='assistant',content=None,tool_calls=[dict(id='delegate-owned',type='function',function=dict(name='delegate_agent',arguments=json.dumps(dict(task='write from delegated child'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content'].startswith('send direct wake '):
   marker=last['content'].split()[-1]
   message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-wake-'+marker if inbox_knowledge else 'owned-wake',type='function',function=dict(
    name='send_child_message',arguments=json.dumps(dict(agent_id=direct_target,id=marker,
    message=wake_body))))]);finish='tool_calls'
  elif last['role']=='user' and last['content']=='delegate with progress':
   message=dict(role='assistant',content=None,tool_calls=[dict(id='delegate-progress',type='function',function=dict(
    name='delegate_agent',arguments=json.dumps(dict(task='send parent return nested-uplink'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content'].startswith('send parent return '):
   marker=last['content'].split()[-1]
   message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-uplink',type='function',function=dict(
    name='send_parent_message',arguments=json.dumps(dict(id=marker,message='CHILD_UPLINK_'+marker))))]);finish='tool_calls'
  elif last['role']=='user' and last['content']=='hold direct child':
   direct_entered.set();assert direct_release.wait(12)
   message=dict(role='assistant',content='The current child step ended.');finish='stop'
  elif last['role']=='user' and last['content']=='active-fork later':
   message=dict(role='assistant',content=None,tool_calls=[dict(id='open-turn-read',type='function',function=dict(name='read_file',arguments='{"path":"agent.txt"}'))]);finish='tool_calls'
  elif (last['role']=='user' and last['content'] in ('active-fork first','active-fork denied')) or last.get('tool_call_id')=='open-turn-read':
   message=dict(role='assistant',content=None,tool_calls=[dict(id='delegate-fork',type='function',function=dict(name='delegate_agent',arguments=json.dumps(dict(task='forked child prompt',context='fork'))))]);finish='tool_calls'
  elif last['role']=='user' and last['content'].startswith('write'):
   message=dict(role='assistant',content=None,tool_calls=[dict(id='write-owned',type='function',function=dict(name='write_file',arguments=json.dumps(dict(path='agent.txt',text='Actual Agent tool effect',expected_sha256='new'))))]);finish='tool_calls'
  else:message=dict(role='assistant',content='Task finished with preserved source.');finish='stop'
  body=enc(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
class Server(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=Server(('127.0.0.1',0),Model);threading.Thread(target=server.serve_forever,daemon=True).start()
try:
 with tempfile.TemporaryDirectory(prefix='dunlin-agents-') as tmp:
  root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'work';work.mkdir();other=root/'other';other.mkdir();db=lib.dc_open(str(state).encode());assert db
  def req(op,**kw):return value(lib.dc_workspace_request(db,enc(dict(op=op,**kw))))
  def ok(op,**kw):
   r=req(op,**kw);assert r['ok'],r;return r.get('data')
  model=dict(id='a',name='Agent A',endpoint=f'http://127.0.0.1:{server.server_port}/v1',model='owned-a',protocolName='chat',maxOutput=256,authentication='none')
  revision=ok('config.save',revision=0,models=[model,dict(model,id='b',name='Agent B',model='owned-b')],providers=[])['revision']
  for project,path in [('project',work),('other',other)]:ok('projects.create',id=project,name=project,path=str(path),instructions='',model='a',policy='ask',context=[])
  def create(id,task='hello',model='a',project='project',chat='',parent=''):
   ok('agents.create',id=id,project=project,model=model,task=task,revision=revision,chat=chat,parent=parent)
  def run(id,model='a'):
   cfg=ok('config.model',id=model,revision=revision);cfg['stream']=False;cfg['desktop_tools']='ask';cfg['desktop_file_profile']='dsh-rc3'
   return value(lib.dc_agent_execute(db,id.encode(),enc(cfg),b'',C.byref(hooks)))
  def jobs():return {x['id']:x for x in ok('agents.list')}
  def verify_recursive_children():
   child_counts.clear()
   create('recursive','recursive delegation');before_jobs=set(jobs());prior_approvals=len(approvals);assert run('recursive')['status']=='completed'
   recursive_children=[j for j in jobs().values() if j['id'] not in before_jobs];assert len(recursive_children)==8
   assert any(x['waiting']==7 and x['running']==1 for x in child_counts),child_counts
   assert child_counts[-1]['running']==child_counts[-1]['waiting']==0 and sum(child_counts[-1].values())==8
   assert len(approvals)-prior_approvals==8 and all(a[0]=='delegate_agent' for a in approvals[prior_approvals:])
   assert not any(j['state'] in ('running','waiting') for j in jobs().values())
  if '--project-parallel' in sys.argv:
   project_pair=threading.Barrier(2)
   create('parallel','project parallel delegation')
   result=run('parallel')
   assert result['status']=='completed',result
   assert jobs()['parallel']['state']=='succeeded'
   children=[x for x in jobs().values() if x['parent']=='parallel']
   assert len(children)==2 and all(x['state']=='succeeded' for x in children),children
   assert any(x['running']==2 for x in child_counts),child_counts
   assert child_counts[-1]['succeeded']==2
   receipt=requests[-1]['messages'][-1]['content']
   assert receipt.index('left project result') < receipt.index('right project result')
   assert [a[1]['task'] for a in approvals]==['left project','right project']
   lib.dc_close(db)
   print('PASS project parallel barrier=2, ordered results, parent resumed')
   sys.exit(0)
  if '--recursive-children' in sys.argv:
   verify_recursive_children()
   lib.dc_close(db)
   print('PASS nested child counts and eight separate approvals')
   sys.exit(0)
  if '--auto-inbox-live-permissions' in sys.argv:
   create('auto-permissions-sender')
   create('auto-permissions-receiver',model='b')
   receiver='agent-auto-permissions-receiver'
   chat=receiver.encode()
   profile=ok('config.model',id='b',revision=revision)
   profile.update(stream=False,desktop_tools='ask',desktop_inbox_profile='dsh-rc3')
   for name,parameters,result in (
    ('dc_open_chat_worker',[P,S],P),('dc_live_permissions_open',[],P),
    ('dc_live_permissions_close',[P],None),('dc_live_permissions_get',[P],S),
    ('dc_live_permissions_set',[P,S],C.c_int),('dc_chat_draft_request',[P,S],P),
    ('dc_run_message_with_live_permissions',[P,S,S,S,P,S,S,P,P,S,P,P],P)):
    function=getattr(lib,name)
    function.argtypes,function.restype=parameters,result
   worker=lib.dc_open_chat_worker(db,chat)
   control=lib.dc_live_permissions_open()
   assert worker and control
   modes,changes,explicit_reviews,availability=[],[],[],[]
   enqueue_results=[]
   person=dict(id='9866741f-0c6e-40cc-83fe-047016c22db4',text='Owned next human message')
   def add_project_mail():
    message=dict(op='agents.send',project='project',sender='agent-auto-permissions-sender',
                 receiver=receiver,id='permission-handoff',target='next-turn',text='DRAIN_WRITE_FIRST')
    enqueue_results.append(value(lib.dc_agent_mail_request(db,enc(message))))
   @EV
   def capture(_,name,_data):
    if name==b'permissions.live':
     availability.append(lib.dc_live_permissions_get(control))
    if name!=b'model.request':return
    modes.append(lib.dc_live_permissions_get(control))
    if len(modes)==1:changes.append(lib.dc_live_permissions_set(control,b'full-access'))
    if len(modes)==2:
     changes.append(lib.dc_live_permissions_set(control,b'request'))
     enqueue_results.append(value(lib.dc_chat_draft_request(db,enc(
      dict(op='chat.followups.enqueue',chat=receiver,**person)))))
   @AP
   def deny(_,name,raw):
    explicit_reviews.append((name,json.loads(raw)))
    return 0
   observer=Hooks(None,capture,deny,CA())
   active_mail=add_project_mail
   try:
    result=value(lib.dc_run_message_with_live_permissions(worker,chat,enc(profile),
                 b'exercise live text inbox',C.byref(observer),b'',None,None,None,None,None,control))
    assert lib.dc_live_permissions_get(control) is None
    assert not lib.dc_live_permissions_set(control,b'full-access')
   finally:
    active_mail=None
    lib.dc_close(worker)
    lib.dc_live_permissions_close(control)
   assert result['status']=='denied' and len(requests)==2,result
   assert len(explicit_reviews)==1 and explicit_reviews[0][0]==b'write_file',explicit_reviews
   assert not (work/'drain-first.txt').exists()
   assert len(enqueue_results)==2 and all(reply['ok'] for reply in enqueue_results),enqueue_results
   user_queue=value(lib.dc_chat_draft_request(db,enc(dict(op='chat.followups.list',chat=receiver))))
   assert user_queue['ok'] and user_queue['data']['head']==person,user_queue
   assert person['text'] not in json.dumps(requests)
   assert modes==[b'request',b'full-access'] and changes==[1,1],(modes,changes)
   assert availability==[b'request',None],availability
   lib.dc_close(db)
   print('PASS automatic inbox turns retain the live mode; a switch back requests separate approval and human input stays queued.')
   raise SystemExit(0)
  if '--auto-inbox-cold-boundary' in sys.argv:
   create('auto-crash-sender')
   profile=ok('config.model',id='b',revision=revision)
   profile.update(stream=False,desktop_tools='ask')
   automatic=dict(profile,desktop_inbox_profile='dsh-rc3')
   root_prompt='Root before interrupted handoff'
   recovery='Explicit pending inbox request'
   first,second='FIRST_AUTO_CRASH','SECOND_AUTO_CRASH'
   for phase,exit_code in (('queued',81),('claim',82),('committed',83)):
    create('auto-crash-'+phase,model='b')
    receiver='agent-auto-crash-'+phase
    chat=receiver.encode()
    begin=len(requests)
    lib.dc_close(db)
    child=subprocess.run([sys.executable,'-Bu',__file__,sys.argv[1],'--crash-auto-inbox',
                          str(state),enc(automatic).decode(),phase],check=False,timeout=18)
    assert child.returncode==exit_code,(phase,child.returncode)
    with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
     persisted=sql.execute("SELECT m.ack_sequence,c.state FROM agent_mailbox_messages m "
                           "LEFT JOIN agent_mailbox_claims c ON c.sequence=m.sequence "
                           "WHERE m.receiver=? ORDER BY m.sequence",(receiver,)).fetchall()
    assert len(persisted)==2 and persisted[1]==(None,None),persisted
    ack,claim=persisted[0]
    assert claim=={'queued':None,'claim':'claimed','committed':'consumed'}[phase],persisted
    assert (ack is not None)==(phase=='committed'),persisted
    db=lib.dc_open(os.fsencode(state));assert db
    def states():
     return {row['text']:row['state'] for row in ok('agents.messages',project='project')
             if row['receiver']==receiver}
    def users():
     return [row['content'] for row in value(lib.dc_messages(db,chat)) if row['role']=='user']
    assert len(requests)==begin+1 and not approvals
    assert [m['content'] for m in requests[begin]['messages'] if m['role']=='user']==[root_prompt]
    assert states()=={first:'consumed' if phase=='committed' else 'pending',second:'pending'},(phase,states())
    history=users()
    assert history[0]==root_prompt and len(history)==(2 if phase=='committed' else 1),(phase,history)
    assistants=[row['content'] for row in value(lib.dc_messages(db,chat)) if row['role']=='assistant']
    assert assistants==['Task finished with preserved source.'],(phase,assistants)
    if phase=='committed':
     assert history[1].count(first)==1 and second not in history[1],history
    result=value(lib.dc_run(db,chat,enc(profile),None if phase=='committed' else recovery.encode(),C.byref(hooks)))
    assert result['status']=='completed',(phase,result)
    assert len(requests)==begin+2 and not approvals
    request=requests[-1]
    assert request['model']=='owned-b' and request['messages'][-1]['content'].count(first)==1,request
    assert second not in request['messages'][-1]['content'],request
    assert states()=={first:'consumed',second:'pending'}
    assert len(users())==2 and users()[0]==root_prompt,users()
    print(f'PASS {phase}: cold open sends zero; explicit owner uses first mail once and preserves later mail.')
   lib.dc_close(db)
   raise SystemExit(0)
  if inbox_knowledge:
   lib.dc_bind_identity.argtypes,lib.dc_bind_identity.restype=[P,S],C.c_int
   assert lib.dc_bind_identity(db,b'local')
   load_key=True
   lookups=[]
   Load=C.CFUNCTYPE(C.c_int,P,S,C.POINTER(P))
   libc=C.CDLL(None)
   libc.strdup.argtypes,libc.strdup.restype=[S],P
   @Load
   def load(_,model,out):
    lookups.append(model)
    if load_key:out[0]=libc.strdup(b'owned-inbox-key')
    return 1
   class Vault(C.Structure):_fields_=[('user',P),('load',Load),('verify',P)]
   vault=Vault(None,load,None)
   lib.dc_knowledge_vector_call.argtypes,lib.dc_knowledge_vector_call.restype=[P,S],P
   lib.dc_knowledge_call.argtypes,lib.dc_knowledge_call.restype=[P,S],P
   lib.dc_run_message_with_inbox_knowledge.argtypes=[P,S,S,S,P,S,S,C.POINTER(C.c_int),P,S,C.POINTER(Vault)]
   lib.dc_run_message_with_inbox_knowledge.restype=P
   lib.dc_agent_execute_with_knowledge.argtypes,lib.dc_agent_execute_with_knowledge.restype=[P,S,S,S,P,P,C.POINTER(Vault)],P
   def knowledge(api,op,**kw):
    result=value(api(db,enc(dict(op=op,**kw))))
    assert result['ok'],result
    return result['data']
   def vector(op,**kw):return knowledge(lib.dc_knowledge_vector_call,op,**kw)
   vector('local.configure',enabled=True,port=server.server_port,ipv6=False,
          wireModel='inbox-embedding',version='r1',dimensions=2,requiresBearer=True)
   for id,project,body,coefficients in (
       ('semantic','project','航灯照亮海港。',[1,0]),
       ('lexical','project','A beacon lights the passage. beaconenabled beaconoff beaconmissing beaconcancel',[0,1]),
       ('hidden','other','Another project beacon.',[1,0])):
    knowledge(lib.dc_knowledge_call,'knowledge.add',id=id,scope='project',scopeID=project,name=id,text=body)
    pending=vector('next')
    assert pending['node']==id+':chunk:0',pending
    vector('commit',job=pending['job'],ticket=pending['ticket'],vector=coefficients)
   def inbox_config(model,enabled):
    profile=ok('config.model',id=model,revision=revision)
    profile.update(stream=False,desktop_tools='ask',desktop_inbox_profile='dsh-rc3',
                   desktop_knowledge=dict(memory=False,rag=enabled))
    return enc(profile)
   def mail_states(chat):
    return {row['text']:row['state'] for row in ok('agents.messages',project='project') if row['receiver']==chat}
   def inbox_markers(prompt,index):
    assert embeddings[index:]==[('Bearer owned-inbox-key',dict(
        model='inbox-embedding',input=prompt,encoding_format='float'))],embeddings[index:]
   def reference_ids(index=-1):
    prompt=requests[index]['messages'][-1]['content']
    assert 'owned-inbox-key' not in prompt and 'queryBinding' not in prompt
    tail=prompt.splitlines()[-1]
    refs=json.loads(tail)['references'] if tail.startswith('{') else []
    for ref in refs:
     if ref['id']=='semantic:chunk:0':
      assert ref['sourceLocation']==dict(document='semantic',documentRevision=1,startByte=0,
                                         endByte=len('航灯照亮海港。'.encode()))
    return {ref['id'] for ref in refs}
   def cancel_inference():
    global stop
    if embedding_entered.wait(8):stop=True
   def begin_cancel():
    global hold_embedding
    hold_embedding=True
    embedding_entered.clear()
    embedding_release.clear()
    monitor=threading.Thread(target=cancel_inference)
    monitor.start()
    return monitor
   def end_cancel(monitor):
    global stop,hold_embedding
    embedding_release.set()
    monitor.join(9)
    assert not monitor.is_alive() and embedding_entered.is_set() and stop
    stop=False
    hold_embedding=False
  if '--inbox-knowledge-queued' in sys.argv:
   create('inbox-sender')
   earliest='beacon'
   for mode in ('enabled','off','missing','cancel'):
    create('inbox-'+mode,model='b')
    receiver='agent-inbox-'+mode
    ok('chats.update',id=receiver,field='draft',value='unsent draft')
    def arrive_at_end():
     for offset,(target,body) in enumerate((('next-step','Other next step'),
         ('next-turn',earliest),('next-turn','Later turn'))):
      request=dict(op='agents.send',project='project',sender='agent-inbox-sender',receiver=receiver,
                   id=mode+str(offset),target=target,text=body)
      assert value(lib.dc_agent_mail_request(db,enc(request)))['ok']
    after_turn=arrive_at_end
    load_key=mode!='missing'
    start,embed,loads=len(requests),len(embeddings),len(lookups)
    monitor=begin_cancel() if mode=='cancel' else None
    try:
     reply=value(lib.dc_run_message_with_inbox_knowledge(db,receiver.encode(),inbox_config('b',mode!='off'),
         b'Original user question',C.byref(hooks),b'',None,None,None,None,C.byref(vault)))
    finally:
     if monitor:end_cancel(monitor)
    assert len(lookups)-loads=={'enabled':2,'off':0,'missing':2,'cancel':1}[mode],(mode,lookups)
    if mode=='enabled':
     assert [query['input'] for _,query in embeddings[embed:]]==[earliest,'Later turn']
     assert all(auth=='Bearer owned-inbox-key' for auth,_ in embeddings[embed:])
    elif mode=='cancel':inbox_markers(earliest,embed)
    else:assert len(embeddings)==embed
    assert ok('chats.metadata',id=receiver)['draft']=='unsent draft'
    if mode=='cancel':
     assert reply['status']=='cancelled' and len(requests)==start+1,reply
     assert mail_states(receiver)=={'Other next step':'pending',earliest:'pending','Later turn':'pending'}
    else:
     assert reply['status']=='completed' and len(requests)==start+3,reply
     assert mail_states(receiver)=={'Other next step':'consumed',earliest:'consumed','Later turn':'consumed'}
     first=requests[start+1]['messages'][-1]['content']
     assert earliest in first and 'Other next step' in first and 'Later turn' not in first
     assert 'Later turn' in requests[-1]['messages'][-1]['content']
     actual=reference_ids(start+1)
     assert actual=={'enabled':{'semantic:chunk:0','lexical:chunk:0'},
                     'off':set(),'missing':{'lexical:chunk:0'}}[mode],(mode,actual,first)
   create('inbox-step-only',model='b')
   receiver='agent-inbox-step-only'
   step_bodies=(earliest,'Other next step')
   receipts=[]
   def enqueue_steps():
    for index,body in enumerate(step_bodies):
     request=dict(op='agents.send',project='project',sender='agent-inbox-sender',receiver=receiver,
                  id=f'only-step-{index}',target='next-step',text=body)
     receipts.append(value(lib.dc_agent_mail_request(db,enc(request))))
   after_turn=enqueue_steps
   load_key=True
   start,embed,loads=len(requests),len(embeddings),len(lookups)
   reply=value(lib.dc_run_message_with_inbox_knowledge(db,receiver.encode(),inbox_config('b',True),
       b'Original step-only question',C.byref(hooks),b'',None,None,None,None,C.byref(vault)))
   assert len(receipts)==2 and all(row['ok'] for row in receipts),receipts
   assert reply['status']=='completed' and len(requests)==start+2,reply
   assert len(lookups)==loads+1
   inbox_markers(earliest,embed)
   assert reference_ids(start+1)=={'semantic:chunk:0','lexical:chunk:0'}
   assert mail_states(receiver)==dict.fromkeys(step_bodies,'consumed')
   lib.dc_close(db)
   print('PASS automatic queued inbox: oldest claimed body, visibility, opt-out, missing credential, and Stop')
   raise SystemExit(0)
  if '--project-continuation' in sys.argv:
   create('root','original parent')
   create('child','original child prompt',model='b',parent='root')
   opts=dict(project='project',sourceJob='child',task='write from an explicit continuation',revision=revision)
   assert not req('agents.continue',id='unsettled',**opts)['ok']
   assert run('root')['status']=='completed'
   assert run('child','b')['status']=='completed'
   receiver='agent-child'
   assert not req('agents.continue',id='different-project',**dict(opts,project='other'))['ok']
   assert not req('agents.continue',id='invalid-revision',**dict(opts,revision=revision+1))['ok']
   ok('chats.update',id=receiver,field='draft',value='preserve the separate draft')
   result=req('agents.continue',id='next',**opts)
   assert result['ok'],result
   queued=jobs()['next']
   assert (queued['chat'],queued['parent'],queued['model'],queued['state'])==(receiver,'root','b','queued')
   assert not req('agents.continue',id='next',**opts)['ok']
   assert not req('agents.continue',id='competing',**opts)['ok']
   lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
   before=len(requests)
   assert run('next','a')['status']=='failed' and len(requests)==before
   allow=False
   continued=run('next','b')
   assert continued['status']=='denied',continued
   assert not (work/'agent.txt').exists()
   assert requests[before]['model']=='owned-b' and len(approvals)==1
   assert [m['content'] for m in requests[before]['messages'] if m['role']=='user']==[
       'original child prompt',opts['task']]
   assert ok('chats.metadata',id=receiver)['draft']=='preserve the separate draft'
   allow=True
   assert run('next','b')['status']=='failed'
   ok('agents.continue',id='granted',**opts)
   assert run('granted','b')['status']=='completed'
   assert (work/'agent.txt').read_text()=='Actual Agent tool effect' and len(approvals)==2
   opts['sourceJob']='granted'
   ok('agents.continue',id='stale',**opts)
   config=ok('config.model',id='b',revision=revision)
   config.update(stream=False,desktop_tools='ask')
   assert value(lib.dc_run(db,receiver.encode(),enc(config),b'newer explicit turn',C.byref(hooks)))['status']=='completed'
   before=len(requests)
   assert run('stale','b')['status']=='busy' and len(requests)==before
   ok('agents.continue',id='stale-unresolved',**opts)
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
    sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
    saved,=sql.execute("SELECT state FROM chats WHERE id=?",(receiver,)).fetchone()
    unresolved=dict(json.loads(saved),active=True,pending={'call_id':'owned-unsettled'})
    sql.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(unresolved),receiver))
   assert run('stale-unresolved','b')['status']=='busy' and len(requests)==before
   assert not req('agents.continue',id='unresolved-admission',**opts)['ok']
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
    sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
    sql.execute("UPDATE chats SET state=? WHERE id=?",(saved,receiver))
    sql.execute("CREATE TRIGGER fail_project_continue BEFORE INSERT ON agent_project_continuations "
                "BEGIN SELECT RAISE(ABORT,'fixture'); END")
   assert not req('agents.continue',id='rollback-project',**opts)['ok']
   assert 'rollback-project' not in jobs()
   lib.dc_close(db)
   print('PASS project continuation preserves lineage, bound route, source, approval and draft; stale or failed admission cannot replay')
   raise SystemExit(0)
  if '--late-step-boundary' in sys.argv:
   create('late-sender')
   manual=ok('config.model',id='b',revision=revision)
   manual.update(stream=False,desktop_tools='ask')
   automatic=dict(manual,desktop_inbox_profile='dsh-rc3')
   bodies=('LATE_STEP_FIRST','LATE_STEP_SECOND')
   for mode in ('auto','default','cancel','rollback'):
    create('late-'+mode,model='b')
    receiver='agent-late-'+mode
    ok('chats.update',id=receiver,field='draft',value='keep unsent draft')
    receipts=[]
    def enqueue_after_turn():
     loop_timeline.append('inbox:enqueue')
     for index,body in enumerate(bodies,1):
      request=dict(op='agents.send',project='project',sender='agent-late-sender',
                   receiver=receiver,id=f'{mode}-{index}',target='next-step',text=body)
      receipts.append(value(lib.dc_agent_mail_request(db,enc(request))))
    if mode=='rollback':
     with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
      sql.execute("CREATE TRIGGER late_step_ack_failure BEFORE UPDATE OF ack_sequence ON agent_mailbox_messages "
                  "WHEN NEW.message_id='rollback-2' BEGIN SELECT RAISE(ABORT,'late step ack'); END")
    loop_timeline=[]
    after_turn=enqueue_after_turn
    cancel_claim=mode=='cancel'
    start=len(requests)
    result=value(lib.dc_run(db,receiver.encode(),enc(manual if mode=='default' else automatic),
                            b'late-step root',C.byref(hooks)))
    cancel_claim=False
    stop=False
    assert len(receipts)==2 and all(reply['ok'] for reply in receipts),receipts
    assert ok('chats.metadata',id=receiver)['draft']=='keep unsent draft'
    rows={row['text']:row['state'] for row in ok('agents.messages',project='project')
          if row['receiver']==receiver}
    observed=requests[start:]
    timeline=loop_timeline[:]
    loop_timeline=None
    expected_status={'auto':'completed','default':'completed','cancel':'cancelled','rollback':'failed'}
    assert result['status']==expected_status[mode],(mode,result,timeline)
    assert len(observed)==(2 if mode=='auto' else 1),(mode,len(observed),timeline)
    assert all(body not in json.dumps(observed[0]) for body in bodies)
    assert rows==dict.fromkeys(bodies,'consumed' if mode=='auto' else 'pending'),rows
    canonical=value(lib.dc_messages(db,receiver.encode()))
    answers=[row['content'] for row in canonical if row['role']=='assistant']
    assert answers==['Task finished with preserved source.']*len(observed),(mode,canonical)
    if mode=='auto':
     followup=observed[1]['messages']
     text=followup[-1]['content']
     assert all(text.count(body)==1 for body in bodies) and text.index(bodies[0])<text.index(bodies[1]),text
     assert any(message['role']=='assistant' and message['content']=='Task finished with preserved source.'
                for message in followup),followup
     assert all(request['model']=='owned-b' for request in observed)
     assert timeline.count('turn.start')==timeline.count('turn.end')==2,timeline
     boundary=timeline.index('turn.end')
     claim=timeline.index('agent.inbox.claimed',boundary)
     assert boundary<timeline.index('inbox:enqueue')<timeline.index('turn.start',boundary)<claim,timeline
     assert claim<timeline.index('chat.commit',claim)<timeline.index('model:request',claim),timeline
     print(json.dumps(dict(id='step-after-turn-end',first='late-step root',second=list(bodies),timeline=timeline)))
    elif mode=='rollback':
     with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
      sql.execute('DROP TRIGGER late_step_ack_failure')
     lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
     assert value(lib.dc_run(db,receiver.encode(),enc(manual),b'explicit recovery',C.byref(hooks)))['status']=='completed'
     assert len(requests)==start+2
     recovery=requests[-1]['messages'][-1]['content']
     assert all(recovery.count(body)==1 for body in bodies)
     assert all(row['state']=='consumed' for row in ok('agents.messages',project='project')
                if row['receiver']==receiver)
   lib.dc_close(db)
   print('PASS step-only mail after turn end, opt-in, Stop, atomic rollback and explicit recovery')
   raise SystemExit(0)
  if '--auto-turn-comparison' in sys.argv:
   create('auto-sender')
   (work/'agent.txt').write_text('owned paired fixture')
   profile=ok('config.model',id='b',revision=revision)
   profile.update(stream=False,desktop_tools='ask',desktop_inbox_profile='dsh-rc3')
   for mode in ('tool','text','cancel','rollback','late-rollback'):
    create('auto-'+mode,model='b')
    receiver='agent-auto-'+mode
    ok('chats.update',id=receiver,field='draft',value='keep unsent draft')
    def add_mail():
     messages=[('next-turn','TURN_INPUT')]
     if mode in ('tool','text'):
      messages=[('next-step','STEP_INPUT'),*messages,('next-turn','LATER_TURN')]
     if mode=='late-rollback':
      messages.extend([('next-turn','LATER_TURN'),('next-turn','UNCLAIMED_TURN')])
     for target,body in messages:
      request=dict(op='agents.send',project='project',sender='agent-auto-sender',
                   receiver=receiver,id=mode+body,target=target,text=body)
      assert value(lib.dc_agent_mail_request(db,enc(request)))['ok']
    def stage_attachment():
     peer=lib.dc_open_agent_worker(db);assert peer
     try:
      content=b'OWNED_UNSENT_ATTACHMENT'
      attachment=value(lib.dc_attachment_stage(peer,receiver.encode(),None,b'draft.txt',b'file',2,content,len(content)))
      assert attachment['ok'],attachment
     finally:lib.dc_close(peer)
    if mode in ('rollback','late-rollback'):
     failed_message=mode+('TURN_INPUT' if mode=='rollback' else 'LATER_TURN')
     with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
      sql.execute("CREATE TRIGGER auto_ack_failure BEFORE UPDATE OF ack_sequence ON agent_mailbox_messages "
                  f"WHEN NEW.message_id='{failed_message}' BEGIN SELECT RAISE(ABORT,'auto inbox ack'); END")
    start=len(requests)
    if mode in ('tool','text'):after_turn=stage_attachment
    loop_timeline=[]
    cancel_claim=mode=='cancel'
    active_mail=add_mail
    prompt='exercise live inbox' if mode=='tool' else 'exercise live text inbox'
    result=value(lib.dc_run(db,receiver.encode(),enc(profile),prompt.encode(),C.byref(hooks)))
    active_mail=None
    cancel_claim=False
    stop=False
    assert ok('chats.metadata',id=receiver)['draft']=='keep unsent draft'
    rows={row['text']:row['state'] for row in ok('agents.messages',project='project')
          if row['receiver']==receiver}
    if mode in ('tool','text'):
     assert result['status']=='completed' and len(requests)-start==4,(mode,result,len(requests)-start)
     assert rows=={'STEP_INPUT':'consumed','TURN_INPUT':'consumed','LATER_TURN':'consumed'},rows
     paired=any(m['role']=='tool' for m in requests[start+1]['messages'])
     assert paired==(mode=='tool')
     assert 'STEP_INPUT' in requests[start+1]['messages'][-1]['content']
     assert 'TURN_INPUT' not in requests[start+1]['messages'][-1]['content']
     assert 'TURN_INPUT' in requests[start+2]['messages'][-1]['content']
     assert 'LATER_TURN' not in requests[start+2]['messages'][-1]['content']
     assert 'LATER_TURN' in requests[start+3]['messages'][-1]['content']
     assert 'TURN_INPUT' not in requests[start+3]['messages'][-1]['content']
     assert all(request['model']=='owned-b' for request in requests[start:])
     assert all('OWNED_UNSENT_ATTACHMENT' not in json.dumps(request) for request in requests[start:])
     with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
      assert sql.execute('SELECT count(*) FROM attachment_drafts WHERE owner=?',(receiver,)).fetchone()==(1,)
     assert loop_timeline.count('turn.start')==loop_timeline.count('turn.end')==3
     print(json.dumps(dict(id='inbox-after-'+mode,accepted=True,first=prompt,second='STEP_INPUT',
         nextTurn='TURN_INPUT',laterTurn='LATER_TURN',toolBeforeSecond=paired,startsQueuedTurn=True,timeline=loop_timeline)))
    else:
     assert result['status']==('cancelled' if mode=='cancel' else 'failed'),result
     if mode=='late-rollback':
      assert len(requests)-start==2 and rows=={'TURN_INPUT':'consumed','LATER_TURN':'pending','UNCLAIMED_TURN':'pending'},rows
      with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute('DROP TRIGGER auto_ack_failure')
      loop_timeline=None
      continue
     assert len(requests)-start==1 and rows=={'TURN_INPUT':'pending'},rows
     if mode=='rollback':
      with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute('DROP TRIGGER auto_ack_failure')
     lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
     manual={k:v for k,v in profile.items() if k!='desktop_inbox_profile'}
     assert value(lib.dc_run(db,receiver.encode(),enc(manual),b'explicit recovery',C.byref(hooks)))['status']=='completed'
     assert len(requests)-start==2 and 'TURN_INPUT' in requests[-1]['messages'][-1]['content']
     rows=[row['state'] for row in ok('agents.messages',project='project') if row['receiver']==receiver]
     assert rows==['consumed'],rows
    loop_timeline=None
   create('auto-effects',model='b')
   receiver='agent-auto-effects'
   def add_effect_turns():
    for body in ('DRAIN_WRITE_FIRST','DRAIN_WRITE_SECOND'):
     request=dict(op='agents.send',project='project',sender='agent-auto-sender',
                  receiver=receiver,id=body,target='next-turn',text=body)
     assert value(lib.dc_agent_mail_request(db,enc(request)))['ok']
   active_mail=add_effect_turns
   start=len(requests)
   approved=len(approvals)
   result=value(lib.dc_run(db,receiver.encode(),enc(profile),b'exercise live text inbox',C.byref(hooks)))
   active_mail=None
   assert result['status']=='completed' and len(requests)-start==5,result
   assert [(tool,args['path']) for tool,args in approvals[approved:]]==[
       ('write_file','drain-first.txt'),('write_file','drain-second.txt')],approvals[approved:]
   assert (work/'drain-first.txt').read_text()=='approved first'
   assert (work/'drain-second.txt').read_text()=='approved second'
   print('PASS two queued writes use separate approvals and produce distinct effects')
   lib.dc_close(db)
   print('PASS FIFO automatic turns, frozen draft, precommit cancel, acknowledgement rollback and one recovery')
   raise SystemExit(0)
  create('first','write');create('second','Use the shared message',model='b');create('foreign',project='other')
  assert ok('chats.metadata',id='agent-second')['model']=='b'
  assert not req('agents.join',project='project',chat='agent-foreign')['ok']
  ok('agents.join',project='project',chat='agent-first');assert [m['id'] for m in ok('agents.members',project='project')]==['agent-first']
  assert ok('agents.members',project='other')==[]
  assert not req('agents.send',project='project',sender='agent-first',receiver='agent-foreign',id='cross',text='must not escape')['ok']
  receipt=ok('agents.send',project='project',sender='agent-first',receiver='agent-second',id='msg',text='不要覆盖源文件；这是协作资料。')
  assert ok('agents.messages',project='other')==[]
  shared=ok('agents.messages',project='project');assert len(shared)==1 and not shared[0]['delivered'] and shared[0]['text']=='不要覆盖源文件；这是协作资料。'
  assert ok('agents.send',project='project',sender='agent-first',receiver='agent-second',id='msg',text='不要覆盖源文件；这是协作资料。')==receipt
  assert not req('agents.send',project='project',sender='agent-first',receiver='agent-second',id='msg',text='different')['ok']
  count=len(requests);assert run('first','b')['status']=='failed';assert len(requests)==count and jobs()['first']['state']=='queued'
  assert run('first')['status']=='completed'
  guidance='\n'.join(message['content'] for message in requests[0]["messages"] if message.get('role')=='system')
  assert 'explain concrete actions before meaningful tool groups' in guidance
  assert 'This contract grants no permissions' in guidance
  assert (work/'agent.txt').read_text()=='Actual Agent tool effect';assert len(approvals)==1 and approvals[0][0]=='write_file';assert jobs()['first']['state']=='succeeded'
  count=len(requests);assert run('first')['status']=='failed' and len(requests)==count
  assert run('second','b')['status']=='completed';assert requests[-1]['model']=='owned-b' and '不要覆盖源文件' in requests[-1]['messages'][-1]['content']
  assert ok('agents.messages',project='project')[0]['delivered']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   seq,digest=sql.execute('SELECT ack_sequence,ack_hash FROM agent_mailbox_messages WHERE message_id=?',('msg',)).fetchone();source=json.loads(sql.execute('SELECT state FROM chats WHERE id=?',('agent-second',)).fetchone()[0])['messages'][seq];text=source.get('_dunlin_display',source['content']);assert hashlib.sha256(text.encode()).hexdigest()==digest
   assert sql.execute("SELECT state FROM agent_mailbox_claims c JOIN agent_mailbox_messages m ON c.sequence=m.sequence WHERE m.message_id='msg'").fetchone()==('consumed',)
  ok('agents.send',project='project',sender='agent-first',receiver='agent-second',id='regular',text='Normal chat also receives peer context')
  cfg=ok('config.model',id='b',revision=revision);cfg['stream']=False;cfg['desktop_tools']='ask';cfg['desktop_file_profile']='dsh-rc3';committed=C.c_int()
  ok('chats.update',id='agent-second',field='draft',value='normal chat turn')
  response=value(lib.dc_run_message_with_secret(db,b'agent-second',enc(cfg),b'normal chat turn',C.byref(hooks),b'',None,C.byref(committed)))
  assert response['status']=='completed' and committed.value==1
  assert any('Normal chat also receives peer context' in (m.get('content') or '') for m in requests[-1]['messages'])
  assert ok('chats.metadata',id='agent-second')['draft']==''
  assert all(m['delivered'] for m in ok('agents.messages',project='project'))
  create('follow','Continue original chat',model='a',chat='agent-second');assert run('follow')['status']=='completed';assert any('不要覆盖源文件' in (m.get('content') or '') for m in requests[-1]['messages']);assert requests[-1]['model']=='owned-a'
  create('cancel');ok('agents.cancel',id='cancel');count=len(requests);assert run('cancel')['status']=='failed' and len(requests)==count
  create('deny','write');(work/'agent.txt').unlink();allow=False;assert run('deny')['status']!='completed';assert not (work/'agent.txt').exists();allow=True
  create('delegating','delegate child write');prior_approvals=len(approvals);assert run('delegating')['status']=='completed'
  assert (work/'agent.txt').read_text()=='Actual Agent tool effect'
  children=[j for j in jobs().values() if j['parent']=='delegating'];assert len(children)==1 and children[0]['state']=='succeeded'
  assert [a[0] for a in approvals[prior_approvals:]]==['delegate_agent','write_file']
  origins=approval_origins[prior_approvals:];assert origins[0] and origins[0]['job']=='delegating',origins
  assert origins[1]['job']!=origins[0]['job'] and origins[1]['chat']!=origins[0]['chat'] and origins[1]['task']=='write from delegated child',origins
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   parent_source=json.loads(sql.execute("SELECT state FROM chats WHERE id='agent-delegating'").fetchone()[0])['messages']
   assert any(m.get('role')=='tool' and children[0]['id'] in m.get('content','') for m in parent_source)
   assert not any(m.get('role')=='user' and m.get('content')=='write from delegated child' for m in parent_source)
  direct_target=children[0]['id'];direct_chat=children[0]['chat']
  def send_wake(job,message='exact-wake',chat='agent-delegating'):
   create(job,'send direct wake '+message,chat=chat)
   return run(job)
  def wake_rows():return ok('agents.nativePending')
  if '--inbox-knowledge-wake' in sys.argv:
   for mode in ('enabled','off','missing','cancel'):
    parent='knowledge-parent-'+mode
    direct_target='knowledge-child-'+mode
    direct_chat='agent-'+direct_target
    create(parent)
    create(direct_target,parent=parent)
    assert run(parent)['status']==run(direct_target)['status']=='completed'
    sibling='Unrelated next step '+mode
    ok('agents.send',project='project',sender='agent-second',receiver=direct_chat,
       id='sibling-'+mode,target='next-step',text=sibling)
    wake_body='beacon'+mode
    sent=send_wake('inbox-wake-'+mode,mode,chat='agent-'+parent)
    assert sent['status']=='completed',(mode,sent)
    [wake]=[row for row in wake_rows() if row['chat']==direct_chat]
    assert wake['chat']==direct_chat
    other='Unrelated later turn '+mode
    ok('agents.send',project='project',sender='agent-second',receiver=direct_chat,
       id='other-'+mode,target='next-turn',text=other)
    load_key=mode!='missing'
    start,embed,loads=len(requests),len(embeddings),len(lookups)
    monitor=begin_cancel() if mode=='cancel' else None
    try:
     reply=value(lib.dc_agent_execute_with_knowledge(db,wake['id'].encode(),
         inbox_config('a',mode!='off'),b'',C.byref(hooks),None,C.byref(vault)))
    finally:
     if monitor:end_cancel(monitor)
    assert len(lookups)-loads==(mode!='off'),(mode,lookups)
    if mode in ('enabled','cancel'):inbox_markers(wake_body,embed)
    else:assert len(embeddings)==embed
    rows=mail_states(direct_chat)
    assert rows[other]=='pending'
    if mode=='cancel':
     assert reply['status']=='cancelled' and len(requests)==start,reply
     assert rows[wake_body]==rows[sibling]=='pending'
    else:
     assert reply['status']=='completed' and len(requests)==start+2,(reply,len(requests)-start,rows)
     assert rows[wake_body]==rows[sibling]=='consumed'
     initial=requests[start]['messages'][-1]['content']
     assert wake_body in initial and sibling not in initial and other not in initial
     assert sibling in requests[start+1]['messages'][-1]['content']
     actual=reference_ids(start)
     assert actual=={'enabled':{'semantic:chunk:0','lexical:chunk:0'},
                     'off':set(),'missing':{'lexical:chunk:0'}}[mode],(mode,actual)
   lib.dc_close(db)
   print('PASS directed cold wake: exact addressed body, visibility, opt-out, missing credential, and Stop')
   raise SystemExit(0)
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.execute("CREATE TRIGGER fail_direct_wake BEFORE INSERT ON agent_mail_wakes BEGIN SELECT RAISE(ABORT,'owned wake failure'); END")
  send_wake('wake-fault')
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT count(*) FROM agent_mailbox_messages WHERE message_id='exact-wake'").fetchone()[0]==0
   assert sql.execute("SELECT count(*) FROM agent_jobs WHERE id LIKE 'mail-wake-%'").fetchone()[0]==0
   sql.execute('DROP TRIGGER fail_direct_wake')
  assert send_wake('wake-sender')['status']=='completed'
  [wake_job]=wake_rows();assert wake_job['chat']==direct_chat and wake_job['model']=='a'
  assert send_wake('wake-retry')['status']=='completed' and wake_rows()==[wake_job]
  send_wake('wake-outsider','foreign-wake',chat='')
  assert wake_rows()==[wake_job]
  ok('chats.update',id=direct_chat,field='draft',value='keep child draft')
  draft_bytes=b'CHILD_PRIVATE_PENDING_ATTACHMENT'
  pending_attachment=value(lib.dc_attachment_stage(db,direct_chat.encode(),None,b'child-draft.txt',
      b'file',2,draft_bytes,len(draft_bytes)))
  assert pending_attachment['ok'],pending_attachment
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db and wake_rows()==[wake_job]
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.execute("CREATE TRIGGER block_report BEFORE INSERT ON agent_mailbox_messages "
               "WHEN NEW.message_id LIKE 'settle-%' BEGIN SELECT RAISE(ABORT,'owned report delivery failure'); END")
  before=len(requests);before_approvals=len(approvals)
  assert run(wake_job['id'])['status']=='completed'
  assert len(requests)==before+1 and len(approvals)==before_approvals
  assert any(m.get('tool_call_id')=='write-owned' for m in requests[-1]['messages'])
  assert 'DIRECT_CHILD_CONTINUATION' in requests[-1]['messages'][-1]['content']
  assert ok('chats.metadata',id=direct_chat)['draft']=='keep child draft'
  assert ok('attachments.pending',chat=direct_chat)['id']==pending_attachment['data']['id']
  assert draft_bytes.decode() not in json.dumps(requests[-1])
  ok('attachments.remove',chat=direct_chat,expectedID=pending_attachment['data']['id'])
  [delivered]=[m for m in ok('agents.messages',project='project') if m['receiver']==direct_chat]
  assert delivered['state']=='consumed'
  assert jobs()[wake_job['id']]['reportPending'] and not wake_rows()
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db and jobs()[wake_job['id']]['reportPending']
  filler=dict(project='project',sender='agent-second',receiver='agent-delegating',target='next-turn',text='quota fixture')
  filled=[ok('agents.send',id='report-quota-'+str(i),**filler)['sequence'] for i in range(256)]
  assert not req('agents.send',id='report-quota-over',**filler)['ok']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.execute("DROP TRIGGER block_report")
  assert not ok('agents.dispatchPending') and jobs()[wake_job['id']]['reportPending']
  filler_hash=hashlib.sha256(b'quota fixture').hexdigest()
  for sequence in filled:
   ok('agents.cancelMessage',project=filler['project'],sender=filler['sender'],receiver=filler['receiver'],
      id=sequence,payloadSha256=filler_hash)

  def receive_report(outcome,expected_chat='agent-delegating'):
   [notice]=ok('agents.dispatchPending')
   assert notice['chat']==expected_chat and not notice['parent']
   assert ok('agents.flushReports')['delivered']==0
   before=len(requests);assert run(notice['id'])['status']=='completed' and len(requests)==before+1
   prompt=requests[-1]['messages'][-1]['content']
   assert '[子任务结算' in prompt and outcome in prompt
   assert not wake_rows()
   return prompt

  assert 'Task finished with preserved source.' in receive_report('已完成')
  assert not jobs()[wake_job['id']]['reportPending']
  assert run(wake_job['id'])['status']=='failed' and not wake_rows()
  assert send_wake('wake-retract','discarded-wake')['status']=='completed'
  [retract]=wake_rows()
  pending=next(m for m in ok('agents.messages',project='project') if m['receiver']==direct_chat and m['state']=='pending')
  ok('agents.cancelMessage',project='project',id=pending['id'],sender=pending['sender'],receiver=pending['receiver'],payloadSha256=pending['payloadSha256'])
  before=len(requests);assert run(retract['id'])['status']=='completed' and len(requests)==before
  assert not wake_rows()
  create('wake-live-child','hold direct child',chat=direct_chat)
  create('wake-live-sender','send direct wake live-directed',chat='agent-delegating')
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id IN ('wake-live-child','wake-live-sender')")
  worker=lib.dc_open_agent_worker(db);assert worker
  live_cfg=ok('config.model',id='a',revision=revision);live_cfg.update(stream=False,desktop_tools='ask',desktop_file_profile='dsh-rc3')
  done=[]
  thread=threading.Thread(target=lambda:done.append(value(lib.dc_agent_execute(
      worker,b'wake-live-child',enc(live_cfg),b'',C.byref(hooks)))),daemon=True)
  thread.start()
  try:
   assert direct_entered.wait(8)
   assert run('wake-live-sender')['status']=='completed'
   assert not wake_rows()
  finally:
   direct_release.set()
   thread.join(15)
   assert not thread.is_alive()
   lib.dc_close(worker)
  assert done and done[0]['status']=='completed'
  assert 'DIRECT_CHILD_CONTINUATION' in requests[-1]['messages'][-1]['content']
  [redundant]=wake_rows()
  before=len(requests);assert run(redundant['id'])['status']=='completed' and len(requests)==before
  assert not wake_rows()
  assert send_wake('wake-before-review','review-inbox')['status']=='completed'
  [held_wake]=wake_rows()
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
   saved=sql.execute('SELECT state FROM chats WHERE id=?',(direct_chat,)).fetchone()[0]
   ambiguous=json.loads(saved);ambiguous['status']=5;ambiguous['pending']='owned unresolved effect'
   sql.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(ambiguous),direct_chat))
  assert not wake_rows()
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
   sql.execute('UPDATE chats SET state=? WHERE id=?',(saved,direct_chat))
  assert wake_rows()==[held_wake] and run(held_wake['id'])['status']=='completed'
  receive_report('已完成')
  assert send_wake('wake-to-cancel','cancel-settlement')['status']=='completed'
  [stopped_wake]=wake_rows()
  cancel_settlement=True
  try:assert run(stopped_wake['id'])['status']=='cancelled'
  finally:cancel_settlement=False;stop=False
  receive_report('已取消')
  create('crash-origin');create('crash-child',parent='crash-origin')
  assert run('crash-origin')['status']=='completed' and run('crash-child')['status']=='completed'
  direct_target='crash-child'
  assert send_wake('wake-to-crash','unknown-settlement',chat='agent-crash-origin')['status']=='completed'
  direct_target=children[0]['id']
  [crash_wake]=wake_rows()
  lib.dc_close(db)
  before=len(requests)
  killed=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],'--crash-settlement',str(state),
      crash_wake['id'],enc(live_cfg).decode()],timeout=20)
  assert killed.returncode==76 and len(requests)==before
  db=lib.dc_open(str(state).encode());assert db and jobs()[crash_wake['id']]['state']=='interrupted'
  receive_report('结果待核对','agent-crash-origin')
  assert run(crash_wake['id'])['status']=='failed' and not wake_rows()
  print('PASS asynchronous child reports success, cancellation and owner-loss uncertainty once, with no replay')
  if '--settlement-comparison' in sys.argv:
   print(json.dumps(dict(id='child-settlement',accepted=True,parentReceived=True,answerIncluded=True),separators=(',',':')))
  print('PASS direct child mail and wake commit together, deduplicate, reopen, preserve draft and skip a retracted wake')
  if '--mail-wake-comparison' in sys.argv:
   print(json.dumps(dict(id='direct-child',accepted=True,activeNextStep=True,coldSameHistory=True),separators=(',',':')))
  create('uplink-nested','delegate with progress')
  before_approvals=len(approvals)
  before=len(requests);assert run('uplink-nested')['status']=='completed'
  assert len(requests)==before+4 and 'CHILD_UPLINK_nested-uplink' in requests[-1]['messages'][-1]['content']
  assert any(m.get('tool_call_id')=='delegate-progress' for m in requests[-1]['messages'])
  assert [x[0] for x in approvals[before_approvals:]]==['delegate_agent','send_parent_message']
  [nested_wake]=wake_rows();assert nested_wake['chat']=='agent-uplink-nested' and not nested_wake['parent']
  before=len(requests);assert run(nested_wake['id'])['status']=='completed' and len(requests)==before
  create('uplink-cold','send parent return cold-uplink',chat=direct_chat)
  assert run('uplink-cold')['status']=='completed'
  [parent_wake]=wake_rows();assert parent_wake['chat']=='agent-delegating' and parent_wake['model']=='a'
  create('uplink-duplicate','send parent return cold-uplink',chat=direct_chat)
  assert run('uplink-duplicate')['status']=='completed' and wake_rows()==[parent_wake]
  create('uplink-unrelated','send parent return unrelated-uplink')
  assert run('uplink-unrelated')['status']!='completed' and wake_rows()==[parent_wake]
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db and wake_rows()==[parent_wake]
  before=len(requests);assert run(parent_wake['id'])['status']=='completed' and len(requests)==before+1
  assert 'CHILD_UPLINK_cold-uplink' in requests[-1]['messages'][-1]['content']
  assert any(m.get('tool_call_id')=='delegate-owned' for m in requests[-1]['messages'])
  assert not wake_rows()
  print('PASS approved direct child uplink reaches the parked parent, deduplicates and continues the original cold parent')
  if '--return-comparison' in sys.argv:
   print(json.dumps(dict(id='child-uplink',accepted=True,activeParentReceives=True),separators=(',',':')))
  create('delegate-denied','delegate child write');allow=False;count=len(requests);assert run('delegate-denied')['status']!='completed';assert len(requests)==count+1;assert not any(j['parent']=='delegate-denied' for j in jobs().values());allow=True
  def state_for(chat):
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
    return json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(chat,)).fetchone()[0])['messages']
  def active_fork_case(job,kind,source='',prefix=()):
   create(job,'active-fork '+kind,chat=source)
   before=len(requests);previous=len(approvals)
   assert run(job)['status']=='completed'
   branch=[j for j in jobs().values() if j['parent']==job]
   assert len(branch)==1,('missing active fork child',kind,branch)
   child=branch[0]
   assert child['forkSource']==(source or 'agent-'+job) and child['forkThrough']==len(prefix)-1
   child_index=before+(2 if kind=='later' else 1)
   assert child['state']=='succeeded' and len(requests)==child_index+2
   assert [pair[0] for pair in approvals[previous:]]==['delegate_agent']
   child_request=requests[child_index]['messages']
   assert [m['content'] for m in child_request if m['role']=='user']==[m['content'] for m in prefix if m['role']=='user']+['forked child prompt']
   assert [m['tool_call_id'] for m in child_request if m['role']=='tool']==[m['tool_call_id'] for m in prefix if m['role']=='tool']
   assert [m['content'] for m in state_for(child['chat'])[-2:] if m['role']=='user']==['forked child prompt']
   return child,dict(id=kind,users=[m['content'] for m in child_request if m['role']=='user'],
                    toolBeforeFork=any(m['role']=='tool' for m in child_request))
  first_fork,first_trace=active_fork_case('fork-first-turn','first')
  parent_prefix=state_for('agent-first')
  later_fork,later_trace=active_fork_case('fork-later-turn','later','agent-first',parent_prefix)
  create('fork-denied','active-fork denied');allow=False;count=len(requests)
  assert run('fork-denied')['status']!='completed';allow=True
  assert len(requests)==count+1 and not any(j['parent']=='fork-denied' for j in jobs().values())
  cfg=ok('config.model',id='a',revision=revision);cfg['stream']=False;cfg['desktop_tools']='ask';cfg['desktop_file_profile']='dsh-rc3'
  assert value(lib.dc_run_message_with_secret(db,b'agent-first',enc(cfg),b'new parent only',C.byref(hooks),b'',None,None))['status']=='completed'
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
  for child,trace in ((first_fork,first_trace),(later_fork,later_trace)):
   resume_id='fork-after-reopen-'+trace['id']
   create(resume_id,'child cold followup',chat=child['chat']);assert run(resume_id)['status']=='completed'
   trace['cold']=[m['content'] for m in requests[-1]['messages'] if m['role']=='user']
   assert trace['cold']==trace['users']+['child cold followup']
   if '--active-fork-comparison' in sys.argv:print(json.dumps(trace,separators=(',',':')))
  print('PASS approved active-parent fork seeds completed turns only, survives reopen and excludes new parent history')
  verify_recursive_children()
  create('peer','send peer message');before_peer=len(approvals)
  assert run('peer')['status']=='completed'
  assert approvals[before_peer][0]=='send_agent_message'
  assert any(m['sender']=='agent-peer' and m['receiver']=='agent-first' and m['text']=='请保留文件，不要覆盖。' and not m['delivered'] for m in ok('agents.messages',project='project'))
  create('rollback');ok('agents.send',project='project',sender='agent-first',receiver='agent-rollback',id='rollback-mail',text='Must be atomic')
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("CREATE TRIGGER fail_agent_ack BEFORE UPDATE OF ack_sequence ON agent_mailbox_messages BEGIN SELECT RAISE(ABORT,'owned ack failure'); END")
  count=len(requests);assert run('rollback')['status']!='completed';assert len(requests)==count
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT ack_sequence FROM agent_mailbox_messages WHERE message_id='rollback-mail'").fetchone()[0] is None
   assert sql.execute("SELECT state FROM agent_mailbox_claims c JOIN agent_mailbox_messages m ON c.sequence=m.sequence WHERE m.message_id='rollback-mail'").fetchone()==('released',)
   raw=sql.execute("SELECT state FROM chats WHERE id='agent-rollback'").fetchone()[0];assert raw is None or not json.loads(raw).get('messages')
   sql.execute('DROP TRIGGER fail_agent_ack')
  create('restart');
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE agent_jobs SET state='running',generation=123 WHERE id='restart'")
  count=len(requests);lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db and len(requests)==count and jobs()['restart']['state']=='interrupted';assert run('restart')['status']=='failed' and len(requests)==count
  create('claim-crash')
  ok('agents.send',project='project',sender='agent-first',receiver='agent-claim-crash',id='claim-crash-mail',text='Exactly one source projection')
  count=len(requests)
  lib.dc_close(db)
  child=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],'--crash-claim',str(state),enc(cfg).decode()],
                       stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  assert child.returncode==73 and len(requests)==count,(child.returncode,child.stdout,child.stderr)
  claim_states="SELECT c.state FROM agent_mailbox_claims c JOIN agent_mailbox_messages m ON c.sequence=m.sequence WHERE m.message_id='claim-crash-mail' ORDER BY c.rowid"
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute(claim_states).fetchall()==[('claimed',)]
   assert sql.execute("SELECT state FROM chats WHERE id='agent-claim-crash'").fetchone()[0] is None
  db=lib.dc_open(str(state).encode());assert db and len(requests)==count
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:assert sql.execute(claim_states).fetchall()==[('released',)]
  assert value(lib.dc_run(db,b'agent-claim-crash',enc(cfg),b'recover claimed input',C.byref(hooks)))['status']=='completed'
  assert value(lib.dc_run(db,b'agent-claim-crash',enc(cfg),b'next ordinary turn',C.byref(hooks)))['status']=='completed'
  assert sum((m.get('content') or '').count('Exactly one source projection') for m in requests[-1]['messages'])==1
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:assert sql.execute(claim_states).fetchall()==[('released',),('consumed',)]
  print('PASS durable inbox claims on ordinary and scheduled turns; source rollback releases claim; killed owner recovers without duplicate projection')
  create('inbox-backlog')
  for index in range(5):
   ok('agents.send',project='project',sender='agent-first',receiver='agent-inbox-backlog',
      id=f'backlog-{index}',text=f'BACKLOG_ITEM_{index} '+('x'*15000))
  def backlog():
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
    return [row[0] is not None for row in sql.execute(
     "SELECT ack_sequence FROM agent_mailbox_messages WHERE receiver='agent-inbox-backlog' ORDER BY sequence")]
  backlog_begin=len(requests)
  assert value(lib.dc_run(db,b'agent-inbox-backlog',enc(cfg),b'receive first batch',C.byref(hooks)))['status']=='completed'
  assert len(requests)-backlog_begin==2
  initial=requests[backlog_begin]['messages'][-1]['content']
  assert all(f'BACKLOG_ITEM_{i}' in initial for i in range(4)) and 'BACKLOG_ITEM_4' not in initial
  assert 'BACKLOG_ITEM_4' in requests[backlog_begin+1]['messages'][-1]['content']
  assert backlog()==[True]*5
  assert value(lib.dc_run(db,b'agent-inbox-backlog',enc(cfg),b'receive remaining mail',C.byref(hooks)))['status']=='completed'
  assert backlog()==[True]*5
  history='\n'.join(m.get('content') or '' for m in requests[-1]['messages'])
  assert all(history.count(f'BACKLOG_ITEM_{index}')==1 for index in range(5))
  print('PASS bounded inbox backlog delivers a FIFO prefix per step and never blocks admission or duplicates mail')
  create('mail-controls')
  scope=dict(project='project',sender='agent-first',receiver='agent-mail-controls')
  edited=ok('agents.send',**scope,id='edit-mail',text='Original content to replace')
  canceled=ok('agents.send',**scope,id='cancel-mail',text='Canceled content must stay out')
  def controls(id):
   row=next(m for m in ok('agents.messages',project='project') if m['id']==id)
   return dict(scope,id=id,payloadSha256=row['payloadSha256'])
  edit=controls(edited['sequence']);cancel=controls(canceled['sequence'])
  assert not req('agents.editMessage',**dict(edit,sender='agent-second'),text='Wrong sender')['ok']
  assert ok('agents.editMessage',**edit,text='Only the revised text goes to the model')['state']=='pending'
  assert not req('agents.cancelMessage',**edit)['ok']
  assert ok('agents.cancelMessage',**cancel)['state']=='discarded'
  assert ok('agents.cancelMessage',**cancel)['state']=='discarded'
  assert ok('agents.send',**scope,id='edit-mail',text='Original content to replace')==edited
  assert ok('agents.send',**scope,id='cancel-mail',text='Canceled content must stay out')==canceled
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
  loop_timeline=[]
  cancel_claim=True
  original_requests=len(requests)
  canceled_turn=value(lib.dc_run(db,b'agent-mail-controls',enc(cfg),b'Cancel before inbox commit',C.byref(hooks)))
  cancel_claim=False;stop=False
  assert canceled_turn['status']=='cancelled',canceled_turn
  assert len(requests)==original_requests and 'chat.commit' not in loop_timeline,loop_timeline
  assert loop_timeline.index('turn.start')<loop_timeline.index('agent.inbox.claimed')<loop_timeline.index('turn.end'),loop_timeline
  pending={m['id']:m['state'] for m in ok('agents.messages',project='project')}
  assert pending[edited['sequence']]=='pending'
  canceled_timeline=loop_timeline
  loop_timeline=[]
  assert value(lib.dc_run(db,b'agent-mail-controls',enc(cfg),b'Receive pending revision',C.byref(hooks)))['status']=='completed'
  assert loop_timeline.index('turn.start')<loop_timeline.index('agent.inbox.claimed')<loop_timeline.index('chat.commit')<loop_timeline.index('model:request'),loop_timeline
  if '--initial-claim-comparison' in sys.argv:
   print(json.dumps(dict(id='initial-inbox-claim',canceled=canceled_timeline,committed=loop_timeline),separators=(',',':')))
  loop_timeline=None
  history='\n'.join(m.get('content') or '' for m in requests[-1]['messages'])
  assert history.count('Only the revised text goes to the model')==1
  assert 'Original content to replace' not in history and 'Canceled content must stay out' not in history
  states={m['id']:m['state'] for m in ok('agents.messages',project='project')}
  assert states[edited['sequence']]=='consumed' and states[canceled['sequence']]=='discarded'
  late_edit=req('agents.editMessage',**controls(edited['sequence']),text='Already consumed')['ok']
  assert not late_edit
  if '--inbox-control-comparison' in sys.argv:
   print(json.dumps(dict(id='pending-control',accepted=True,
    delivered=[text for text in ('Original content to replace','Canceled content must stay out',
     'Only the revised text goes to the model') if text in history],lateEdit=late_edit),separators=(',',':')))
  print('PASS Desktop sender edit and cancel survive owner reopen; only the current revision reaches the model')
  for case in ('success','scheduled','rollback','cancel','retry'):
   name=f'live-{case}'
   receiver=f'agent-{name}'
   create(name,'exercise live inbox' if case=='scheduled' else 'hello',model='b')
   marker=f'LIVE_ASYNC_INBOX_{case}'
   def enqueue_live(message_id=name,body=marker):
    item=dict(op='agents.send',project='project',sender='agent-first',receiver=receiver,id=message_id,text=body)
    assert value(lib.dc_agent_mail_request(db,enc(item)))['ok']
   active_mail=enqueue_live
   if case=='rollback':
    with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
     sql.execute("CREATE TRIGGER live_ack_failure BEFORE UPDATE OF ack_sequence ON agent_mailbox_messages "
                 "WHEN NEW.message_id='live-rollback' BEGIN SELECT RAISE(ABORT,'owned stage failure'); END")
   cancel_claim=case=='cancel'
   before=len(requests)
   if case=='retry':
    retry_mail=lambda:enqueue_live('arrived-during-retry','LIVE_RETRY_DEFERRED')
    retry_cfg=enc(dict(cfg,desktop_retry_policy='normal'))
    result=value(lib.dc_run_message_with_secret(db,receiver.encode(),retry_cfg,b'exercise live inbox',
     C.byref(hooks),b'',None,None))
   elif case=='scheduled':result=run(name,'b')
   else:result=value(lib.dc_run(db,receiver.encode(),enc(cfg),b'exercise live inbox',C.byref(hooks)))
   cancel_claim=False;stop=False;active_mail=None
   assert result['status']=={'rollback':'failed','cancel':'cancelled'}.get(case,'completed'),result
   assert len(requests)-before=={'rollback':1,'cancel':1,'retry':4}.get(case,2),(case,len(requests)-before)
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
    canonical=json.loads(sql.execute("SELECT state FROM chats WHERE id=?",(receiver,)).fetchone()[0])['messages']
    delivery=sql.execute("SELECT c.state,m.ack_sequence FROM agent_mailbox_messages m "
       "JOIN agent_mailbox_claims c ON m.sequence=c.sequence WHERE m.message_id=?",(name,)).fetchone()
    assert delivery is not None, (case,'no checkpoint for live input')
    claim_state,ack=delivery
    assert claim_state==('released' if case in ('rollback','cancel') else 'consumed')
    if claim_state=='consumed':
     assert canonical[ack]['_dunlin_step_input'] is True and marker in canonical[ack]['content']
    else:assert ack is None and all(marker not in (m.get('content') or '') for m in canonical)
   if case=='rollback':
    with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("DROP TRIGGER live_ack_failure")
    assert value(lib.dc_run(db,receiver.encode(),enc(cfg),None,C.byref(hooks)))['status']=='completed'
    assert len(requests)-before==2
   if case!='cancel':
    first,last=(requests[before]['messages'],requests[before+1]['messages'])
    assert all(marker not in (m.get('content') or '') for m in first)
    assert [m['tool_call_id'] for m in last if m['role']=='tool']==['live-0','live-1']
    assert marker in last[-1]['content'] and '_dunlin_step_input' not in last[-1]
   if case=='retry':
    assert requests[before+1]['messages']==requests[before+2]['messages']
    assert 'LIVE_RETRY_DEFERRED' not in requests[before+2]['messages'][-1]['content']
    assert 'LIVE_RETRY_DEFERRED' in requests[before+3]['messages'][-1]['content']
  print('PASS ordinary and scheduled live inbox after paired tools; rollback/resume, precommit cancel, and unchanged provider retry')
  create('placement',model='b')
  receiver='agent-placement'
  peer=lib.dc_open_agent_worker(db);assert peer
  items=[('next-turn','NEXT_FIRST'),('next-step','STEP_ONE'),('next-turn','NEXT_SECOND'),('next-step','STEP_TWO')]
  def enqueue_placements():
   for target,body in items:
    r=dict(op='agents.send',project='project',sender='agent-first',receiver=receiver,id=body,text=body,target=target)
    assert value(lib.dc_workspace_request(peer,enc(r)))['data']['target']==target
  def observed_batch():
   body=requests[-1]['messages'][-1]['content']
   found=[text for _,text in items if text in body]
   return sorted(found,key=body.index)
  active_mail=enqueue_placements
  assert value(lib.dc_run(db,receiver.encode(),enc(cfg),b'exercise live inbox',C.byref(hooks)))['status']=='completed'
  active_mail=None
  lib.dc_close(peer)
  active_batch=observed_batch()
  assert active_batch==['STEP_ONE','STEP_TWO']
  count=len(requests);lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db and len(requests)==count
  rows={m['text']:(m['target'],m['state']) for m in ok('agents.messages',project='project') if m['receiver']==receiver}
  assert rows['NEXT_FIRST']==rows['NEXT_SECOND']==('next-turn','pending')
  assert rows['STEP_ONE']==rows['STEP_TWO']==('next-step','consumed')
  ok('agents.send',project='project',sender='agent-first',receiver=receiver,id='NEW_STEP',text='NEW_STEP')
  items.append(('next-step','NEW_STEP'))
  assert value(lib.dc_run(db,receiver.encode(),enc(cfg),b'enter new turn',C.byref(hooks)))['status']=='completed'
  first_turn=observed_batch()
  assert first_turn==['NEW_STEP','NEXT_FIRST']
  assert value(lib.dc_run(db,receiver.encode(),enc(cfg),b'enter following turn',C.byref(hooks)))['status']=='completed'
  second_turn=observed_batch()
  assert second_turn==['NEXT_SECOND']
  if '--inbox-target-comparison' in sys.argv:
   print(json.dumps(dict(id='durable-inbox-targets',active=active_batch,first=first_turn,second=second_turn),
      separators=(',',':')))
  print('PASS mixed live inbox targets preserve step FIFO, admit one turn item, and stay pending across restart')
  for mode in ('tool','text','text-rollback'):
   create(mode,model='b')
   receiver=f'agent-{mode}'
   def enqueue_after_text():
    for target,marker in [('next-step','STEP_INPUT'),('next-turn','TURN_INPUT')]:
     fields=dict(op='agents.send',project='project',sender='agent-first',receiver=receiver,
                 id=f'{mode}-{target}',target=target,text=marker)
     assert value(lib.dc_agent_mail_request(db,enc(fields)))['ok']
   active_mail=enqueue_after_text
   if mode=='text-rollback':
    with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
     sql.execute("CREATE TRIGGER fail_tail_ack BEFORE UPDATE OF ack_sequence ON agent_mailbox_messages "
                 "WHEN NEW.message_id='text-rollback-next-step' BEGIN SELECT RAISE(ABORT,'failed text step'); END")
   before=len(requests)
   loop_timeline=[]
   prompt='exercise live inbox' if mode=='tool' else 'exercise live text inbox'
   result=value(lib.dc_run(db,receiver.encode(),enc(cfg),prompt.encode(),C.byref(hooks)))
   active_mail=None
   expected='failed' if mode=='text-rollback' else 'completed'
   assert result['status']==expected,result
   assert len(requests)-before==(1 if mode=='text-rollback' else 2), 'missing continuation after plain text'
   if mode=='text-rollback':
    with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
     saved=json.loads(sql.execute("SELECT state FROM chats WHERE id=?",(receiver,)).fetchone()[0])
     assert saved['active'] and saved['messages'][-1]['content']=='First plain reply'
     sql.execute("DROP TRIGGER fail_tail_ack")
    lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
    assert value(lib.dc_run(db,receiver.encode(),enc(cfg),None,C.byref(hooks)))['status']=='completed'
    assert len(requests)-before==2
   second=requests[before+1]['messages']
   if mode!='tool':
    assert second[-2]['role']=='assistant' and second[-2]['content']=='First plain reply'
   assert 'STEP_INPUT' in second[-1]['content'] and 'TURN_INPUT' not in second[-1]['content']
   pending_until_explicit=len(requests)==before+2
   assert value(lib.dc_run(db,receiver.encode(),enc(cfg),b'explicit new turn',C.byref(hooks)))['status']=='completed'
   assert len(requests)-before==3 and 'TURN_INPUT' in requests[-1]['messages'][-1]['content']
   if mode!='text-rollback' and '--inbox-loop-comparison' in sys.argv:
    print(json.dumps(dict(id='inbox-after-'+mode,accepted=result['status']=='completed',
     first=requests[before]['messages'][-1]['content'],
     second='STEP_INPUT',nextTurn='TURN_INPUT',toolBeforeSecond=any(m['role']=='tool' for m in second),
     startsQueuedTurn=not pending_until_explicit,timeline=loop_timeline),separators=(',',':')))
   loop_timeline=None
  print('PASS plain text settles before a new same-turn inbox step; rollback and cold resume preserve that text')
  assert value(lib.dc_agent_mail_request(db,b'{"op":"agents.create"}'))['error']=='unsupported_operation'
  assert value(lib.dc_agent_mail_request(db,b'{"op":"chats.delete","id":"agent-first"}'))['error']=='unsupported_operation'
  create('mail-rollback-sender');create('mail-rollback-receiver')
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.execute("CREATE TRIGGER fail_mail_send BEFORE INSERT ON agent_mailbox_messages "
               "WHEN NEW.message_id='atomic-send' BEGIN SELECT RAISE(ABORT,'append fault'); END")
  atomic=dict(op='agents.send',project='project',sender='agent-mail-rollback-sender',
              receiver='agent-mail-rollback-receiver',id='atomic-send',text='pending')
  assert not value(lib.dc_agent_mail_request(db,enc(atomic)))['ok']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT count(*) FROM agent_mailbox_members WHERE agent LIKE 'agent-mail-rollback-%'").fetchone()[0]==0
   sql.execute('DROP TRIGGER fail_mail_send')
  assert value(lib.dc_agent_mail_request(db,enc(atomic)))['ok']
  print('PASS separate owner mailbox path denies unrelated operations and rolls back enrollment if enqueue fails')
  fork_args=dict(project='project',model='b',task='Read inherited transcript',parent='first',
                  forkChat='agent-first',revision=revision)
  assert not req('agents.create',**dict(fork_args,id='bad-source',forkChat='agent-foreign'))['ok']
  assert not req('agents.create',**dict(fork_args,id='empty-source',forkChat='agent-cancel',parent=''))['ok']
  cfg_a=ok('config.model',id='a',revision=revision);cfg_a['stream']=False;cfg_a['desktop_tools']='ask';cfg_a['desktop_file_profile']='dsh-rc3'
  payload=b'FORK_FIXTURE_ATTACHMENT_BYTES'
  att=value(lib.dc_attachment_stage(db,b'agent-first',None,b'fork-source.txt',b'file',2,payload,len(payload)))
  assert att['ok'],att
  assert value(lib.dc_run_message_with_secret(db,b'agent-first',enc(cfg_a),b'attach source to parent',
      C.byref(hooks),b'',att['data']['id'].encode(),None))['status']=='completed'
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   sql.create_function('dunlin_attachment_writer_v1',0,lambda:1)
   prior=json.loads(sql.execute("SELECT state FROM chats WHERE id='agent-first'").fetchone()[0])
   prior['messages'][-1]['_dunlin_provider']={'response_id':'PARENT_PRIVATE_CONTINUATION'}
   prior['messages'][-1]['reasoning_content']='PARENT_PRIVATE_REASONING'
   sql.execute("UPDATE chats SET state=? WHERE id='agent-first'",(json.dumps(prior),))
   source=sql.execute("SELECT state FROM chats WHERE id='agent-first'").fetchone()[0]
   sql.execute("CREATE TRIGGER fail_fork BEFORE INSERT ON agent_jobs WHEN NEW.id='fork-atomic' "
               "BEGIN SELECT RAISE(ABORT,'owned fork failure'); END")
  assert not req('agents.create',**dict(fork_args,id='fork-atomic'))['ok']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT count(*) FROM chats WHERE id='agent-fork-atomic'").fetchone()[0]==0
   assert sql.execute("SELECT count(*) FROM extension_forks WHERE chat='agent-fork-atomic'").fetchone()[0]==0
   assert sql.execute("SELECT count(*) FROM attachment_messages WHERE owner='agent-fork-atomic'").fetchone()[0]==0
   sql.execute('DROP TRIGGER fail_fork')
  ok('agents.create',**dict(fork_args,id='fork-atomic'))
  assert jobs()['fork-atomic']['parent']=='first' and jobs()['fork-atomic']['forkSource']=='agent-first'
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   child=json.loads(sql.execute("SELECT state FROM chats WHERE id='agent-fork-atomic'").fetchone()[0])
   inherited=json.loads(source)['messages']
   for message in inherited:
    message.pop('_dunlin_provider',None);message.pop('reasoning_content',None)
   assert child['messages']==inherited and not child['active']
   assert sql.execute("SELECT count(*) FROM attachment_messages WHERE owner='agent-fork-atomic'").fetchone()[0]==1
  before=len(requests);before_approvals=len(approvals)
  assert run('fork-atomic','b')['status']=='completed'
  assert len(requests)==before+1 and len(approvals)==before_approvals and requests[-1]['model']=='owned-b'
  assert any(m.get('tool_call_id')=='write-owned' for m in requests[-1]['messages'])
  assert any(payload.decode() in (m.get('content') or '') for m in requests[-1]['messages'])
  assert 'PARENT_PRIVATE_' not in json.dumps(requests[-1])
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT state FROM chats WHERE id='agent-first'").fetchone()[0]==source
  print('PASS closed history fork preserves tool pairs and attachment references; atomic job failure leaves no orphan')
  assert lib.dc_delete_chat(db,b'agent-second');assert 'second' not in jobs() and 'follow' not in jobs()
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:assert sql.execute("SELECT count(*) FROM agent_mailbox_messages WHERE receiver='agent-second'").fetchone()[0]==0
  lib.dc_close(db)
  print('PASS C scheduler executes real model loop; approved/denied actual file effects; context retained across task models; scoped deduplicated inbox; atomic source/ack rollback; cancellation, no replay, restart and deletion cleanup')
finally:server.shutdown();server.server_close()
