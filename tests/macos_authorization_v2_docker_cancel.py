"""Real owned Compose dependency wait -> existing job_cancel -> unknown -> down.
Validates the existing cancellation boundary; does not promise engine rollback.
"""
import argparse,hashlib,http.server,json,os,subprocess,threading,time
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('workspace',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);a=p.parse_args();root=a.scratch.resolve();root.mkdir();work=a.workspace.resolve();state=root/'state';state.mkdir(mode=0o700);sdk=SDK(a.sdk)
(work/'compose-cancel.yml').write_text('''services:
  seed:
    image: ubuntu:24.04
    user: "65534:65534"
    command: ["/bin/sleep", "300"]
    healthcheck:
      test: ["CMD", "/bin/false"]
      interval: 1s
      timeout: 1s
      retries: 300
  waiting:
    image: ubuntu:24.04
    user: "65534:65534"
    command: ["/bin/sleep", "300"]
    depends_on:
      seed:
        condition: service_healthy
''')
st=work.stat();project='dunlin-'+hashlib.sha256(f'{st.st_dev}:{st.st_ino}'.encode()).hexdigest()[:32];events=[];cancelled=False;terminal=None;job=None
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  global cancelled,terminal,job
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));tools=[x for x in q['messages'] if x['role']=='tool'];name,args=None,None
  if not tools:name,args='docker_compose_up',dict(compose_file='compose-cancel.yml')
  else:
   previous=q['messages'][-2]['tool_calls'][0]['function']['name'];last=json.loads(tools[-1]['content']);events.append(dict(tool=previous,result=last))
   if previous=='docker_compose_up':job=last['job_id'];name,args='job_status',dict(job_id=job)
   elif previous=='job_status':
    if not cancelled:
     deadline=time.monotonic()+6
     while time.monotonic()<deadline:
      r=subprocess.run(['/usr/local/bin/docker','ps','-aq','--filter','label=com.docker.compose.project='+project],capture_output=True,text=True,check=True)
      if r.stdout.strip():break
      time.sleep(.05)
     assert r.stdout.strip(),'engine effect must exist before cancellation';events.append(dict(engine_container_observed_before_cancel=True));cancelled=True;name,args='job_cancel',dict(job_id=job)
    elif last['state'] in ['unknown','cancelled','failed']:
     terminal=last;name,args='docker_compose_down',dict(compose_file='compose-cancel.yml')
    else:time.sleep(.1);name,args='job_status',dict(job_id=job)
   elif previous=='job_cancel':name,args='job_status',dict(job_id=job)
   elif previous=='docker_compose_down':assert last['exit_code']==0,last;name,args='docker_compose_ps',dict(compose_file='compose-cancel.yml')
   elif previous=='docker_compose_ps':assert last['exit_code']==0 and not last['output'].strip(),last
  if name:message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]);finish='tool_calls'
  else:message=dict(role='assistant',content='Owned cancellation and cleanup observed');finish='stop'
  raw=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 try:
  s=sdk.lib.dc_open(os.fsencode(state));assert s;assert sdk.lib.dc_add_chat(s,b'owned',b'Owned Docker cancellation',os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode='request');sdk.lib.dc_close(s)
  (root/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-cancel-docker',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=64,max_calls=64,max_output_bytes=262144,tool_timeout_ms=15000)))
  (root/'input.txt').write_text('Cancel the owned Compose wait through its job ID, inspect and clean the exact owned project.')
  r=subprocess.run([str(a.host.resolve()),str(state),str(root/'config.json'),str(root/'input.txt'),'allow'],capture_output=True,text=True,timeout=35)
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:audit=db.execute('SELECT action,state,exit_code,output_sha256 FROM docker_broker_audit ORDER BY at').fetchall()
  result=dict(command=r.args,exit_code=r.returncode,events=events,terminal=terminal,project=project,audit=audit,stdout=r.stdout,stderr=r.stderr);a.report.write_text(json.dumps(result,indent=2)+'\n');assert r.returncode==0 and terminal,result
  assert sum(x[0]=='docker_compose_up' for x in audit)==1,audit
  assert next(x for x in audit if x[0]=='docker_compose_up')[1:3]==('returned',-1),audit
  print('PASS actual engine effect observed, existing job_cancel reached non-completed terminal, unknown effect audited without replay, explicit down left project empty')
 finally:
  peer.shutdown()
  # Even an interrupted assertion must clean only this derived owned project.
  broker=a.host.resolve().parents[1]/'Helpers/dunlin-docker-broker'
  cleanup=subprocess.run([str(broker),str(work),'docker_compose_down','compose-cancel.yml',str(st.st_dev),str(st.st_ino)],capture_output=True,text=True,timeout=20)
  a.report.with_suffix('.cleanup.log').write_text(cleanup.stdout+cleanup.stderr or '(empty)\n');assert cleanup.returncode==0,cleanup.stderr
