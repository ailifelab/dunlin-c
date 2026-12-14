"""Native UI approvals/reuse plus real signed broker/engine. Own service only.
Operator uses CUA to approve exactly this finite predeclared action sequence.
"""
import argparse,ctypes as C,http.server,json,os,subprocess,threading,time,traceback
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--manual-launch',action='store_true');a=p.parse_args();root=a.scratch.resolve();root.mkdir();data=root/'data';work=root/'work';home=root/'home'
for x in [data,work,home]:x.mkdir(mode=0o700)
(work/'compose.yml').write_text('services:\n  owned:\n    image: ubuntu:24.04\n    user: "65534:65534"\n    read_only: true\n    command: ["/bin/sh", "-c", "echo DUNLIN_NATIVE_DOCKER; exec sleep 300"]\n')
# A private Docker context points the unsandboxed broker at the existing local
# Desktop engine. Only endpoint metadata is injected; no credentials, socket
# files, user Docker config or sandbox grants are copied.
ep=json.loads(subprocess.check_output(['/usr/local/bin/docker','context','inspect','--format','{{json .Endpoints.docker}}'],text=True))['Host'];assert ep.startswith('unix:///')
for cmd in [['/usr/local/bin/docker','context','create','dunlin-owned','--docker','host='+ep],['/usr/local/bin/docker','context','use','dunlin-owned']]:subprocess.run(cmd,env={'HOME':str(home),'PATH':'/usr/bin:/bin','LANG':'C'},check=True,capture_output=True)
sdk=SDK(a.sdk);lib=sdk.lib;P,S=C.c_void_p,C.c_char_p
for n,args,res in [('dc_identity_open',[S],P),('dc_identity_request',[P,S],P),('dc_identity_close',[P],None)]:getattr(lib,n).argtypes=args;getattr(lib,n).restype=res
cat=lib.dc_identity_open(os.fsencode(data));ident=sdk.take(lib.dc_identity_request(cat,b'{"op":"list"}'))['data'];lib.dc_identity_close(cat);directory=Path(next(x['directory'] for x in ident if x['selected']))
sequence=['docker_compose_up','docker_compose_up','docker_compose_ps','docker_compose_logs','docker_compose_down','docker_compose_down','docker_compose_ps'];steps={};observations=[];errors=[]
def save():a.report.write_text(json.dumps(dict(observations=observations,errors=errors),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));messages=q['messages'];users=[x['content'] for x in messages if x['role']=='user'];prompt=users[-1] if users else ''
   name,args=None,None
   if q.get('tools') and prompt.startswith('native docker '):
    mode=prompt.removeprefix('native docker ');step=steps.get(mode,0)
    tools=[x for x in messages if x['role']=='tool'];last=json.loads(tools[-1]['content']) if tools else None
    if last:
     tool=messages[-2]['tool_calls'][0]['function']['name'];observations.append(dict(mode=mode,tool=tool,receipt=last));save()
     if tool in ['docker_compose_up','docker_compose_logs']:
      name,args='job_status',dict(job_id=last['job_id'])
     elif tool=='job_status':
      if last['state'] not in ['completed','failed','unknown','cancelled']:time.sleep(.1);name,args='job_status',dict(job_id=last['job_id'])
      else:assert last['state']=='completed' and last['exit_code']==0,last
     elif tool=='docker_compose_ps':
      assert last['exit_code']==0
      assert (bool(last['output'].strip()))==(step<7),last
     elif tool=='docker_compose_down':assert last['exit_code']==0,last
    if not name and step<len(sequence):name,args=sequence[step],dict(compose_file='compose.yml');steps[mode]=step+1
    answer='DONE docker '+mode
   else:answer='Owned Docker approval acceptance'
   if name:message=dict(role='assistant',tool_calls=[dict(index=0,id='call-'+str(len(observations)),type='function',function=dict(name=name,arguments=json.dumps(args)))]);finish='tool_calls'
   else:message=dict(role='assistant',content=answer);finish='stop'
   if q.get('stream'):
    b=b'data: '+wire(dict(choices=[dict(index=0,delta=message,finish_reason=finish)]))+b'\n\ndata: [DONE]\n\n';kind='text/event-stream'
   else:b=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));kind='application/json'
   self.send_response(200);self.send_header('Content-Type',kind);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
  except Exception:errors.append(traceback.format_exc());save()
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 try:
  s=lib.dc_open(os.fsencode(directory));assert s
  sdk.get(s,'config.save',revision=0,providers=[],models=[dict(id='owned-model',name='Owned Docker UI fixture',endpoint=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-docker-native',protocolName='chat',maxOutput=512,authentication='none',toolTimeoutMs=15000,maxRounds=64)])
  for mode in ['request','agent','full-access']:
   chat='owned-'+mode;assert lib.dc_add_chat(s,chat.encode(),('Owned Docker '+mode).encode(),os.fsencode(work));sdk.get(s,'chats.update',id=chat,field='model',value='owned-model');sdk.get(s,'permissions.set',chat=chat,mode=mode)
  lib.dc_close(s)
  cmd=[str(a.host.resolve()),'--data-dir',str(data)]
  if a.manual_launch:
   (root/'ready-for-cua').touch();print('Ready for CUA native app launch',flush=True)
   deadline=time.monotonic()+600
   while time.monotonic()<deadline:
    progress=root/'native-progress.json'
    if progress.exists() and json.loads(progress.read_text()).get('done'):break
    time.sleep(.05)
   assert progress.exists() and json.loads(progress.read_text()).get('done'),'native UI did not complete assertions'
   a.report.with_suffix('.stdout.log').write_text('\n'.join(json.loads(progress.read_text())['events'])+'\n')
  else:
   proc=subprocess.Popen(cmd,env=dict(os.environ,HOME=str(home)),stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True);(root/'host.pid').write_text(str(proc.pid));print('Owned native Docker PID',proc.pid,flush=True)
   stdout,stderr=proc.communicate(timeout=300);a.report.with_suffix('.stdout.log').write_text(stdout);a.report.with_suffix('.stderr.log').write_text(stderr or '(empty)\n');assert proc.returncode==0,(proc.returncode,stdout,stderr)
  assert not errors,errors
  assert steps==dict(request=7,agent=7,**{'full-access':7}),steps
  with sqlite3.connect('file:'+str(directory/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   audit=db.execute('SELECT project,action,via,state,exit_code,output_sha256 FROM docker_broker_audit').fetchall();grants=db.execute('SELECT via,first_approved_at,approved_by FROM grant_decision_audit ORDER BY grant_id').fetchall()
  assert all(x[3]=='returned' and x[4]==0 for x in audit),audit
  assert any(x[0]=='turn_class' for x in grants),grants
  save();j=json.loads(a.report.read_text());j.update(exit_code=0,command=cmd,audit=audit,grants=grants);a.report.write_text(json.dumps(j,indent=2)+'\n');print('PASS actual native Docker request=4 panels, agent=2 panels with turn_class reuse, full-access=0; all real broker effects/audits settled')
 finally:
  peer.shutdown()
  # This fixture owns the supplied app and project. Never leave a manually
  # launched test instance able to start a later action after failed assertions.
  if not (root/'native-progress.json').exists() or not json.loads((root/'native-progress.json').read_text()).get('done'):
   import signal
   for line in subprocess.check_output(['ps','-axo','pid=,command='],text=True).splitlines():
    parts=line.strip().split(None,1)
    if len(parts)==2 and parts[1].startswith(str(a.host.resolve())):os.kill(int(parts[0]),signal.SIGTERM)
  broker=a.host.resolve().parents[1]/'Helpers/dunlin-docker-broker';st=work.stat()
  cleanup=subprocess.run([str(broker),str(work),'docker_compose_down','compose.yml',str(st.st_dev),str(st.st_ino)],capture_output=True,text=True,timeout=20)
  a.report.with_suffix('.cleanup.log').write_text(cleanup.stdout+cleanup.stderr or '(empty)\n');assert cleanup.returncode==0,cleanup.stderr
