#!/usr/bin/env python3
"""Check retained observations from an actual manually operated native SSH run.

Does not drive UI, grant approval, simulate SSH or establish LAN/model coverage.
Caller supplies the task fixture metadata and an existing isolated database.
"""
import argparse,hashlib,json,sqlite3
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('fixture',type=Path);p.add_argument('output',type=Path);a=p.parse_args();f=json.loads(a.fixture.read_text());dbpath=Path(f['database']);task=Path(f['task']);assert (task/'OWNER').is_file() and task in dbpath.parents
for name,digest in f['input_sha256'].items():assert hashlib.sha256(Path(name).read_bytes()).hexdigest()==digest,name
db=sqlite3.connect('file:'+str(dbpath)+'?mode=ro',uri=True);db.row_factory=sqlite3.Row
rows=lambda name:[dict(x) for x in db.execute('SELECT * FROM '+name)]
audit=rows('ssh_broker_audit');grants={x['id']:x for x in rows('grant_records')};decisions={x['grant_id']:x for x in rows('grant_decision_audit')};risks={x['grant_id']:x for x in rows('grant_risk_v2')};jobs={x['id']:x for x in rows('process_jobs')};spools={x['id']:x for x in rows('process_job_spools')};events=rows('ssh_broker_audit_events');tools=rows('tool_records');checks=[]
for mode in ['request','agent','full-access']:
 chat='native-'+mode;actual=[x for x in audit if x['chat']==chat];returned=[x for x in actual if x['state']=='returned'];unknown=[x for x in actual if x['state']=='unknown'];assert len(returned)>=(4 if mode=='request' else 2) and len(unknown)==1
 successful_runs={x['run'] for x in tools if x['chat']==chat and x['name']=='ssh_exec' and x['stage']=='committed' and x['result'] and json.loads(x['result']).get('job_id') in {v['id'] for v in returned}}
 assert successful_runs
 for run in successful_runs:
  calls=[x for x in tools if x['run']==run and x['name']=='ssh_exec' and x['stage']=='committed'];assert len(calls)==2 and len({x['grant_id'] for x in calls})==2
 for x in actual:
  grant=grants[x['grant_id']];decision=decisions.get(x['grant_id']);assert grant['allowed']==1 and grant['tool']=='ssh_exec'
  # Native manual decisions alone enter grant_decision_audit. Full-access
  # automatic grants retain the existing host_envelope/mode-policy audit.
  if mode=='full-access':assert decision is None and grant['wait_ms']==0 and risks[x['grant_id']]['via']=='host_envelope' and risks[x['grant_id']]['decision']=='mode-policy'
  else:assert decision and decision['via']=='manual' and decision['approved_by']=='local · 本机身份'
  assert x['host']=='127.0.0.1' and x['port']==f['port'] and x['user']=='root' and x['target']=='docker-native'
  assert x['identity']==str(task/'private/identity') and x['known_hosts']==str(task/'private/known_hosts')
  assert x['command_summary'].startswith('sha256:') and len(x['command_sha256'])==64
  raw=(dbpath.parent/'Job Output'/spools[x['id']]['name']).read_bytes();assert hashlib.sha256(raw).hexdigest()==x['output_sha256'];assert not spools[x['id']]['broken']
  assert {v['event'] for v in events if v['id']==x['id']}=={'admitted',x['state']}
  if x['state']=='returned':assert x['ssh_spawned']==1 and x['exit_code']==0 and raw.endswith((f['container_hostname']+'\n').encode())
  else:assert jobs[x['id']]['state']==5 and raw==b'NATIVE_LONG_STARTED\n'
  receipts=[json.loads(v['result']) for v in tools if v['name']=='job_output' and v['result'] and v['chat']==chat and json.loads(v['result']).get('job_id')==x['id']];assert any(v.get('output','').encode()==raw for v in receipts)
 cancelled=[v for v in tools if v['chat']==chat and v['name']=='job_cancel'];assert len(cancelled)==1 and decisions[cancelled[0]['grant_id']]['via']=='manual'
 checks.append(dict(mode=mode,completed_jobs=len(returned),cancelled_unknown_jobs=1,approval_via='host_policy' if mode=='full-access' else 'manual',distinct_per_call_grants=True,raw_sha_matches=True,cancel_grant_via='manual'))
# Denial has no admission or process job, and no grant is reused by SSH.
denied=[x for x in grants.values() if x['tool']=='ssh_exec' and x['allowed']==0];assert len(denied)>=2
assert all(x['id'] not in {v['grant_id'] for v in audit} for x in denied)
assert len({x['grant_id'] for x in audit})==len(audit)
for mode in ['request','agent','full-access']:
 for suffix in ['success','cancel-result']:
  text=(a.fixture.parent/(mode+'-'+suffix+'.ax.txt')).read_text();assert 'SSH native observation '+mode in text and ('unknown' if suffix=='cancel-result' else 'completed') in text
snapshot={n:rows(n) for n in ['ssh_broker_audit','ssh_broker_audit_events','process_jobs','grant_records','grant_decision_audit','grant_risk_v2','tool_records','process_job_spools']}
# process_jobs.output is empty in the spooled backend; don't serialize arbitrary blobs.
for j in snapshot['process_jobs']:
 if isinstance(j['output'],bytes):j['output']={'bytes':len(j['output'])}
result=dict(checks=checks,ssh_jobs=len(audit),denied_without_admission=len(denied),snapshot=snapshot,limits='Native UI observations plus actual durable job/audit bytes; deterministic proposals, real Docker sshd. Not LAN authentication, live model coverage or remote rollback. SSH submission tool completed is distinct from eventual job outcome.')
a.output.write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n');print('PASS: native three modes, distinct manual/host-policy grants, output SHA, denied/no admission, three cancellations unknown')
