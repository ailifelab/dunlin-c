"""Signed native narrow broker lifecycle/error seams; requires no Docker engine.
The real compose-service acceptance remains a separate unverified environment gate.
"""
import argparse,ctypes as C,http.server,json,os,subprocess,threading,time,shutil
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);a=p.parse_args();sdk=SDK(a.sdk)
root=a.scratch.resolve();root.mkdir();observations=[]
def visible(data):
 result=[]
 for row in data['messages']:
  if row['role']!='tool':continue
  try:result.append(json.dumps(json.loads(row['content'])))
  except (ValueError,TypeError):result.append(row['content'])
 return '\n'.join(result)
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  server=self.server;payload=json.loads(self.rfile.read(int(self.headers['Content-Length'])));server.requests.append(payload)
  if server.phase==0:name,args=server.action,server.arguments
  elif server.action=='docker_compose_up' and server.phase==1:
   receipt=json.loads(payload['messages'][-1]['content']);server.job=receipt['job_id'];time.sleep(.25);name,args='job_output',dict(job_id=server.job,max_bytes=4096)
  elif server.action=='docker_compose_up' and server.phase==2:name,args='job_status',dict(job_id=server.job)
  else:name,args=None,None
  server.phase+=1
  if name:message=dict(role='assistant',content=None,tool_calls=[dict(id=f'docker-{server.phase}',type='function',function=dict(name=name,arguments=json.dumps(args)))]);finish='tool_calls'
  else:message=dict(role='assistant',content='Observed broker receipt.');finish='stop'
  raw=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 threading.Thread(target=peer.serve_forever,daemon=True).start()
 try:
  def run(case,action,args,mode='request',manual='deny'):
   owned=root/case;state=owned/'state';work=owned/'work';state.mkdir(parents=True,mode=0o700);work.mkdir();(work/'compose.yml').write_text('services:\n  web:\n    image: nginx:alpine\n')
   db=sdk.lib.dc_open(os.fsencode(state));assert db;assert sdk.lib.dc_add_chat(db,b'owned',b'Docker broker fixture',os.fsencode(work));sdk.get(db,'permissions.set',chat='owned',mode=mode);sdk.lib.dc_close(db)
   peer.phase,peer.action,peer.arguments,peer.requests=0,action,args,[]
   (owned/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-docker',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=8,max_calls=8,max_output_bytes=65536,tool_timeout_ms=3000)))
   (owned/'input.txt').write_text('Inspect the isolated fixture Docker project.')
   r=subprocess.run([str(a.host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),manual],capture_output=True,text=True);assert r.returncode==0,(r.returncode,r.stderr)
   data=json.loads(r.stdout);observations.append(dict(case=case,exit_code=r.returncode,stderr=r.stderr,data=data));a.report.write_text(json.dumps(observations,indent=2)+'\n');return data
  data=run('missing-docker','docker_version',{});assert not data['prompts'],data
  text=visible(data);assert '/usr/local/bin/docker' in text and 'Install Docker Desktop' in text,text
  data=run('unknown-arguments','docker_version',dict(command='run --privileged'));text=visible(data);assert 'arbitrary flags' in text and not data['prompts'],data
  data=run('async-up-missing-docker','docker_compose_up',dict(compose_file='compose.yml'),'full-access');assert not data['prompts'],data
  tools=[x for x in data['messages'] if x['role']=='tool'];assert len(tools)==3,data;assert 'job_id' in tools[0]['content'];assert '/usr/local/bin/docker' in json.loads(tools[1]['content'])['output'],data
  # Test truly absent nested broker using only this task-owned signed C host.
  app=a.host.resolve().parents[2];broker=app/'Contents/Helpers/dunlin-docker-broker';saved=root/'broker.saved';shutil.move(broker,saved)
  try:
   subprocess.run(['/usr/bin/codesign','--force','--sign','-',str(app)],check=True,capture_output=True)
   data=run('missing-broker','docker_version',{});text=visible(data);assert 'Contents/Helpers/dunlin-docker-broker' in text and 'Reinstall' in text and 'fallback is disabled' in text,text
  finally:shutil.move(saved,broker);subprocess.run(['/usr/bin/codesign','--force','--sign','-',str(app)],check=True,capture_output=True)
  print('PASS actual signed native broker missing-engine guidance, unknown argument refusal, existing job/output/status plumbing and absent-broker no fallback; real Docker service NOT tested')
 finally:peer.shutdown()
