"""从原始时间线、冷读及收集摘要重新计算关键观察。"""
import csv,json,statistics,hashlib
from pathlib import Path
r=Path('reports/q23/async')
def read(f):return list(csv.DictReader(f.open()))
def stats(vals):return (min(vals),statistics.median(vals),max(vals))
def sha(f):return hashlib.sha256(f.read_bytes()).hexdigest()
incident=Path('reports/q23/timeout/sdk3-matrix/aux-control-limited')
raw=read(incident/'timeline.csv')
print('incident',sha(incident/'timeline.csv'),sha(incident/'observation.json'))
events=[e for e in raw if e['thread']=='16720880']
assert [e['operation'] for e in events]==['shm']*4
assert not any(e['operation']=='model.request' for e in raw)
print('sdk3',[(e['operation'],e['start_us']) for e in raw if e['operation'] in ('turn.start','chat.commit','turn.end') or e in events])
print('incident cancel.poll',sum(e['operation']=='cancel.poll' for e in raw))
for n in ('baseline','controls'):
    h=json.loads((r/n/'manifest.json').read_text())['files']
    print(n,'current differences from initial manifest',[p for p,k in h.items() if not Path(p).exists() or sha(Path(p))!=k])
allrows=[]
for folder,n in [('historical',8),('replay',12),('natural',21),('v3/paired',15)]:
    d=r/folder
    assert (r/(folder+'.log')).read_text().endswith('inputs unchanged\n')
    rows=read(d/'summary.csv')
    assert len(rows)==n
    for row in rows:
        case=d/row['case']
        data=json.loads((case/'observation.json').read_text())
        assert data['config']['task_timeout_ms']==1500 and data['config']['timeout_ms']==5000
        assert data['filesUnchanged'] and not data['partial'] and data['snapshots'][0]==data['snapshots'][1]
        assert data['result']['status']=='timeout' and 'approval.denied' not in (case/'timeline.csv').read_text()
        mode=row['case'].split('-')[1]
        if mode in ('wire','wait1600'):
            assert row['rc']=='1' and 'assertion' in data
            assert int(row['http'])==int(mode=='wire')
            if mode=='wait1600':
                assert row['request']=='' and not row['fifth_shm'] and row['fourth_shm']
        else:
            assert row['rc']=='0' and row['http']=='6'
            assert [x['phase'] for x in data['requests']]==['read']*4+['overflow','summary-timeout']
            if mode!='wait250':allrows.append((folder,mode,row))
    print(folder,len(rows),'verified')
for label in ('sdk3','sdk5','timed','paired'):
    group=[row for folder,mode,row in allrows if label==('sdk3' if folder in ('historical','replay') else 'sdk5' if mode=='sdk' else 'paired' if folder=='v3/paired' else 'timed')]
    print(label,len(group),'commit-request',stats([int(x['commit_request']) for x in group]),'commit-handler',stats([int(x['commit_handler']) for x in group]))
dups=[]
for case in sorted((r/'v3/paired').glob('*-timed')):
    records=read(case/'digests.csv')
    assert len(records)==10
    costs=[]
    for x,y in zip(records[::2],records[1::2]):
        assert x['status']==y['status']=='0' and len(x['body'])==len(x['source'])==len(x['envelope'])==64
        assert all(x[key]==y[key] for key in ('thread','lower','bytes','source','body','envelope'))
        costs.append(int(y['wall_us']))
    dups.append(sum(costs))
print('duplicate second total per task',stats(dups))
assert len(dups)==8 and len(allrows)==50
print('50 natural complete, 2 short stalls, 4 original assertion failures preserved')
