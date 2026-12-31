"""同时保留旧失败和新通过，拒绝只用观察用例替代原严格断言。"""
from pathlib import Path
import ast,hashlib,json
r=Path('reports/q23/skills')
old=(r/'mac2/diagnostic.log').read_text()
new=(r/'fix3/run2.log').read_text()
assert "FAILURES ['isolation']" in old
assert 'OBSERVED stdio unchanged, old hash refused 64' in (r/'mac2/extra2.log').read_text()
assert new.endswith('COMPLETE\n') and new.count('FAILURES []')==2 and 'Traceback' not in new
assert hashlib.sha256(Path('desktop/mcp_tools.c').read_bytes()).hexdigest() in new
for name in 'isolation limits precision server vault basic keys identity_race stdio'.split():
    assert '\nOK '+name+'\n' in new
for label in ['PASS unchanged stdio old hash accepted at revision 4 without launch','PASS stale revision and invalid types/fields rejected without writes','PASS server order changed, nested and top-level representations retained by name','PASS fresh authorization accepted without launch','PASS 51 invalid rows']:
    assert label in new
assert new.count('PASS effective change rejects old hash 64')==5
def hashes(log):
    return [line.split()[-1] for line in log.splitlines() if line.startswith('RAW ')]
a,b=hashes(old)[:2],hashes(new)
assert a[0]!=a[1] and b==[a[0],a[0]]
print('HTTP mac2',*a,'private',*b)
cold=[line.split()[2] for line in new.splitlines() if line.startswith('COLD private=bundle ')]
assert len(cold)>=15 and cold[0]==cold[1]
print('stdio private and embedded CLI cold reads',len(cold),'unchanged',cold[0])
assert ast.literal_eval(new.split('\nTRACE ')[1].splitlines()[0])==['process-start','initialize','notifications/initialized','tools/list']*6
print('PASS private H13, 5 changed rows rejected previous hash, retained old failure')
