"""核对原始归档与双库业务验收。仅从仓库证据读取，无需启动应用。"""
import hashlib,json,re
from pathlib import Path
base=Path('reports/q23/team')
m=base/'mac2'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def record(label):return json.loads((m/(label+'.json')).read_text())
def passed(label):
    meta=record(label)
    assert meta['rc']==0 and meta['stable'] and meta['before']==meta['after'],label
    assert (m/(label+'.log')).is_file()
    for p,h in meta['before'].items():
        if p.startswith('tests/'):assert sha(Path(p))==h,p
    return meta['before']
for line in (m/'prior/evidence.sha256').read_text().splitlines():
    h,p=line.split('  ',1)
    p=Path(p)
    if p in [base/'REPORT.md',base/'rows.json']:p=m/'prior'/p.name
    assert sha(p)==h,p
pins=record('primaryM2')['pins']
assert len(pins)==5
for path,h in re.findall(r'^([0-9a-f]{64})  (.+)$',(m/'mac2.ready').read_text()+(m/'sdk3.ready').read_text(),re.M):
    assert any(p.endswith('/'+h) and v==path for p,v in pins.items())
sources=record('swiftM2-swift')
for p,h in sources.items():assert h==record('primaryM2')['swift'][p]
for name in ['swiftM2','debugBuildM2']:
    hs=passed(name)
    assert hs[str((m/'.work/Host.swift').resolve())]==sha(m/'hostM2.input.txt')
    assert all(hs[p]==h for p,h in pins.items() if '/Helpers/' not in p)
assert sha(m/'fix/M2-button.input.txt')==passed('compileButtonM2')[str((m/'.work/M2/Button.swift').resolve())]
assert passed('buttonM2') and '8 controls' in (m/'buttonM2.log').read_text()
for stage,expected in [('primary',24),('debug',17),('debugFinal',1)]:
    batch=record(stage+'M2')
    assert not batch['failed'] and batch['pins']==pins and batch['swift']==sources
    assert len(set(batch['cases']))==expected
    debug=stage.startswith('debug')
    hosts=set()
    for case in batch['cases']:
        label=('debug' if debug else '')+case+'M2'
        meta=passed(label)
        for p,h in pins.items():
            if p.endswith('/MacOS/dunlin') and '/Helpers/' not in p or p.endswith('Copilot.debug.dylib' if debug else 'libdunlin-test.dylib'):
                assert meta[p]==h,label
        for p,h in meta.items():
            if p.endswith('/team.dylib'):hosts.add(h)
        raw=(m/(label+'.log')).read_text()
        if case in ('scope','outsider'):
            assert '请重新选择项目内的协作成员' in raw and 'Swift drain' in raw,label
        else:assert 'PASS' in raw,label
    assert len(hosts)==1
    if stage=='debug':original=hosts
    if stage=='debugFinal':assert original==hosts
    print('PASS',stage,expected,'stable',*hosts)
for prefix in ['','debug']:
    for name,needle in [('single',"'delivered': 1} actual rows 1"),('flush',"'delivered': 9} actual rows 9"),('bounds','retry reported 8+2 once'),('scope',"'messages': []"),('helpers','no tools or replay')]:
        assert needle in (m/(prefix+name+'M2.log')).read_text()
for needle in ['stale sender','stale receiver','25 unique deliveries']:
    assert needle in (m/'debugedgefinalM2.log').read_text()
rows=json.loads((base/'rows.json').read_text())
assert [r['id'] for r in rows]==['D0'+str(i) for i in range(1,8)]
for r in rows:
    assert r['status']=='pass' and any('/mac2/debug' in f and f.endswith('.log') for f in r['evidence'])
    for p in r['evidence']:assert Path(p).is_file() and Path(p).stat().st_size,p
print('PASS D01-D07, archived hashes, double regressions and button conditions')
for line in (m/'product.sha256').read_text().splitlines():
    h,p=line.split('  ',1)
    assert sha(Path(p))==h,p
for p in re.findall(r'\]\(([^)]+)\)',(base/'REPORT.md').read_text()):assert (base/p).is_file(),p
print('PASS mac2 product and report links')
