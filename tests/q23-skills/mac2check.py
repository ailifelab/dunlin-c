"""核对本次矩阵、回执、已知失败和声明范围。"""
from pathlib import Path
import re,json,ast,hashlib
base=Path('reports/q23/skills/mac2')
matrix=Path('reports/q22/parity/MATRIX.md').read_text()
def read(name):return (base/(name+'.log')).read_text()
rows=json.loads((base/'before/rows.json').read_text())
assert [v['id'] for v in rows]==['H%02d'%n for n in range(9,15)]
cases={}
for name in ('cli','loop2','vault'):
    log=read(name)
    assert 'FAILURES []' in log
    for line in log.splitlines():
        m=re.match(r'RUN ((?:skill|mcp)-[a-z-]+) .*expected (\d+) input',line)
        if m:cases.setdefault(m[1],{}).setdefault(name,[]).append(int(m[2]))
groups={}
for row in rows:
    name=row['id']
    assert set(row)=={'id','cli','gui','status','evidence','limits'}
    assert all(Path(p).is_file() for p in row['evidence'])
    assert row['status']=='pass'
    section=matrix.split('### '+name+'\n')[1].split('### ')[0]
    commands=re.findall(r'\[\x60((?:skill|mcp)-[a-z-]+)\x60\]',section)
    assert commands
    groups[name]={}
    for command in commands:
        found=cases[command]
        assert any(k in found for k in ('cli','loop2'))
        assert any(0 in codes for codes in found.values()),command
        groups[name][command]=found
    print(name,len(commands),'commands')
assert sum(map(len,groups.values()))==40
(base/'commands.json').write_text(json.dumps(groups,indent=2)+'\n')
lead=Path('reports/q23/lead')
a,b=[json.loads((lead/('mac2-'+i+'.json')).read_text()) for i in ('before','after')]
print('manifest changes',set(a)^set(b))
for k in a.keys()|b.keys():
    if not k.startswith('tests/'):assert a.get(k)==b.get(k),k
for name in ['cli','loop2','vault','swift','extra2','core2']:
    log=read(name)
    assert log.endswith('COMPLETE\n') and 'Traceback' not in log,name
    for token in ['MacOS/dunlin: OK','MacOS/Dunlin Copilot.debug.dylib: OK','build/q23-c/libdunlin-test.dylib: OK']:
        assert log.splitlines().count(token)==2
    if name!='core2':assert 'FAILURES []' in log
    if name in ('swift','extra2'):
        assert '@rpath/Dunlin Copilot.debug.dylib' in log
        for src,digest in re.findall(r'^([\w/]+) ([\da-f]{64}) \(\(',log,re.M):
            path='dunlin-copilot/macos/Sources/DunlinApp/'+src+'.swift'
            assert a[path]==digest==hashlib.sha256(Path(path).read_bytes()).hexdigest(),path
            print(src,digest)
one=read('swift')
assert ast.literal_eval(one.split('\nTRACE ')[1].splitlines()[0])==['process-start','initialize','notifications/initialized','tools/list']*6
assert read('core2').count('PASS ')==3
for phrase in ['PASS 51 invalid rows','PASS allowlist edit preserves five limits','PASS CLI and Swift independent bounds','OK limits','OK precision','OK server','OK vault','OK skills','OK catalog','OK large']:
    assert phrase in one
for phrase in ['OK drafts','OK suggestion','PASS H12 refused link','PASS H12 refused over','PASS H12 refused pipe','PASS H12 accepted 65536 bytes','OBSERVED different serialization','OBSERVED stdio unchanged']:
    assert phrase in read('extra2')
assert "FAILURES ['isolation']" in read('diagnostic')
print('40 commands exercised. H13 isolation FAIL retained.')
