"""核对本次矩阵、回执、已知失败和声明范围。"""
from pathlib import Path
import re,json,ast,hashlib
base=Path('reports/q23/skills')
matrix=Path('reports/q22/parity/MATRIX.md').read_text()
def read(name):return (base/(name+'.log')).read_text()
rows=json.loads((base/'fix/before/rows.json').read_text())
assert [v['id'] for v in rows]==['H%02d'%n for n in range(9,15)]
cases={}
for name in ('local','loop2','vault'):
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
    assert row['status']==('fail' if name=='H13' else 'pass')
    section=matrix.split('### '+name+'\n')[1].split('### ')[0]
    commands=re.findall(r'\[\x60((?:skill|mcp)-[a-z-]+)\x60\]',section)
    assert commands
    groups[name]={}
    for command in commands:
        found=cases[command]
        assert any(k in found for k in ('local','loop2'))
        assert any(0 in codes for codes in found.values()),command
        groups[name][command]=found
    print(name,len(commands),'commands',row['status'])
assert sum(map(len,groups.values()))==40
assert json.loads((base/'commands.json').read_text())==groups
one=read('host-local')
two=read('host-drafts')
assert "FAILURES ['limits']" in one and 'FAILURES []' in two
assert "AssertionError: ('messageBytes', 65536, 1048576)" in one
assert 'message 65536 1048576 catalog 131072 2097152 exposed 8192 131072' in one
for case in ['skills','catalog','large','server','vault']:assert '\nOK '+case+'\n' in one
for case in ['drafts','suggestion']:assert '\nOK '+case+'\n' in two
assert ast.literal_eval(one.split('\nTRACE ')[1].splitlines()[0])==['process-start','initialize','notifications/initialized','tools/list']*6
assert read('core').count('PASS ')==3
for name in ['host-local','host-drafts','core','vault','local','loop2']:
    hashes=[line.split()[0] for line in read(name).splitlines()[4:9]]
    assert hashes==[line.split()[0] for line in one.splitlines()[4:9]]
assert hashlib.sha256((base/'MCPSettingsView.before.swift.txt').read_bytes()).hexdigest() in one
print('PASS receipt consistency, same app/CLI/SDK hashes, retained H13 failure')
# 旧判定必须继续复现，只有新回执同时满足要求，才允许更新当前判定。
fixed=read('fix/expanded')
assert 'FAILURES []' in fixed and 'Traceback' not in fixed
for case in ['limits','precision','server','vault']:
    assert '\nOK '+case+'\n' in fixed
assert 'message 65536 65536 catalog 131072 131072 exposed 8192 8192' in fixed
assert 'PASS H13 invalid values rejected without writes count=51' in fixed
assert 'PASS 51 invalid rows, decline and stale revision leave identical receipt' in fixed
assert 'PASS allowlist edit preserves five limits' in fixed
assert 'PASS CLI and Swift independent bounds, exact bytes and cold reads' in fixed
assert ast.literal_eval(fixed.split('\nTRACE ')[1].splitlines()[0])==['process-start','initialize','notifications/initialized','tools/list']*6
assert hashlib.sha256((base/'fix/host.swift.txt').read_bytes()).hexdigest() in fixed
check=read('fix/typecheck')
assert check.endswith('PASS\n') and check.splitlines()[-2].split()[0] in fixed
current=json.loads((base/'rows.json').read_text())
assert len(current)==6
for old,new in zip(rows,current):
    assert old.keys()==new.keys() and new['id']==old['id'] and new['status']=='pass'
    assert set(old['evidence'])<=set(new['evidence'])
    assert all(Path(p).is_file() for p in new['evidence'])
    if new['id']!='H13':
        assert all(old[key]==new[key] for key in ('cli','gui','limits'))
    print('CURRENT',new['id'],new['status'])
