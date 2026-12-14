"""Finite loopback provider for manual CUA checks in the unmodified normal App.
Own data/context/workspace only. Does not approve or inject UI actions.
"""
import plistlib,base64
import argparse,ctypes as C,http.server,json,os,subprocess,threading,time,traceback
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--app',type=Path,required=True);a=p.parse_args()
r=a.scratch.resolve();r.mkdir();home=r/'home';work=r/'work';data=r/'data'
for d in (home,work,data):d.mkdir(mode=0o700)
(work/'compose.yml').write_text('services:\n  owned:\n    image: ubuntu:24.04\n    user: "65534:65534"\n    read_only: true\n    command: ["/bin/sh", "-c", "echo DUNLIN_P1_NATIVE; exec sleep 300"]\n')
endpoint=json.loads(subprocess.check_output(['/usr/local/bin/docker','context','inspect','--format','{{json .Endpoints.docker}}'],text=True))['Host'];assert endpoint.startswith('unix:///')
env=dict(os.environ,HOME=str(home));env['PATH']='/usr/bin:/bin'
subprocess.run(['/usr/local/bin/docker','context','create','owned-p1','--docker','host='+endpoint],env=env,check=True,capture_output=True)
(home/'.docker/config.json').write_text(json.dumps(dict(currentContext='owned-p1',auths={})))
plugins=home/'.docker/cli-plugins';plugins.mkdir()
for tool in ['docker-compose','docker-buildx']: (plugins/tool).symlink_to(Path('/Applications/Docker.app/Contents/Resources/cli-plugins')/tool)
sdk=SDK(a.sdk);lib=sdk.lib
cat=lib.dc_identity_open(os.fsencode(data));ident=sdk.take(lib.dc_identity_request(cat,b'{"op":"list"}'))['data'];lib.dc_identity_close(cat)
directory=Path(next(x['directory'] for x in ident if x['selected']));observations=[];errors=[];steps={};requests=[]
def save():a.report.write_text(json.dumps(dict(observations=observations,errors=errors,requests=requests,steps=steps,directory=str(directory)),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));msgs=q.get('messages',[]);users=[x['content'] for x in msgs if x['role']=='user'];prompt=users[-1] if users else '';name=args=None
   if q.get('tools') and isinstance(prompt,str) and prompt.startswith('P1 '):
    phase=prompt.strip();step=steps.get(phase,0);turn=msgs[max(i for i,x in enumerate(msgs) if x['role']=='user')+1:];tools=[x for x in turn if x['role']=='tool'];last=json.loads(tools[-1]['content']) if tools else None
    requests.append(dict(phase=phase,step=step))
    seq=['docker_compose_up']*3+['docker_compose_ps','docker_compose_logs']+['docker_compose_down']*3+['docker_compose_ps'] if 'next' not in phase else ['docker_compose_up','docker_compose_down','docker_compose_ps']
    if last:
     previous=next(x['tool_calls'][0]['function']['name'] for x in reversed(msgs) if x.get('tool_calls'));observations.append(dict(phase=phase,tool=previous,receipt=last));save()
     if previous in ('docker_compose_up','docker_compose_logs'):name,args='job_status',dict(job_id=last['job_id'])
     elif previous=='job_status':
      if last['state'] not in ('completed','failed','unknown','cancelled'):time.sleep(.1);name,args='job_status',dict(job_id=last['job_id'])
      else:
       assert last['state']=='completed' and last['exit_code']==0,last
       name,args='job_output',dict(job_id=last['job_id'],cursor=0,max_bytes=4096)
     elif previous=='docker_compose_down':assert last['exit_code']==0,last
     elif previous=='docker_compose_ps':assert last['exit_code']==0 and (bool(last['output'].strip())==(step<len(seq))),last
    if name is None and step<len(seq):name,args=seq[step],dict(compose_file='compose.yml');steps[phase]=step+1
    answer='DONE '+phase
   else:answer='P1 Native Docker fixture'
   if name:msg=dict(role='assistant',tool_calls=[dict(index=0,id='p1-'+str(len(requests)),type='function',function=dict(name=name,arguments=json.dumps(args)))]);finish='tool_calls'
   else:msg=dict(role='assistant',content=answer);finish='stop'
   b=(b'data: '+wire(dict(choices=[dict(index=0,delta=msg,finish_reason=finish)]))+b'\n\ndata: [DONE]\n\n') if q.get('stream') else wire(dict(choices=[dict(index=0,message=msg,finish_reason=finish)]))
   self.send_response(200);self.send_header('Content-Type','text/event-stream' if q.get('stream') else 'application/json');self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
  except Exception:errors.append(traceback.format_exc());save();self.send_error(500)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 s=lib.dc_open(os.fsencode(directory));assert s
 sdk.get(s,'config.save',revision=0,providers=[],models=[dict(id='owned-model',name='P1 finite native provider',endpoint=f'http://127.0.0.1:{peer.server_port}/v1',model='p1-native',protocolName='chat',maxOutput=512,authentication='none',toolTimeoutMs=15000,maxRounds=128)])
 for mode in ['request','agent','full-access']:
  chat='p1-'+mode;assert lib.dc_add_chat(s,chat.encode(),('P1 '+mode).encode(),os.fsencode(work));sdk.get(s,'chats.update',id=chat,field='model',value='owned-model');sdk.get(s,'permissions.set',chat=chat,mode=mode)
 lib.dc_close(s);save()
 cmd=[str(a.app.resolve()/'Contents/MacOS'/plistlib.loads((a.app/'Contents/Info.plist').read_bytes())['CFBundleExecutable']),'--data-dir',str(data)]
 assert Path(cmd[0]).is_file(),cmd
 (r/'OWNER').write_text('P1 normal Debug native UI; owned data/context/workspace only; parent archives then removes\n')
 proc=subprocess.Popen(cmd,env=env,stdout=open(r/'app.stdout','w'),stderr=open(r/'app.stderr','w'));(r/'app.pid').write_text(str(proc.pid));(r/'ready').touch();print(json.dumps(dict(pid=proc.pid,command=cmd,directory=str(directory))),flush=True)
 try:
  seen=set()
  while not (r/'finish').exists() and proc.poll() is None:
   try:
    with sqlite3.connect('file:'+str(directory/'conversations.sqlite')+'?mode=ro',uri=True) as db:
     db.row_factory=sqlite3.Row
     for table in ['docker_broker_audit','docker_broker_audit_events','process_jobs','grant_decision_audit']:
      try:
       for row in db.execute('SELECT * FROM '+table):
        event=json.dumps(dict(table=table,row=dict(row)),sort_keys=True,default=lambda b: {"base64":base64.b64encode(b).decode()})
        if event not in seen:
         seen.add(event)
         with (r/'audit-timeline.jsonl').open('a') as f:f.write(event+'\n')
      except sqlite3.OperationalError:pass
   except sqlite3.OperationalError:pass
   time.sleep(.05)
 finally:
  if proc.poll() is None:proc.terminate()
  proc.wait(timeout=15);save()
  with sqlite3.connect('file:'+str(directory/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   for table in ['docker_broker_audit','docker_broker_audit_events','grant_decision_audit','process_jobs','tool_records','grant_records','run_records']:
    try:
     db.row_factory=sqlite3.Row;rows=[dict(x) for x in db.execute('SELECT * FROM '+table)];(r/(table+'.json')).write_text(json.dumps(rows,indent=2,default=lambda b: {'base64':base64.b64encode(b).decode()})+'\n')
    except Exception as e:(r/(table+'.json')).write_text(json.dumps(dict(error=str(e)))+'\n')
  broker=a.app/'Contents/Helpers/dunlin-docker-broker';st=work.stat()
  cleanup=subprocess.run([str(broker),str(work),'docker_compose_down','compose.yml',str(st.st_dev),str(st.st_ino)],env=env,capture_output=True,text=True,timeout=30)
  (r/'cleanup.log').write_text(cleanup.stdout+cleanup.stderr);assert cleanup.returncode==0,cleanup.stderr
