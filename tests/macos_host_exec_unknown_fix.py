#!/usr/bin/env python3
"""U1/U2 real owned Docker effects through the production signed C tool chain.
A finite loopback provider proposes only this fixture's literal actions.
"""
import argparse,hashlib,http.server,json,os,subprocess,threading,time
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser(description=__doc__)
for key in ['sdk','host','workspace','scratch','report']:p.add_argument(key,type=Path)
p.add_argument('--capture-shim',type=Path);p.add_argument('--baseline',action='store_true');p.add_argument('--busy-shim',type=Path);a=p.parse_args();root=a.scratch.resolve();root.mkdir();work=a.workspace.resolve();sdk=SDK(a.sdk);rows=[];errors=[]
def save():a.report.write_text(json.dumps(dict(rows=rows,errors=errors,baseline=a.baseline),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server
  try:
   assert not q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2')
   tools=[x for x in q['messages'] if x['role']=='tool'];name,args=None,None
   if not tools:name,args='capabilities',dict(query='docker.version')
   elif len(tools)==1:
    assert json.loads(tools[-1]['content'])['state']=='ok'
    name,args='host_exec',dict(program='/usr/local/bin/docker',argv=peer.argv)
   else:
    last=json.loads(tools[-1]['content']);prior=q['messages'][-2]['tool_calls'][0]['function']['name']
    if prior=='host_exec':
     peer.job=last['job_id']
     # Keep the main saver idle while the worker's intentional SQLite lock
     # exercises only settlement; do not fault unrelated assistant checkpoints.
     if peer.busy=='once':time.sleep(4)
     name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_status':
     peer.status=last
     if last['state'] in ['completed','failed','unknown','cancelled']:name,args='job_output',dict(job_id=peer.job,max_bytes=4096)
     elif peer.cancel and not peer.cancelled and last.get('next_offset',0)>0:peer.cancelled=True;time.sleep(.2);name,args='job_cancel',dict(job_id=peer.job)
     else:time.sleep(.1);name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_cancel':name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_output' and last.get('output'):name,args='job_output',dict(job_id=peer.job,cursor=last['next_cursor'],max_bytes=4096)
   msg=dict(role='assistant',content=None,tool_calls=[dict(id='owned-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]) if name else dict(role='assistant',content='Owned deployment observation complete')
   raw=wire(dict(choices=[dict(index=0,message=msg,finish_reason='tool_calls' if name else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except Exception as e:errors.append(repr(e));save();self.send_error(500,str(e))
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 def run(case,argv,*,timeout=15000,mode='full-access',cancel=False,expect_unknown=False,large=False,expected_code=0,busy=None):
  owned=root/case;state=owned/'state';state.mkdir(parents=True,mode=0o700)
  s=sdk.lib.dc_open(os.fsencode(state));assert s;assert sdk.lib.dc_add_chat(s,b'owned',b'Owned U1 U2 deployment',os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode);sdk.lib.dc_close(s)
  peer.argv,peer.status,peer.job,peer.cancel,peer.cancelled=argv,None,None,cancel,False;peer.busy=busy
  config=dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-unknown-fix',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=128,max_calls=128,max_output_bytes=524288,tool_timeout_ms=timeout)
  (owned/'config.json').write_bytes(wire(config));(owned/'input.txt').write_text('Execute only this predeclared owned Docker fixture action.')
  env=dict(os.environ,DYLD_LIBRARY_PATH=str(a.sdk.resolve().parent),HOME=str(work.parent/'home'))
  inserts=[]
  if a.capture_shim:inserts.append(str(a.capture_shim.resolve()));env['DUNLIN_TEST_CAPTURE']=str(owned/'broker-output.bin')
  if busy:assert a.busy_shim;inserts.append(str(a.busy_shim.resolve()));env['DUNLIN_TEST_AUDIT_BUSY']=busy
  if inserts:env['DYLD_INSERT_LIBRARIES']=':'.join(inserts)
  fixture_inputs=[];snapshots=a.report.parent/'inputs';snapshots.mkdir(exist_ok=True)
  for f in sorted(work.iterdir()):
   if f.is_file() and not f.is_symlink():
    b=f.read_bytes();h=hashlib.sha256(b).hexdigest();snapshot=snapshots/(h[:16]+'-'+f.name)
    if not snapshot.exists():snapshot.write_bytes(b)
    fixture_inputs.append(dict(path=str(f),sha256=h,snapshot=str(snapshot)))
  cmd=[str(a.host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),'allow'];started=time.monotonic();result=subprocess.run(cmd,env=env,capture_output=True,text=True,timeout=60)
  row=dict(case=case,argv=argv,mode=mode,fixture_inputs=fixture_inputs,command=cmd,exit_code=result.returncode,stderr=result.stderr,environment={k:env[k] for k in ['HOME','DYLD_LIBRARY_PATH']},elapsed_seconds=time.monotonic()-started,job_status=peer.status);rows.append(row);save();assert result.returncode==0,row
  data=json.loads(result.stdout);row['data']=data;save();assert data['result']['status']=='completed',row
  readonly=not a.baseline and argv in [
   ['network','ls'],['network','ls','--format','{{.Name}}'],
   ['compose','-f','compose.yml','ps','--format','json'],
   ['compose','-f','compose.yml','logs','--no-color'],
  ]
  assert len(data['prompts'])==int(mode!='full-access' and not readonly)+int(cancel),row
  receipts=[json.loads(x['content']) for x in data['messages'] if x['role']=='tool'];output=''.join(x.get('output','') for x in receipts if x.get('encoding')=='utf8')
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   row['audit']=db.execute('SELECT program,argv,executed_argv,risk,via,state,exit_code,output_sha256,output_limited,project FROM host_exec_audit').fetchall()
  if readonly:assert row['audit'][0][3:5]==('readonly','host_policy'),row
  row['output_bytes_returned']=len(output.encode());row['output_loss_observed']=any(x.get('lossy') for x in receipts);save();assert not errors,errors
  if a.capture_shim:
   raw=(owned/'broker-output.bin').read_bytes();snapshot=a.report.parent/(a.report.stem+'-'+case+'-broker.bin');snapshot.write_bytes(raw)
   row['raw_broker_output']=dict(path=str(snapshot),bytes=len(raw),sha256=hashlib.sha256(raw).hexdigest());save()
   if not a.baseline:
    assert peer.status['next_offset']==len(raw),row
    if not expect_unknown:assert row['audit'][0][7]==hashlib.sha256(raw[:65536]).hexdigest(),row
  expected_state='unknown' if expect_unknown or cancel else 'completed';assert peer.status['state']==expected_state,row
  if expected_state=='completed':assert peer.status['exit_code']==expected_code and row['audit'][0][6]==expected_code,row
  if large:
   assert row['audit'][0][8]==1,row
   if not a.baseline:assert peer.status['next_offset']>65536 and 'DUNLIN_LARGE_END' in output,row
  assert 'Tool effect outcome is unknown; checkpoint retained for recovery' not in result.stdout,row
  return row,output
 try:
  try:
   row,out=run('up-default',['compose','-f','compose.yml','up'],timeout=2500 if a.baseline else 10000,expect_unknown=a.baseline)
   if not a.baseline:
    assert json.loads(row['audit'][0][2]).count('--detach')==1,row
   row,out=run('ps-running',['compose','-f','compose.yml','ps','--format','json']);assert 'running' in out.lower() and 'owned' in out,row
   row,out=run('logs',['compose','-f','compose.yml','logs','--no-color']);assert 'DUNLIN_UNKNOWN_FIX_OWNED' in out,row
   if not a.baseline:
    row,out=run('up-explicit',['compose','-f','compose.yml','up','-d']);actual=json.loads(row['audit'][0][2]);assert actual.count('-d')==1 and '--detach' not in actual,row
   run('large-run',['compose','-f','large.json','run','--rm','owned'],expect_unknown=a.baseline,large=True)
   if not a.baseline:
    run('large-nonzero',['compose','-f','nonzero.json','run','--rm','owned'],large=True,expected_code=7)
    run('large-unicode',['compose','-f','unicode.json','run','--rm','owned'],large=True)
    (work/'Dockerfile').write_text("FROM ubuntu:24.04\nRUN echo "+root.name+" >/dev/null; head -c 100000 /dev/zero | tr '\\000' X; echo DUNLIN_LARGE_END\nLABEL dunlin.validation.owner=host-exec-unknown-fix-20261208\n")
    run('build-deploy',['compose','--progress','plain','-f','build.json','up','--build'],large=True,timeout=30000)
    for mode in ['request','agent','full-access']:run(mode+'-network',['network','ls','--format','{{.Name}}'],mode=mode)
    run('follow-cancel',['compose','-f','compose.yml','logs','--follow','--no-color'],cancel=True)
    if a.busy_shim:
     row,out=run('busy-once',['network','ls'],busy='once');assert 'actual_busy=5' in row['stderr'] and 'attempt=2 result=101' in row['stderr'],row
     row,out=run('busy-twice',['network','ls'],busy='twice',expect_unknown=True);assert row['stderr'].count('injected_busy=5')==2 and 'attempt=3' not in row['stderr'],row
  finally:run('down',['compose','-f','compose.yml','down','--remove-orphans'])
  row,out=run('ps-empty',['compose','-f','compose.yml','ps','--format','json']);assert not out.strip(),row
  print('PASS baseline defect reproduced' if a.baseline else 'PASS default detached up, large real build deployment/UTF8/nonzero completion, all-mode approvals, cancel, bounded settlement retry and clean down')
 finally:peer.shutdown();save()
