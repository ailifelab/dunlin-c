#!/usr/bin/env python3
"""Signed production C chain -> generic host_exec -> owned Docker effects.
Finite local model only; literal owned fixtures, no user containers or secrets.
"""
import argparse,hashlib,http.server,json,os,subprocess,threading,time
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser(description=__doc__)
for key in ['sdk','host','workspace','scratch','report']:p.add_argument(key,type=Path)
p.add_argument('--readonly-only',action='store_true',help='Run fresh-store queries and denied mutations only')
a=p.parse_args();root=a.scratch.resolve();root.mkdir();work=a.workspace.resolve();sdk=SDK(a.sdk);rows=[];errors=[]
def save():a.report.write_text(json.dumps(dict(rows=rows,errors=errors),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server
  try:
   assert not q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2'),'host-effect must never reach model review'
   assert 'host_exec' in [x['function']['name'] for x in q['tools']]
   tools=[x for x in q['messages'] if x['role']=='tool'];name,args=None,None
   if not tools:name,args='capabilities',dict(query='docker.version')
   elif len(tools)==1:
    assert json.loads(tools[-1]['content'])['state']=='ok'
    if peer.missing:
     peer.broker.rename(peer.backup)
    name,args='host_exec',dict(program='/usr/local/bin/docker',argv=peer.argv)
   else:
    last=json.loads(tools[-1]['content']);prior=q['messages'][-2]['tool_calls'][0]['function']['name']
    if prior=='host_exec' and last.get('state')=='submitted':peer.job=last['job_id'];name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_status':
     peer.status=last
     if last['state'] in ['completed','failed','unknown','cancelled']:name,args='job_output',dict(job_id=peer.job,max_bytes=peer.page_bytes)
     elif peer.cancel and not peer.cancelled:peer.cancelled=True;time.sleep(.25);name,args='job_cancel',dict(job_id=peer.job)
     else:time.sleep(.1);name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_cancel':name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_output' and last.get('output'):name,args='job_output',dict(job_id=peer.job,cursor=last['next_cursor'],max_bytes=peer.page_bytes)
   msg=dict(role='assistant',content=None,tool_calls=[dict(id='owned-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]) if name else dict(role='assistant',content='Owned host_exec observation complete')
   raw=wire(dict(choices=[dict(index=0,message=msg,finish_reason='tool_calls' if name else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except Exception as e:errors.append(repr(e));save();self.send_error(500,str(e))
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 def run(case,argv,mode='full-access',cancel=False,expected=0,allow=True,audit_fault=False,settlement_fault=False,missing=False,limited=False,configured=False):
  owned=root/case;state=owned/'state';state.mkdir(parents=True,mode=0o700)
  s=sdk.lib.dc_open(os.fsencode(state));assert s;assert sdk.lib.dc_add_chat(s,b'owned',b'Owned generic host execution',os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode);sdk.lib.dc_close(s)
  if settlement_fault:
   with sqlite3.connect(str(state/'conversations.sqlite')) as db:
    db.executescript("CREATE TABLE host_exec_audit(id TEXT PRIMARY KEY,project TEXT NOT NULL,workspace TEXT NOT NULL,program TEXT NOT NULL,resolution TEXT NOT NULL,argv TEXT NOT NULL,executed_argv TEXT NOT NULL,risk TEXT NOT NULL,via TEXT NOT NULL,grant_id INTEGER NOT NULL,state TEXT NOT NULL,exit_code INTEGER,output_sha256 TEXT,output_limited INTEGER,at INTEGER NOT NULL DEFAULT(unixepoch()));CREATE TRIGGER owned_settlement BEFORE UPDATE ON host_exec_audit BEGIN SELECT RAISE(ABORT,'owned settlement failure');END;")
  if audit_fault:
   with sqlite3.connect(str(state/'conversations.sqlite')) as db:
    # Admission must precede dispatch; deliberately make the new audit unwritable.
    db.execute('CREATE TABLE host_exec_audit(id TEXT PRIMARY KEY)')
  if configured:
   endpoint=json.loads(subprocess.check_output(['/usr/local/bin/docker','context','inspect','host-exec-owned','--format','{{json .Endpoints.docker}}'],text=True))['Host']
   settings=state/'settings.json';data=json.loads(settings.read_text()) if settings.exists() else {};data['hostExecDockerHost']=endpoint;settings.write_text(json.dumps(data))
  peer.page_bytes=4096 if limited else 128
  peer.missing=missing;peer.broker=a.host.resolve().parents[1]/'Helpers/dunlin-docker-broker';peer.backup=root/'broker-temporarily-missing'
  peer.argv,peer.status,peer.job,peer.cancel,peer.cancelled=argv,None,None,cancel,False
  config=dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-host-exec',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=128,max_calls=128,max_output_bytes=262144,tool_timeout_ms=15000)
  (owned/'config.json').write_bytes(wire(config));(owned/'input.txt').write_text('Execute only the predeclared owned host_exec fixture action.')
  cmd=[str(a.host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),'allow' if allow else 'deny'];
  try:r=subprocess.run(cmd,capture_output=True,text=True,timeout=50)
  finally:
   if missing and peer.backup.exists():peer.backup.rename(peer.broker)

  row=dict(case=case,argv=argv,mode=mode,command=cmd,exit_code=r.returncode,stderr=r.stderr,status=peer.status);rows.append(row);save();assert r.returncode==0,row
  data=json.loads(r.stdout);row['data']=data;save();assert data['result']['status']==('completed' if allow and not missing else 'tool_unavailable' if missing else 'denied'),row
  if missing:
   assert not peer.job and 'Reinstall' in str(data) and 'No shell or legacy-tool fallback' in str(data),row
   assert not any(x.get('tool') in ['shell','docker_ps','docker_compose_up'] for x in data['grantsReply']['data']),row
   return row,''
  if not allow:
   assert not peer.job and data['prompts']==['host_exec'] and data['grantsReply']['data'][0]['allowed'] is False,row
   return row,''
  readonly = argv in [
   ['network','ls'], ['network','ls','--format','{{.Name}}'],
   ['compose','-f','compose.yml','config'], ['compose','-f','compose.yml','ps','--format','json'],
   ['compose','-f','compose.yml','logs','--no-color']]
  assert len(data['prompts'])==int(mode=='request' and not readonly)+int(cancel),row
  receipts=[json.loads(x['content']) for x in data['messages'] if x['role']=='tool'];output=''.join(x.get('output','') for x in receipts if x.get('encoding')=='utf8')
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   has_risk_audit=db.execute("SELECT 1 FROM sqlite_master WHERE name='grant_risk_v2'").fetchone()
   row['riskAudit']=db.execute('SELECT risk,rule,via,decision,downgraded FROM grant_risk_v2').fetchall() if has_risk_audit else []
   if not audit_fault:row['hostAudit']=db.execute('SELECT program,resolution,argv,executed_argv,risk,via,state,exit_code,output_sha256,output_limited,project FROM host_exec_audit').fetchall() if peer.job else []
   row['jobs']=db.execute('SELECT name FROM sqlite_master WHERE type=\'table\' AND name LIKE \'%job%\'').fetchall()
  save();assert not errors,errors
  if not allow:assert not peer.job;return row,output
  assert peer.job and peer.status,row
  if settlement_fault:
   assert peer.status['state']=='unknown' and len(row['hostAudit'])==1 and row['hostAudit'][0][6]=='admitted',row
  elif limited:
   assert peer.status['state']=='completed' and peer.status['exit_code']==0 and peer.status['next_offset']>65536 and row['hostAudit'][0][7]==0 and row['hostAudit'][0][9]==1,row
  elif cancel:assert peer.status['state'] in ['unknown','cancelled'],row
  elif audit_fault:assert peer.status['state']=='failed',row
  else:
   assert peer.status['state']=='completed' and peer.status['exit_code']==expected,row
   risk,via=('readonly','host_policy') if readonly else ('host-effect','full_access' if mode=='full-access' else 'host_policy' if mode=='agent' else 'manual')
   assert tuple(row['hostAudit'][0][4:8])==(risk,via,'returned',expected),row
   if risk=='readonly':assert not row['riskAudit'] and all(x['tool']!='host_exec' for x in data['grantsReply']['data']),row
  return row,output
 try:
  for mode in ['request','agent','full-access']:
   row,out=run(mode+'-unlisted',['network','ls','--format','{{.Name}}'],mode);assert 'bridge' in out,row
  for mode in ['request','agent','full-access']:
   row,out=run(mode+'-readonly',['network','ls'],mode);assert out,row
  run('request-denied',['network','create','dunlin-denied-fixture'],'request',allow=False)
  run('agent-ordinary',['network','ls','--no-trunc'],'agent')
  if a.readonly_only:
   print('PASS fresh-store read-only Docker queries in all modes and denied mutations')
   raise SystemExit(0)
  run('explicit-host-setting',['network','ls'],configured=True)
  (work/'.env').write_text('COMPOSE_PROJECT_NAME=foreign-must-not-apply\nDOCKER_HOST=unix:///owned-denied.sock\n')
  (work/'overflow.json').write_text(json.dumps(dict(services=dict(owned=dict(image='ubuntu:24.04',command=['/bin/sh','-c',"head -c 80000 /dev/zero | tr '\\000' X"],read_only=True)))))
  try:
   run('compose-config',['compose','-f','compose.yml','config'])
   row,out=run('compose-up',['compose','-f','compose.yml','up','--detach','--no-build','--pull','never'])
   row,out=run('compose-ps',['compose','-f','compose.yml','ps','--format','json']);assert 'running' in out.lower() and 'owned' in out,row
   row,out=run('compose-logs',['compose','-f','compose.yml','logs','--no-color']);assert 'DUNLIN_HOST_EXEC_OWNED' in out,row
   row,out=run('compose-follow-cancel',['compose','-f','compose.yml','logs','--follow','--no-color'],cancel=True)
   run('output-limit',['compose','-f','overflow.json','run','--rm','owned'],limited=True)
  finally:run('compose-down',['compose','-f','compose.yml','down','--remove-orphans'])
  row,out=run('compose-ps-empty',['compose','-f','compose.yml','ps','--format','json']);assert not out.strip(),row
  run('broker-missing',['network','ls'],missing=True)
  row,out=run('settlement-unknown',['network','ls'],settlement_fault=True)
  recovery=subprocess.run([str(a.host.resolve()),'--recover',str(root/'settlement-unknown/state'),row['status']['job_id']],capture_output=True,text=True,timeout=10)
  row['recovery']=dict(exit_code=recovery.returncode,stdout=recovery.stdout,stderr=recovery.stderr);save();assert recovery.returncode==0,row
  run('audit-no-dispatch',['network','ls'],audit_fault=True)
  print('PASS generic unlisted command in all modes, manual deny, Compose config/up/ps/logs/down/empty, paging/cancel, audit failure before dispatch')
 finally:peer.shutdown();save()
