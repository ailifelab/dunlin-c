"""仅核对已有证据，不启动应用。"""
from pathlib import Path
import hashlib,json
r=Path('reports/q23/quota/mac3')
def log(name):
 s=(r/(name+'.log')).read_text()
 assert not any(x in s for x in ['Traceback','AssertionError','Fatal error','FAIL ']),name
 return s
def verify():
 assert log('before')==log('preflight')==log('after')
 assert 'PASS 4096 restart combinations, accepted 160' in log('policy')
 assert 'PASS forged' in log('forged')
 assert log('timing').count('PASS ')==3
 assert log('recovery').count('exactly two requests')==6
 runs=log('results').splitlines()
 assert len(runs)==6 and all(line.endswith('exit=0') for line in runs)
 for name in ('online','offline','race','tool'):
  s=log(name)
  assert 'PASS stable inputs, single prompt per request' in s
  if name in ('online','tool'):
   assert s.count('invalid control')==9 and s.count('PASS preserved route')==2
   assert 'GUI pauseQuotaWait cleared paused ticket' in s and 'mode reopen' in s
   assert 'explicit local retry complete' in s and '"status":"completed"' in s
  if name=='tool':assert 'PASS one committed read retained after retry, no replay' in s
  if name=='race':assert 'PASS GUI removed wait before CLI confirmation' in s
  if name=='offline':
   assert s.count('PASS stale confirmation kept replacement')==2
   assert 'PASS symlink and multiple hard links refused' in s
 for batch in ('mac1','mac2'):
  old=r.parent/(batch+'-archive')
  for line in (old/'SHA256SUMS').read_text().splitlines():
   expected,filename=line.split('  ',1)
   p=Path(filename)
   if p.parent==r.parent and p.name in ['REPORT.md','rows.json']:p=old/p.name
   assert hashlib.sha256(p.read_bytes()).hexdigest()==expected,p
  print('PASS original hashes retained',batch)
 print('PASS mac3 E11 evidence')
if __name__=='__main__':verify()
