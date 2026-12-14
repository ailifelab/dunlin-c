"""Real owner crashes at production pending/admission boundaries; no tool spawn.
Finite local provider and exact predefined approval only. Never uses user data,
credentials, real model commands or any Docker effect.
"""
import argparse,ctypes as C,http.server,json,os,subprocess,sys,threading
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('sdk',type=Path);p.add_argument('legacy_sdk',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--child',choices=['tool.pre_execute','tool.start']);a=p.parse_args()
root=a.scratch.resolve()
def snapshot(directory):
 with sqlite3.connect(str(directory/'conversations.sqlite')) as db:
  checkpoint=json.loads(db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()[0])
  try:events=db.execute('SELECT chat,run,proposal,call_id FROM macos_dispatch_admissions').fetchall()
  except sqlite3.OperationalError:events=[]
  jobs=db.execute('SELECT count(*) FROM process_jobs').fetchone()[0]
 return dict(checkpoint=checkpoint,admissions=events,job_count=jobs)
if a.child:
 sdk=SDK(a.sdk);lib=sdk.lib;data=root/'data';work=root/'work';db=lib.dc_open(os.fsencode(data));assert db
 assert lib.dc_add_chat(db,b'owned',b'W1 controlled crash',os.fsencode(work))
 EV=C.CFUNCTYPE(None,C.c_void_p,C.c_char_p,C.c_char_p);AP=C.CFUNCTYPE(C.c_int,C.c_void_p,C.c_char_p,C.c_char_p);CA=C.CFUNCTYPE(C.c_int,C.c_void_p)
 class Hooks(C.Structure):_fields_=[('user',C.c_void_p),('event',EV),('approve',AP),('cancelled',CA)]
 @EV
 def event(ctx,name,text):
  print('EVENT',name.decode(),flush=True)
  if name.decode()==a.child:os._exit(73)
 @AP
 def approve(ctx,name,args):
  assert name==b'docker_compose_up' and json.loads(args)==dict(compose_file='compose.yml')
  return 1
 @CA
 def cancelled(ctx):return 0
 hooks=Hooks(None,event,approve,cancelled)
 config=(root/'config.json').read_bytes();result=sdk.take(lib.dc_run(db,b'owned',config,b'W1 exact predeclared command',C.byref(hooks)));print(result,flush=True)
 raise AssertionError('Expected controlled crash was not reached')
root.mkdir();rows=[];requests=[]
def save():a.report.write_text(json.dumps(dict(rows=rows,requests=requests),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(dict(case=self.server.case,tool_results=sum(x['role']=='tool' for x in q['messages'])));save()
  msg=dict(role='assistant',content=None,tool_calls=[dict(id='owned-crash',type='function',function=dict(name='docker_compose_up',arguments=json.dumps(dict(compose_file='compose.yml'))))])
  b=wire(dict(choices=[dict(index=0,message=msg,finish_reason='tool_calls')]))
  self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 sdk=SDK(a.sdk)
 try:
  for case,event,source in [('admitted-unsettled','tool.start',a.sdk),('versioned-not-admitted','tool.pre_execute',a.sdk),('legacy-not-admitted','tool.pre_execute',a.legacy_sdk)]:
   owned=root/case;owned.mkdir();data=owned/'data';data.mkdir(mode=0o700);work=owned/'work';work.mkdir()
   (work/'compose.yml').write_text('services:\n  owned:\n    image: ubuntu:24.04\n    user: "65534:65534"\n    read_only: true\n    command: ["/usr/bin/true"]\n')
   config=wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-recovery',protocol='chat',stream=False,desktop_tools='ask',max_rounds=4,max_calls=4,max_output_bytes=65536))
   (owned/'config.json').write_bytes(config);peer.case=case
   command=[sys.executable,'-B',str(Path(__file__).resolve()),str(source.resolve()),str(a.legacy_sdk.resolve()),str(owned),str(a.report.resolve()),'--child',event]
   child=subprocess.run(command,capture_output=True,text=True,timeout=30)
   log=a.report.parent/(a.report.stem+'-'+case+'.child.log');log.write_text(child.stdout+child.stderr or '(empty)\n')
   row=dict(case=case,command=command,child_exit=child.returncode,child_log=str(log));rows.append(row);save();assert child.returncode==73,row
   row['before']=snapshot(data);save();assert row['before']['job_count']==0,row
   before_requests=len(requests)
   for repeat in range(2):
    db=sdk.lib.dc_open(os.fsencode(data));assert db,row;sdk.lib.dc_close(db)
    row['after'+str(repeat)]=snapshot(data)
   after=row['after1']['checkpoint'];admitted=case=='admitted-unsettled';versioned=case!='legacy-not-admitted'
   assert bool(row['before']['checkpoint'].get('_dunlin_command_dispatch'))==versioned,row
   assert bool(row['before']['admissions'])==admitted,row
   assert row['after0']==row['after1'],row
   assert len(requests)==before_requests and row['after1']['job_count']==0,row
   if case=='versioned-not-admitted':
    assert not after.get('pending') and after['active'] is False,row
    assert after['status']==1,row # AH_FAILED=1 in dunlin/compact/agent.h.
    assert after['messages'][-1]['_dunlin_observation']=='not_executed',row
   else:
    assert after['pending']=='owned-crash' and after['active'] is True,row
    assert after['status']==5,row # AH_UNKNOWN=5 in dunlin/compact/agent.h.
   save()
 finally:peer.shutdown();save()
print('PASS real crashes: admitted/unsettled unknown; new/no-admission failed; legacy/no-admission unknown; startup-only, idempotent and no dispatch/replay')
