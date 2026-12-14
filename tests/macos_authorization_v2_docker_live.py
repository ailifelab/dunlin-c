"""Actual signed broker -> fixed Docker CLI -> owned compose service.
Finite local model proposes only narrow actions against this fixture; does not use
or approve live model commands, user containers, external mounts or network ports.
"""
import argparse,hashlib,http.server,json,os,subprocess,threading,time
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('workspace',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);a=p.parse_args();root=a.scratch.resolve();root.mkdir();work=a.workspace.resolve();sdk=SDK(a.sdk);rows=[]
def save():a.report.write_text(json.dumps(rows,indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server;name,args=None,None
  tools=[x for x in q['messages'] if x['role']=='tool']
  if not tools:name,args=peer.action,peer.arguments
  elif peer.action in ['docker_compose_up','docker_compose_logs']:
   last=json.loads(tools[-1]['content'])
   if 'job_id' in last and 'state' in last and last['state']=='submitted':peer.job=last['job_id'];name,args='job_status',dict(job_id=peer.job)
   elif q['messages'][-2].get('tool_calls',[{}])[0].get('function',{}).get('name')=='job_status':
    peer.job_status=last
    if last.get('state') in ['completed','failed','unknown','cancelled']:name,args='job_output',dict(job_id=peer.job,max_bytes=128)
    else:time.sleep(.1);name,args='job_status',dict(job_id=peer.job)
   elif 'output' in last and last['output']:name,args='job_output',dict(job_id=peer.job,cursor=last['next_cursor'],max_bytes=128)
  if name:message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]);finish='tool_calls'
  else:message=dict(role='assistant',content='Owned Docker observation recorded');finish='stop'
  raw=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 def run(case,action,args,mode):
  owned=root/case;state=owned/'state';state.mkdir(parents=True,mode=0o700)
  s=sdk.lib.dc_open(os.fsencode(state));assert s;assert sdk.lib.dc_add_chat(s,b'owned',b'Owned real Docker',os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode);sdk.lib.dc_close(s)
  peer.action,peer.arguments,peer.job_status=action,args,None
  (owned/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-real-docker',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=64,max_calls=64,max_output_bytes=262144,tool_timeout_ms=15000)))
  (owned/'input.txt').write_text('Run only this predeclared owned Docker fixture action.')
  r=subprocess.run([str(a.host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),'allow'],capture_output=True,text=True,timeout=30);assert r.returncode==0,(r.returncode,r.stderr)
  data=json.loads(r.stdout);row=dict(case=case,mode=mode,action=action,exit_code=r.returncode,data=data,job_status=peer.job_status);rows.append(row);save()
  assert data['result']['status']=='completed',row
  expected=int(action in ['docker_compose_up','docker_compose_down'] and mode!='full-access');assert len(data['prompts'])==expected,row
  receipts=[json.loads(x['content']) for x in data['messages'] if x['role']=='tool']
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   row['audit']=db.execute('SELECT project,action,via,state,exit_code,output_sha256 FROM docker_broker_audit').fetchall()
  save();return row,receipts
 try:
  for mode in ['request','agent','full-access']:
   try:
    row,receipts=run(mode+'-up','docker_compose_up',dict(compose_file='compose.yml'),mode);assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0,row
    row,receipts=run(mode+'-ps','docker_compose_ps',dict(compose_file='compose.yml'),mode);assert receipts[0]['exit_code']==0 and 'owned' in receipts[0]['output'] and 'running' in receipts[0]['output'].lower(),row
    row,receipts=run(mode+'-logs','docker_compose_logs',dict(compose_file='compose.yml'),mode);assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0 and 'DUNLIN_AUTH_V2_OWNED_SERVICE' in ''.join(x.get('output','') for x in receipts),row
   finally:
    down,receipts=run(mode+'-down','docker_compose_down',dict(compose_file='compose.yml'),mode);assert receipts[0]['exit_code']==0,down
   row,receipts=run(mode+'-ps-empty','docker_compose_ps',dict(compose_file='compose.yml'),mode);assert receipts[0]['exit_code']==0 and not receipts[0]['output'].strip(),row
  assert all(x[3]=='returned' and x[4]==0 and len(x[5])==64 for r in rows for x in r['audit']),rows
  print('PASS real signed broker compose up/ps/logs/down/empty in all three modes, actual jobs and digest audit; native UI turn-class reuse separate')
 finally:peer.shutdown()
