"""Verify captured NORMAL Debug App native acceptance, never substitute a C host.
Run after the UI fixture has exited and exported its actual database rows.
"""
import argparse,json,hashlib,base64
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('report',type=Path);p.add_argument('run',type=Path);p.add_argument('actions',type=Path);p.add_argument('output',type=Path);a=p.parse_args()
j=json.loads(a.report.read_text());assert not j['errors'];assert j['steps']=={'P1 request':9,'P1 request next':3,'P1 agent':9,'P1 agent next':3,'P1 full-access':9}
def rows(name):return json.loads((a.run/(name+'.json')).read_text())
audit=rows('docker_broker_audit');events=rows('docker_broker_audit_events');grants=rows('grant_decision_audit');issued=rows('grant_records');jobs=rows('process_jobs');runs=rows('run_records');tools=rows('tool_records')
assert len(audit)==33 and len(events)==66
assert len(jobs)==14 and all(x['state']==2 and x['exit_code']==0 for x in jobs)
assert len(runs)==5 and all(x['status']=='completed' for x in runs)
by_grant={x['grant_id']:x for x in grants};issued={x['id']:x for x in issued};joined=[]
for x in audit:
 assert x['state']=='returned' and x['exit_code']==0
 ev=[e for e in events if e['id']==x['id']];assert {e['event'] for e in ev}=={'admitted','returned'}
 assert all(e['via']==x['via'] and e['grant_id']==x['grant_id'] for e in ev)
 if x['grant_id']:
  grant=issued[x['grant_id']];assert grant['tool']==x['action'] and grant['allowed']==1
  if grant['chat']=='p1-full-access':assert x['via']=='host_policy' and x['grant_id'] not in by_grant
  else:assert x['via']==by_grant[x['grant_id']]['via']
  joined.append(dict(grant_id=x['grant_id'],chat=grant['chat'],action=x['action'],via=x['via'],events=sorted(e['event'] for e in ev),exit_code=x['exit_code']))
assert len(grants)==16 and sum(x['via']=='manual' for x in grants)==10 and sum(x['via']=='turn_class' for x in grants)==6
for mode in ('request','agent'):
 mode_rows=[x for x in joined if x['chat']=='p1-'+mode]
 assert [x['via'] for x in mode_rows]==['manual','manual','turn_class','manual','turn_class','turn_class','manual','manual']
for phase in j['steps']:
 obs=[x for x in j['observations'] if x['phase']==phase]
 assert all(x['receipt']['state']=='completed' and x['receipt']['exit_code']==0 for x in obs if x['tool']=='job_status' and x['receipt']['state'] not in ('running','cancelling'))
 if 'next' not in phase:assert any('DUNLIN_P1_NATIVE' in x['receipt'].get('output','') for x in obs if x['tool']=='job_output')
actions=[json.loads(x) for x in a.actions.read_text().splitlines()];assert len(actions)==10
assert all(x['tool'] in ('docker_compose_up','docker_compose_down') for x in actions)
assert [x['id'] for x in actions]==(['approval.allowOnce','approval.allowTurnClass','approval.allowTurnClass','approval.allowOnce','approval.allowOnce']*2)
summary=dict(status='pass',scope='Actual normal Debug App + native panel CUA + finite local provider + real Docker; no live-model competence claim',phases=j['steps'],audit_calls=len(audit),audit_events=len(events),jobs=len(jobs),runs=len(runs),native_button_actions=actions,joined_grants=joined,inputs=[dict(path=str(f),sha256=hashlib.sha256(f.read_bytes()).hexdigest()) for f in [a.report,a.actions,*a.run.glob('*.json')]])
a.output.write_text(json.dumps(summary,indent=2)+'\n');print('PASS normal native UI: five completed turns, 14 completed exit0 jobs, 33 admission/settlement pairs, grants/manual/turn_class/policy joined, next-turn asks')
