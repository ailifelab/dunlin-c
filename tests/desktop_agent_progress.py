#!/usr/bin/env python3
"""Real shared desktop Loop, HTTP wire, persistence, progress and approval effects.
All model/vault peers are fixtures; this is not live model/UI acceptance.
"""
import socketserver
import ctypes as C, http.server, json, os, pathlib, subprocess, sys, tempfile, threading
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_read_view',[S,S],P),('dc_workspace_request',[P,S],P),('dc_agent_execute',[P,S,S,S,P],P),('dc_run_with_secret',[P,S,S,S,P,S],P)]:
 fn=getattr(lib,name);fn.argtypes=args;fn.restype=result
EV=C.CFUNCTYPE(None,P,S,S);AP=C.CFUNCTYPE(C.c_int,P,S,S);CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
def enc(v):return json.dumps(v,ensure_ascii=False).encode()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def read_op(op,**fields):return value(lib.dc_read_view(os.fsencode(root),enc(dict(op=op,**fields))))
def read(chat=None,**fields):return read_op('chat.progress',chat=chat or current,**fields)
def history(chat=None,**fields):return read_op('chat.progress.history',chat=chat or current,**fields)
plans=[dict(content='Inspect fixture',status='in_progress'),dict(content='Report verified result',status='pending')]
completed=[dict(content=p['content'],status='completed') for p in plans]
requests=[];errors=[];commits=[];approvals=[];scenario='normal';stage=0;cancel=False
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  global stage
  try:
   assert not self.headers.get('Authorization')
   body=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(body);stage+=1
   names=[t['function']['name'] for t in body.get('tools',[])];assert ('todo_write' in names)==(scenario!='no-tools'),names
   tool=None
   if scenario in ('simple','new-turn','no-tools'):message=dict(role='assistant',content='A short answer.')
   elif stage==1:tool=('todo_write',dict(todos=plans))
   elif scenario=='clear' and stage in (2,3):tool=('todo_write',dict(todos=[]))
   elif stage==2:tool=('write_file',dict(path='must-not-exist.txt',text='denied effect')) if scenario=='denied' else ('read_file',dict(path='observed.txt'))
   elif scenario=='slice' and 3<=stage<=7:tool=('todo_write',dict(todos=plans))
   elif scenario=='slice' and stage==8:message=dict(role='assistant',content='Still working.')
   elif scenario=='slice' and stage==9:tool=('todo_write',dict(todos=completed))
   elif (stage==3 and scenario=='early') or (stage>=3 and scenario=='stall'):
    message=dict(role='assistant',content='Taking a look.')
   elif stage==3 or scenario=='early' and stage==4:
    assert any(m.get('role')=='tool' and 'Observed fixture result' in (m.get('content') or '') for m in body['messages'])
    tool=('todo_write',dict(todos=completed))
   else:message=dict(role='assistant',content='I read observed.txt and verified: Observed fixture result. No files were modified.')
   if tool:message=dict(role='assistant',content=None,tool_calls=[dict(id='step-'+str(stage),type='function',function=dict(name=tool[0],arguments=json.dumps(tool[1])))])
   raw=enc(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if tool else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except BaseException as e:errors.append(repr(e));self.close_connection=True
@EV
def event(_,name,text):
 global cancel
 try:
  if name==b'chat.commit':
   notice=json.loads(text);p=read(through=notice['through']);assert p['ok'];commits.append(p['data'])
   if scenario=='cancel' and p['data']['counts']['inProgress']==1:cancel=True
   if scenario=='clear' and len({x['sourceSequence'] for x in commits if not x['todos'] and x['sourceSequence'] >= 0}) == 2:
    cancel=True
 except BaseException as e:errors.append(repr(e))
@AP
def approval(_,name,args):approvals.append(name.decode());return 0
@CA
def cancelled(_):return int(cancel)
hooks=Hooks(None,event,approval,cancelled);os.environ['no_proxy']=os.environ['NO_PROXY']='*'
class ThreadServer(socketserver.ThreadingMixIn,http.server.HTTPServer):daemon_threads=True
server=ThreadServer(('127.0.0.1',0),Model);thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
try:
 with tempfile.TemporaryDirectory(prefix='dunlin-progress-') as tmp:
  base=pathlib.Path(tmp);root=base/'identity';root.mkdir(mode=0o700);work=base/'project';work.mkdir()
  (work/'observed.txt').write_text('Observed fixture result');db=lib.dc_open(str(root).encode());assert db
  config=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',stream=False,max_tokens=1024,desktop_tools='readOnly')
  if sys.platform=='darwin':config['desktop_file_profile']='dsh-rc3'
  def run(prompt):
   worker=None
   if scenario=='slice':
    lib.dc_open_chat_worker.argtypes=[P,S]
    lib.dc_open_chat_worker.restype=P
    worker=lib.dc_open_chat_worker(db,current.encode())
    assert worker
   try:return value(lib.dc_run_with_secret(worker or db,current.encode(),enc(config),prompt.encode(),C.byref(hooks),b''))
   finally:
    if worker:lib.dc_close(worker)
  for scenario in (['early','stall','slice'] if sys.platform=='darwin' else [])+['normal','denied','cancel','simple','no-tools','clear']:
   current=scenario;stage=0;cancel=False;commits.clear();approvals.clear()
   directory=work
   if scenario=='slice':
    directory=base/'slice'
    directory.mkdir()
    (directory/'observed.txt').write_text('Observed fixture result')
    assert value(lib.dc_workspace_request(db,enc(dict(op='projects.create',id='slice-project',name='Slice',path=str(directory),instructions='',model='',policy='ask',context=[]))))['ok']
   assert lib.dc_add_chat(db,current.encode(),current.encode(),str(directory).encode())
   config['desktop_tools']='ask' if scenario=='denied' else 'noTools' if scenario=='no-tools' else 'readOnly'
   result=run('Inspect the owned fixture then report the observed result.');assert not errors,errors
   p=read()['data'];assert not (work/'must-not-exist.txt').exists()
   if scenario=='slice':
    assert stage==10 and result['status']=='completed' and p['counts']['completed']==2,(stage,result,p)
   elif scenario=='early':
    assert stage==5 and result['status']=='completed' and p['counts']['completed']==2,(stage,result,p)
    assert '2/2' in result['text'] and 'Inspect fixture' in result['text'] and 'todo_write' in str(requests[-2]['messages'][-1]),result
   elif scenario=='stall':
    assert stage==4 and result['status']=='failed' and not p['active'] and not p['counts']['completed'],(stage,result,p)
   elif scenario=='normal':
    assert result['status']=='completed' and stage==4,result
    assert p['counts']==dict(pending=0,inProgress=0,completed=2) and p['runStatus']=='completed' and not p['active'],p
    assert any(x['counts']['inProgress']==1 for x in commits) and any(x['counts']['completed']==2 for x in commits)
    original=p;lib.dc_close(db);db=lib.dc_open(str(root).encode());assert read()['data']==original
    for bound in [-1,True,'1',None,2**63]:assert not read(through=bound)['ok'],bound
    assert not read(chat='normal\0other')['ok'];assert not read(chat='missing')['ok']
    assert not read(through=0)['data']['todos']
   elif scenario=='denied':assert result['status']=='denied' and approvals==['write_file'] and p['counts']['inProgress']==1 and not p['counts']['completed'],(result,approvals,p)
   elif scenario=='cancel':assert result['status']=='cancelled' and not approvals and p['counts']['inProgress']==1 and not p['counts']['completed'],(result,p)
   elif scenario=='clear':
    assert result['status']=='cancelled' and stage==3 and not approvals,(result,stage,approvals)
    assert not p['todos'] and p['hasHistory'] and not p['active'] and p['runStatus']=='cancelled',p
    lib.dc_close(db);db=lib.dc_open(str(root).encode());assert db and read()['data']==p
    versions=history()['data']['items']
    assert [v['changed'] for v in versions]==[False,True,True],versions
    assert [v['snapshot']['todos'] for v in versions]==[[],[],plans],versions
    assert all(v['kind']=='update' and v['proposalSequence']<v['sourceSequence'] for v in versions),versions
    assert versions[0]['sourceSequence']==p['sourceSequence'] and stage==3
   else:assert result['status']=='completed' and not p['todos'],(result,p)
   print('PASS shared desktop Loop',scenario,result['status'],p['counts'],flush=True)
  current='normal';scenario='new-turn';stage=0;cancel=False;config['desktop_tools']='readOnly'
  recent=history(limit=1)['data'];assert len(recent['items'])==1
  newest,=recent['items'];assert newest['snapshot']['todos']==completed and newest['changed']
  assert newest['proposalSequence'] < newest['sourceSequence'] and newest['turnSequence']==0
  older=history(before=recent['nextBefore'],limit=1)['data'];original,=older['items']
  assert original['snapshot']['todos']==plans and original['callID']=='step-1' and 'nextBefore' not in older
  assert history(chat='cancel')['data']['items'][0]['snapshot']['todos']==plans
  assert not history(limit=21)['ok'] and not history(before=0)['ok'] and not history(before=None)['ok']
  assert run('Simple fresh question')['status']=='completed'
  assert not read()['data']['todos'] and read()['data']['hasHistory']
  assert history()['data']['items'][0]['kind']=='turnStart'
  print('PASS durable Todo history: exact source and proposal, exclusive pagination, cancellation and reset')
  def workspace(op,**fields):
   response=value(lib.dc_workspace_request(db,enc(dict(op=op,**fields))))
   assert response['ok'],response
   return response.get('data')
  models=[dict(id='owned',name='Owned',endpoint=config['base_url'],model='fixture',
               protocolName='chat',authentication='none',maxOutput=1024)]
  revision=workspace('config.save',revision=0,models=models,providers=[])['revision']
  other=base/'other';other.mkdir()
  for project,path in [('project',work),('other',other)]:
   workspace('projects.create',id=project,name=project,path=str(path),instructions='',model='owned',policy='ask',context=[])
  def agent(id,project,chat=''):
   workspace('agents.create',id=id,project=project,model='owned',revision=revision,task=id,chat=chat)
  cfg=workspace('config.model',id='owned',revision=revision)
  cfg.update(stream=False,desktop_tools='ask')
  if sys.platform=='darwin':cfg['desktop_file_profile']='dsh-rc3'
  for job,phase,project in [('read','normal','project'),('blocked','denied','project'),
                            ('stopped','cancel','project'),('foreign','simple','other')]:
   scenario=phase;stage=0;cancel=False;current='agent-'+job
   agent(job,project)
   run_status=value(lib.dc_agent_execute(db,job.encode(),enc(cfg),b'',C.byref(hooks)))['status']
   assert run_status==dict(normal='completed',denied='denied',cancel='cancelled',simple='completed')[phase],(job,run_status,errors)
  agent('latest','project','agent-read')
  page=read_op('agents.progress',project='project',limit=1)
  assert page['ok'],page
  first,=page['data']['items']
  assert first['job']=='latest' and first['chat']=='agent-read' and first['jobState']=='queued'
  assert first['runStatus']=='completed' and first['todos']==completed,first
  fixture=os.environ.get('DUNLIN_TODO_NATIVE')
  if fixture: subprocess.run([fixture,str(root),'normal','project'],check=True,timeout=30)
  agent('enqueued-while-paging','project','agent-blocked')
  rest=read_op('agents.progress',project='project',before=page['data']['nextBefore'],
               snapshotThrough=page['data']['snapshotThrough'])['data']
  assert [r['job'] for r in rest['items']]==['stopped','blocked'],rest
  assert rest['items'][0]['jobState']=='cancelled' and rest['items'][1]['jobState']=='failed',rest
  assert all(row['todos']==plans and row['counts']['completed']==0 for row in rest['items']),rest
  assert rest['snapshotThrough']==page['data']['snapshotThrough']
  fresh=read_op('agents.progress',project='project',limit=1)['data']['items'][0]
  assert fresh['job']=='enqueued-while-paging' and fresh['runStatus']=='denied'
  assert not read_op('agents.progress',project='missing')['ok']
  assert not read_op('agents.progress',project='project',before=0)['ok']
  assert [r['job'] for r in read_op('agents.progress',project='other')['data']['items']]==['foreign']
  print('PASS real project Agent progress: latest job and last chat run tracked separately, scoped pagination, failure and cancellation')
  lib.dc_close(db)
  print('PASS durable progress at commit prefixes, restart, new-turn reset, chat isolation; denied command never runs; no-tools remains tool-free; no automatic completion after cancellation')
finally:server.shutdown();server.server_close();thread.join(5)
