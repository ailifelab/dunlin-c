#!/usr/bin/env python3
"""Evidence gate for fixed DSH behavior contracts; never executes model/tools.

Structural and exact fixture/identity checks do not prove behavioral completeness,
source correctness or platform compatibility. Run the actual reference/host cases
first; absent or skipped lifecycle checks stay unverified.
"""
import argparse,csv,hashlib,json,pathlib,sys,collections
ROOT=pathlib.Path(__file__).resolve().parents[1]
STATUSES={'pass','fail','unverified','not_applicable'}
REQUIRED={'schema','success','failure','approval','cancel','recovery','bounds','host'}
class ContractError(ValueError):pass
def demand(ok,message):
 if not ok:raise ContractError(message)
def local(root,name):
 demand(isinstance(name,str) and name,'Invalid evidence path')
 p=pathlib.Path(name);demand(not p.is_absolute() and '..' not in p.parts,'Evidence escapes workspace')
 p=root/p
 try:p.resolve().relative_to(root.resolve())
 except ValueError:raise ContractError('Evidence resolves outside workspace')
 demand(p.is_file(),'Missing evidence: '+name);return p
def digest(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def verify_refs(root,rows):
 demand(isinstance(rows,list) and bool(rows),'Passing result requires evidence')
 for row in rows:demand(isinstance(row,dict) and digest(local(root,row.get('path')))==row.get('sha256'),'Evidence/input hash mismatch')
def traces_match(root,comparison):
 demand(isinstance(comparison,dict),'Missing differential comparison')
 data=[]
 for key in ['inputs','reference','actual']:
  p=local(root,comparison.get(key))
  with p.open(encoding='utf-8') as stream:
   rows=[json.loads(line) for line in stream if line.strip()]
  demand(bool(rows),'Empty differential trace: '+key)
  ids=[r.get('id') for r in rows];demand(all(isinstance(i,str) and i for i in ids) and len(set(ids))==len(ids),'Missing or duplicate differential IDs')
  data.append(rows)
 demand([r['id'] for r in data[0]]==[r['id'] for r in data[1]]==[r['id'] for r in data[2]],'Differential case coverage/order differs')
 for row in data[1]+data[2]:demand(isinstance(row.get('accepted'),bool),'Missing observed result')
 demand(data[1]==data[2],'Upstream/Dunlin behavior trace differs')
 return len(data[0])
def check(document,root=ROOT,only=(),hashes=True):
 demand(document.get('version')==1,'Unsupported behavior standard version')
 baseline=document.get('baseline',{});demand(baseline.get('commit')=='1f81c047fc48fa190a683e469daa699857e9afe8' and baseline.get('tag')=='dsh-v0.2.1-rc.3','Pinned baseline changed without new acceptance')
 inventory=document.get('inventory',{});p=local(root,inventory.get('path'));demand(digest(p)==inventory.get('sha256'),'Inventory identity changed')
 rows=list(csv.DictReader(p.read_text().splitlines()));expected={(r['kind'],r['official_id'],r['official_component_or_mode']) for r in rows};demand(len(rows)==len(expected),'Baseline contains duplicate qualified entries')
 entries=document.get('entries');demand(isinstance(entries,list) and bool(entries),'Empty behavior inventory')
 actual={(e.get('kind'),e.get('official_id'),e.get('component_or_mode')) for e in entries};demand(len(entries)==len(actual) and actual==expected,'Missing/duplicate/unexpected baseline behavior entry')
 manifest_path=local(root,baseline.get('source_manifest'));demand(digest(manifest_path)==baseline.get('source_manifest_sha256'),'Baseline manifest identity changed')
 manifest=json.loads(manifest_path.read_text());demand(manifest.get('commit')==baseline['commit'],'Upstream source commit differs');sources={e['path']:e for e in manifest['entries']}
 facets={};count=collections.Counter();selected_ids=set(only)
 for entry in entries:
  demand(entry.get('legacy_inventory_label_is_acceptance') is False,'Legacy labels cannot establish behavior acceptance')
  refs=entry.get('baseline_sources');demand(isinstance(refs,list) and bool(refs),'Entry lacks pinned upstream source')
  for ref in refs:demand(ref.get('path') in sources and ref.get('sha256')==sources[ref['path']]['sha256'] and ref.get('git_blob')==sources[ref['path']]['git_blob'],'Baseline source reference mismatch')
  items=entry.get('required_facets');demand(isinstance(items,list) and bool(items),'Entry has no behavior obligations')
  names={f.get('contract') for f in items};demand(REQUIRED.issubset(names) and len(names)==len(items),'Missing or duplicate required behavior facet')
  for f in items:
   ident=f.get('id');status=f.get('status');demand(isinstance(ident,str) and ident.startswith(entry['id']+'/') and ident not in facets,'Invalid/duplicate facet identity');demand(status in STATUSES,'Invalid acceptance status');demand(isinstance(f.get('reason'),str) and f['reason'],'Missing result scope/limit reason');facets[ident]=f
   if status=='not_applicable':demand(isinstance(f.get('applicability'),dict) and bool(f['applicability'].get('boundary')) and bool(f['applicability'].get('source')),'Exclusion requires a grounded boundary/source; release exclusion alone is not parity')
   if status=='pass':
    demand(bool(f.get('comparison')),'A passing facet requires paired upstream/Dunlin observations')
    observed={f['comparison'].get(k) for k in ['inputs','reference','actual']}
    demand(None not in observed and observed.issubset({r.get('path') for r in f.get('evidence',[])}),'Comparison files must be hash-bound evidence')
    if hashes and (not selected_ids or ident in selected_ids):
     verify_refs(root,f.get('evidence'))
     verify_refs(root,f.get('dunlin_inputs'))
     traces_match(root,f['comparison'])
  statuses=[f['status'] for f in items];aggregate='fail' if 'fail' in statuses else 'pass' if all(s in ['pass','not_applicable'] for s in statuses) else 'unverified';demand(entry.get('parity_status')==aggregate,'Entry aggregate hides an incomplete/failed facet')
  if aggregate=='pass':demand(entry.get('mapping_status')=='behavior_reviewed','Candidate component mapping cannot establish complete parity')
  count[aggregate]+=1
 if only:
  demand(all(i in facets for i in only),'Unknown selected behavior facet');selected=[facets[i] for i in only]
 else:selected=list(facets.values())
 statuses=collections.Counter(f['status'] for f in selected);ready=all(f['status'] in ['pass','not_applicable'] for f in selected)
 return dict(metadata='pass',baseline=baseline['commit'],references=len(entries),entry_statuses=dict(count),selected_facets=len(selected),facet_statuses=dict(statuses),ready=ready,limits='Source identity, obligation coverage and exact recorded fixture comparison only. This does not execute tests, establish that the inventory is exhaustive, endorse model competence or prove full platform/DSH parity.')
def main():
 a=argparse.ArgumentParser();a.add_argument('--matrix',default='validation/dsh-behavior.json');a.add_argument('--only',action='append',default=[]);a.add_argument('--ready',action='store_true');args=a.parse_args()
 try:r=check(json.loads(local(ROOT,args.matrix).read_text()),only=args.only)
 except (ContractError,ValueError,KeyError,TypeError,OSError) as e:print('INVALID: '+str(e));return 2
 print(json.dumps(r,ensure_ascii=False,indent=2));return 1 if args.ready and not r['ready'] else 0
if __name__=='__main__':raise SystemExit(main())
