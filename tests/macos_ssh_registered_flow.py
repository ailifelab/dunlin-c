"""Real signed broker -> real local Docker sshd; finite explicit proposals only.
No live model, LAN acceptance, user SSH configuration or credential contents.
"""
from pathlib import Path
import sys,os,json,subprocess,http.server,threading,time,hashlib,shutil,plistlib
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
sdk=SDK(Path(sys.argv[1]));host=Path(sys.argv[2]).resolve();root=Path(sys.argv[3]).resolve();report=Path(sys.argv[4]);key=Path(sys.argv[5]).resolve();known=Path(sys.argv[6]).resolve();port=int(sys.argv[7]);root.mkdir()
rows=[];errors=[]
def save():report.write_text(json.dumps(dict(rows=rows,errors=errors,limits='Actual local Docker SSH service and exact normal signed SSH broker in minimal sealed C host. Finite deterministic tool proposals and explicit fixture callbacks; not native manual approval or real LAN/provider acceptance.'),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server
   assert not q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2'),'SSH must use manual per-call review in agent mode'
   assert 'ssh_exec' in [x['function']['name'] for x in q.get('tools',[])],q.keys()
   assert str(key) not in json.dumps(q) and str(known) not in json.dumps(q),'registration paths must not be exported to model requests'
   tools=[x for x in q['messages'] if x['role']=='tool'];name=args=None
   if not tools:name,args='ssh_exec',peer.arguments
   else:
    try:last=json.loads(tools[-1]['content'])
    except ValueError:last={}
    prior=q['messages'][-2].get('tool_calls',[{}])[0].get('function',{}).get('name')
    if prior=='ssh_exec' and last.get('state')=='submitted':
     peer.job=last['job_id']
     if peer.duplicate:
      for _ in range(100):
       with sqlite3.connect(str(peer.database)) as db: claimed=db.execute('SELECT COUNT(*) FROM ssh_broker_claims WHERE id=?',(peer.job,)).fetchone()[0]
       if claimed:break
       time.sleep(.01)
      assert claimed,'original signed broker never claimed admission'
      p=subprocess.run([str(host.parents[1]/'Helpers/dunlin-ssh-broker'),str(peer.database),peer.job,str(peer.work)],input=wire(dict(command=peer.arguments['command'],timeout_ms=5000)),capture_output=True,timeout=5)
      peer.duplicate_exit=p.returncode;assert p.returncode==126,(p.returncode,p.stdout,p.stderr)
     name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_status':
     peer.status=last
     if last.get('state') in ['completed','failed','unknown','cancelled']:name,args='job_output',dict(job_id=peer.job,max_bytes=4096)
     elif peer.cancel and not peer.did_cancel:peer.did_cancel=True;time.sleep(.15);name,args='job_cancel',dict(job_id=peer.job)
     else:time.sleep(.05);name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_cancel':name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_output' and peer.remaining:
     name,args='ssh_exec',dict(peer.arguments,command=peer.remaining.pop(0))
   message=dict(role='assistant',tool_calls=[dict(id='ssh-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]) if name else dict(role='assistant',content='Recorded actual SSH fixture observation')
   raw=wire(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if name else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except Exception as e:errors.append(repr(e));save();self.send_error(500)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 def run(case,mode='request',command='hostname',allow=True,cancel=False,arguments=None,missing_known=False,fault=None,remaining=None,duplicate=False,mutate=False,signature_fault=None,unbound=False):
  owned=root/case;state=owned/'state';work=owned/'work';state.mkdir(parents=True,mode=0o700);work.mkdir()
  s=sdk.lib.dc_open(os.fsencode(state));assert s
  assert sdk.lib.dc_add_chat(s,b'owned',b'Explicit SSH fixture',b'' if unbound else os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode)
  fields=dict(name='docker-sshd',host='127.0.0.1',port=port,user='root',identity=str(key),known_hosts=str(known) if not missing_known else str(known)+'.absent')
  sdk.get(s,'remote_hosts.save',host=fields,expectedRevision=0);sdk.lib.dc_close(s)
  if fault:
   with sqlite3.connect(str(state/'conversations.sqlite')) as db:
    if fault=='admission':db.execute("CREATE TRIGGER owned_admission_failure BEFORE INSERT ON ssh_broker_audit BEGIN SELECT RAISE(ABORT,'owned failure');END")
    elif fault=='settlement':db.execute("CREATE TRIGGER owned_settlement_failure BEFORE UPDATE ON ssh_broker_audit BEGIN SELECT RAISE(ABORT,'owned failure');END")
  peer.duplicate=duplicate;peer.duplicate_exit=None;peer.database=state/'conversations.sqlite';peer.work=work
  peer.arguments=arguments or dict(target='docker-sshd',command=command,timeout_ms=300 if case=='deadline' else 5000)
  peer.job=peer.status=None;peer.cancel=cancel;peer.did_cancel=False;peer.remaining=list(remaining or [])
  (owned/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='explicit-ssh-fixture',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=128,max_calls=128,max_output_bytes=524288,tool_timeout_ms=10000)))
  (owned/'input.txt').write_text('Run only the predeclared SSH fixture action and inspect its actual job. No additional commands.')
  cmd=[str(host),str(state),str(owned/'config.json'),str(owned/'input.txt'),'mutate' if mutate else 'allow' if allow else 'deny']
  app=host.parents[2];helper=host.parents[1]/'Helpers/dunlin-ssh-broker';backup=owned/'original-broker';fault_identity=None
  if signature_fault:
   shutil.copyfile(helper,backup)
   if signature_fault=='missing':helper.unlink()
   else:
    signing=['codesign','--force','--sign','-','--identifier','org.dunlin.fixture.wrong' if signature_fault=='identifier' else 'org.dunlin.desktop.ssh-broker']
    if signature_fault=='entitlements':
     ent=owned/'unexpected.plist';ent.write_bytes(plistlib.dumps({'org.dunlin.fixture.unexpected':True}));signing+=['--entitlements',str(ent)]
    subprocess.run(signing+[str(helper)],check=True,capture_output=True)
   subprocess.run(['codesign','--force','--sign','-','--identifier','org.dunlin.desktop.acceptance',str(app)],check=True,capture_output=True)
   verified=subprocess.run(['codesign','--verify','--deep','--strict',str(app)],capture_output=True);assert verified.returncode==0,verified.stderr
   fault_identity=dict(kind=signature_fault,outer_signature_valid=True)
   if helper.exists():
    recorded=owned/'fault-input-broker';shutil.copyfile(helper,recorded);recorded.chmod(0o755);fault_identity['path']=str(recorded);fault_identity['sha256']=hashlib.sha256(recorded.read_bytes()).hexdigest()
  try:p=subprocess.run(cmd,capture_output=True,text=True,timeout=35)
  finally:
   if signature_fault:
    shutil.copyfile(backup,helper);helper.chmod(0o755)
    subprocess.run(['codesign','--force','--sign','-','--identifier','org.dunlin.desktop.acceptance',str(app)],check=True,capture_output=True)
  row=dict(case=case,mode=mode,command=cmd,exit_code=p.returncode,stderr=p.stderr,job_status=peer.status,duplicate_exit=peer.duplicate_exit,fault_identity=fault_identity);rows.append(row);save();assert p.returncode==0,row
  row['data']=json.loads(p.stdout)
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   db.row_factory=sqlite3.Row
   row['ssh_audit']=[dict(x) for x in db.execute('SELECT * FROM ssh_broker_audit')]
   row['ssh_events']=[dict(x) for x in db.execute('SELECT * FROM ssh_broker_audit_events')]
  save();return row
 try:
  for mode in ['request','agent','full-access']:
   row=run(mode+'-hostname',mode=mode);assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0,row
   assert row['data']['prompts'].count('ssh_exec')==(0 if mode=='full-access' else 1),row
   audit=row['ssh_audit'];assert len(audit)==1 and audit[0]['state']=='returned' and audit[0]['ssh_spawned']==1 and audit[0]['exit_code']==0 and len(audit[0]['output_sha256'])==64,row
   receipts=[json.loads(x['content']) for x in row['data']['messages'] if x['role']=='tool'];output=next(x['output'] for x in receipts if 'output' in x)
   assert output.strip() and audit[0]['output_sha256']==hashlib.sha256(output.encode()).hexdigest(),row
   assert audit[0]['identity']==str(key) and audit[0]['known_hosts']==str(known) and audit[0]['host']=='127.0.0.1' and audit[0]['port']==port and audit[0]['user']=='root',row
   assert [x['event'] for x in row['ssh_events']]==['admitted','returned'],row
  for mode in ['request','agent','full-access']:
   row=run(mode+'-unbound',mode=mode,unbound=True)
   assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0,row
   assert row['data']['prompts'].count('ssh_exec')==(0 if mode=='full-access' else 1),row
  for mode in ['request','agent','full-access']:
   row=run(mode+'-two-calls',mode=mode,remaining=['printf SECOND_SSH_CALL']);assert row['job_status']['state']=='completed',row
   assert row['data']['prompts'].count('ssh_exec')==(0 if mode=='full-access' else 2),row
   assert len(row['ssh_audit'])==2 and len({x['grant_id'] for x in row['ssh_audit']})==2 and all(x['state']=='returned' for x in row['ssh_audit']),row
  row=run('duplicate-admission',command='printf DUNLIN_SSH_ONCE; sleep 1',duplicate=True)
  assert row['duplicate_exit']==126 and row['job_status']['state']=='completed' and len(row['ssh_audit'])==1 and row['ssh_audit'][0]['state']=='returned',row
  outputs=[json.loads(x['content']).get('output','') for x in row['data']['messages'] if x['role']=='tool'];assert sum(x.count('DUNLIN_SSH_ONCE') for x in outputs)==1,row
  row=run('target-changed-during-review',mutate=True);assert not row['ssh_audit'] and row['job_status'] is None and 'changed since turn start' in json.dumps(row),row
  for problem in ['missing','identifier','entitlements']:
   row=run('helper-'+problem,signature_fault=problem)
   assert not row['ssh_audit'] and row['job_status'] is None and 'Signed dunlin-ssh-broker unavailable' in json.dumps(row),row
  row=run('manual-deny',allow=False);assert not row['ssh_audit'] and row['job_status'] is None,row
  row=run('unregistered',arguments=dict(target='not-registered',command='hostname',timeout_ms=5000));assert not row['ssh_audit'] and not row['data']['prompts'] and '远程主机' in json.dumps(row,ensure_ascii=False),row
  row=run('free-host-rejected',arguments=dict(target='docker-sshd',command='hostname',timeout_ms=5000,host='example.test'));assert not row['ssh_audit'] and not row['data']['prompts'],row
  row=run('missing-known',missing_known=True);assert not row['ssh_audit'] and 'known_hosts path is missing' in json.dumps(row),row
  row=run('remote-nonzero',command='exit 7');assert row['job_status']['exit_code']==7 and row['ssh_audit'][0]['state']=='returned',row
  row=run('remote-shell',command='printf DUNLIN_SSH_SIGNED_BROKER; hostname');assert 'DUNLIN_SSH_SIGNED_BROKER' in json.dumps(row) and row['job_status']['state']=='completed',row
  for case,cancel in [('cancel',True),('deadline',False)]:
   row=run(case,command='sleep 30',cancel=cancel);assert row['job_status']['state']=='unknown' and row['ssh_audit'][0]['state']=='unknown',row
  row=run('admission-failure',fault='admission');assert not row['ssh_audit'] and row['job_status'] is None,row
  row=run('settlement-failure',fault='settlement');assert row['job_status']['state']=='unknown' and row['ssh_audit'][0]['state']=='admitted',row
  assert not errors,errors
 finally:peer.shutdown();save()
print('PASS actual Docker sshd + signed production broker/registry/three modes/audit/negative and unknown seams; LAN endpoint not endorsed')
