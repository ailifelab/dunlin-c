"""核验本次归档的一致性。不能以检查器结果代替业务裁决。"""
from pathlib import Path
import hashlib,json,re
base=Path('reports/q23/team')
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def manifest(name):
    return {p:h for h,p in (line.split('  ',1) for line in (base/name).read_text().splitlines())}
# Preview 仅在批次前后校验。每条命令独立比对应用入口、调试库、包内命令和测试库。
pins={p:h for p,h in manifest('build12.sha256').items() if not p.endswith('/__preview.dylib')}
assert len(pins)==4
inputs=manifest('inputs.sha256')
rows=json.loads((base/'before-fix/rows.json').read_text())
assert [x['id'] for x in rows]==['D0'+str(i) for i in range(1,8)]
assert {r['id'] for r in rows if r['status']=='fail'}=={'D04','D05'}
seen=set()
host=set()
for row in rows:
    assert set(row)=={'cli','gui','id','status','limits','evidence'} and all(row.values())
    bad=[]
    for raw in row['evidence']:
        path=Path(raw)
        assert path.parent==base and path.stat().st_size>0
        if not raw.endswith('12.log'):continue
        name=path.stem
        seen.add(name)
        run=json.loads(path.with_suffix('.json').read_text())
        assert run['before']==run['after'] and run['stable']
        assert all(run['before'][p]==h for p,h in pins.items())
        for p,h in run['before'].items():
            if p.startswith('tests/'):assert inputs[p]==h
            if p.endswith('/team.dylib'):host.add(h)
        if run['rc']:
            assert run['rc']==1 and 'AssertionError' in path.read_text()
            bad.append(name)
        else:assert 'PASS' in path.read_text()
    assert sorted(bad)=={'D04':['flush12','single12'],'D05':['outsider12','scope12']}.get(row['id'],[])
assert len(seen)==23 and len(host)==1
for name,expected in [('single12',"'delivered': 0} actual rows 1"),('flush12',"'delivered': 1} actual rows 9"),('scope12',"'state': 'pending'"),('outsider12','已放入收件箱')]:
    assert expected in (base/(name+'.log')).read_text()
swift=json.loads((base/'swift12.json').read_text())
assert swift['rc']==0 and swift['stable']
assert sha(base/'swift12.input.txt')==swift['before'][str((base/'.work/Host.swift').resolve())]
assert all(inputs[p]==h for p,h in json.loads((base/'swift12-swift.json').read_text()).items())
for p in re.findall(r'\]\(([^)]+)\)',(base/'before-fix/REPORT.md').read_text()):assert (base/p).is_file(),p
print('PASS evidence consistency: 7 rows, 23 pinned cases, 4 red cases preserved, 1 Swift host',next(iter(host)))

# 旧失败保留并独立核验。修复验收必须换用同一私有布局的命令、库和 Swift 宿主。
rows=json.loads((base/'rows.json').read_text())
assert [r['id'] for r in rows]==['D0'+str(i) for i in range(1,8)]
assert all(r['status']=='pass' and set(r)=={'id','status','cli','gui','evidence','limits'} for r in rows)
linked=json.loads((base/'fix/r2-link.json').read_text())
assert all(linked['inputs'][p]==h for p,h in manifest('fix/product.sha256').items() if not p.endswith('.swift'))
assert all(sha(Path(p))==h for p,h in manifest('fix/product.sha256').items())
assert json.loads((base/'swiftr2-swift.json').read_text())['dunlin-copilot/macos/Sources/DunlinApp/Agent/AgentCollaborationView.swift']==manifest('fix/product.sha256')['dunlin-copilot/macos/Sources/DunlinApp/Agent/AgentCollaborationView.swift']
cmd=json.loads((base/'swiftr2.json').read_text())
assert cmd['stable'] and cmd['rc']==0
assert sha(base/'fix/r2-host.input.txt')==cmd['before'][str((base/'.work/r2/Host.swift').resolve())]
cases=set()
hosts=set()
for row in rows:
    assert any(f.endswith('r2.log') for f in row['evidence'])
    for f in row['evidence']:
        p=Path(f)
        assert base in p.parents and p.is_file() and p.stat().st_size>0,p
        if not f.endswith('r2.log'):continue
        rec=json.loads(p.with_suffix('.json').read_text())
        assert rec['rc']==0 and rec['stable'] and rec['before']==rec['after'],p
        if p.stem=='buttonr2':
            assert '8 controls' in p.read_text()
            continue
        assert all(rec['before'][path]==value for path,value in linked['outputs'].items())
        for path,value in rec['before'].items():
            if path.endswith('/team.dylib'):hosts.add(value)
            if path.startswith('tests/'):assert sha(Path(path))==value
        cases.add(p.stem)
assert len(hosts)==1 and len(cases)==24,(hosts,cases)
for label,sample in [('single',"'delivered': 1} actual rows 1"),('flush',"'delivered': 9} actual rows 9"),
                     ('scope',"'members': []"),('scope',"'messages': []"),('outsider','请重新选择项目内的协作成员'),
                     ('bounds','uninitialized worker refused'),('bounds','retry reported 8+2 once'),
                     ('bounds','recovery failure rolled back all'),('bounds','16 unique pending')]:
    assert sample in (base/(label+'r2.log')).read_text()
for p in re.findall(r'\]\(([^)]+)\)',(base/'REPORT.md').read_text()):assert (base/p).is_file(),p
print('PASS 7 updated rows, 24 private cases and button predicates, full source rebuild, one Swift host',next(iter(hosts)))
