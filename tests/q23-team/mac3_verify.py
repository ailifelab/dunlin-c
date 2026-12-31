"""只读复核 mac3 成功、失败、重跑与前代归档，不重新启动应用。"""
import hashlib,json,re
from pathlib import Path
base=Path('reports/q23/team')
m=base/'mac3'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def record(name):return json.loads((m/(name+'M3.json')).read_text())
def log(name):return (m/(name+'M3.log')).read_text()
def passed(name,rc=0):
    meta=record(name)
    assert meta['rc']==rc and meta['stable'] and meta['before']==meta['after'],name
    assert (m/(name+'M3.log')).is_file()
    for p,h in meta['before'].items():
        if p.startswith('tests/'):assert sha(Path(p))==h,p
    return meta['before']
for line in (m/'prior/evidence.sha256').read_text().splitlines():
    h,p=line.split('  ',1)
    p=Path(p)
    if p in [base/'REPORT.md',base/'rows.json']:p=m/'prior'/p.name
    assert sha(p)==h,p
pins=record('primary')['pins']
ready=re.findall(r'^([0-9a-f]{64})  (.+)$',(m/'mac3.ready').read_text()+'\n'+(m/'sdk5.ready').read_text(),re.M)
assert len(pins)==len(ready)==5
for h,path in ready:assert any(p.endswith('/'+path) and v==h for p,v in pins.items())
sources=json.loads((m/'swiftM3-swift.json').read_text())
assert sources==record('primary')['swift']==record('debug')['swift']
for p,h in sources.items():assert sha(Path(p))==h,p
for name in ['swift','debugBuild']:
    hs=passed(name)
    assert hs[str((m/'.work/Host.swift').resolve())]==sha(m/'hostM3.input.txt')
    assert all(hs[p]==h for p,h in pins.items() if '/Helpers/' not in p)
assert sha(m/'fix/M3-button.input.txt')==passed('compileButton')[str((m/'.work/M3/Button.swift').resolve())]
assert passed('button') and '8 controls' in log('button')
def verify_bin(meta,debug):
    for p,h in pins.items():
        if p.endswith('/MacOS/dunlin') and '/Helpers/' not in p or p.endswith('Copilot.debug.dylib' if debug else 'libdunlin-test.dylib'):
            assert meta[p]==h,p
def host(meta):
    value,=[h for p,h in meta.items() if p.endswith('/team.dylib')]
    return value
for stage,expected,mode in [('primary',25,'sdk'),('debug',18,'app')]:
    batch=record(stage)
    debug=stage=='debug'
    prefix='debug' if debug else ''
    failures=[] if debug else ['bounds']
    assert batch['failed']==failures and batch['pins']==pins
    assert len(batch['cases'])==len(set(batch['cases']))==expected
    hosts=set()
    for case in batch['cases']:
        name=prefix+case
        meta=passed(name,int(case in failures))
        verify_bin(meta,debug)
        if any(p.endswith('/team.dylib') for p in meta):hosts.add(host(meta))
        if case in ('scope','outsider'):
            assert '请重新选择项目内的协作成员' in log(name) and 'Swift drain' in log(name)
        elif case in failures:
            assert 'AssertionError: choices' in log(name) and 'choices ["sender"]' in log(name)
        else:assert 'PASS' in log(name),name
    assert len(hosts)==1
    for name,needle in [('single',"'delivered': 1} actual rows 1"),('flush',"'delivered': 9} actual rows 9"),('scope',"'messages': []"),('helpers','no tools or replay'),('edgefinal','stale sender'),('edgefinal','stale receiver'),('edgefinal','25 unique deliveries')]:
        assert needle in log(prefix+name),name
    print('PASS archive',stage,expected,'initial failures',failures,'host',*hosts)
    probe=passed(mode+'ProbeBuild')
    assert probe[str((m/'.work/Members.swift').resolve())]==sha(m/'membersM3.input.txt')
    for suffix in ['Original','Callback']:
        name=mode+suffix
        meta=passed(name)
        verify_bin(meta,debug)
        assert (host(meta) in hosts)==(suffix=='Original')
        assert 'retry reported 8+2 once' in log(name) and 'recovery failure rolled back all' in log(name)
        if suffix=='Callback':assert log(name).count('completed ')>=4
        print('PASS',name,host(meta))
rows=json.loads((base/'rows.json').read_text())
assert [r['id'] for r in rows]==['D0'+str(i) for i in range(1,8)]
for r in rows:
    assert r['status']=='pass' and any('/mac3/debug' in f and f.endswith('.log') for f in r['evidence'])
    for p in r['evidence']:assert Path(p).is_file() and Path(p).stat().st_size,p
for line in (m/'checked-inputs.sha256').read_text().splitlines()+(m/'product.sha256').read_text().splitlines():
    h,p=line.split('  ',1)
    assert sha(Path(p))==h,p
for p in re.findall(r'\]\(([^)]+)\)',(base/'REPORT.md').read_text()):assert (base/p).is_file(),p
print('PASS D01-D07, prior evidence, mac3 product hashes and report links')
