"""Actual default managed-command alias isolation, including unavailable fallback."""
import json,pathlib,subprocess,sys,tempfile,os
with tempfile.TemporaryDirectory(prefix='dunlin-owned-write-alias-') as tmp:
 root=pathlib.Path(tmp);work=root/'work';work.mkdir();outside=root/'outside';outside.mkdir();secret=outside/'protected';secret.write_text('unchanged')
 p=subprocess.Popen([sys.argv[1],str(work)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,universal_newlines=True)
 try:
  assert p.stdout.readline().strip()=='ready'
  def run(command):
   p.stdin.write(command+'\n');p.stdin.flush();return json.loads(p.stdout.readline())
  first=run('printf before > ordinary; cat ordinary');assert first['status']==0 and 'before' in first['output'],first
  os.link(str(secret),str(work/'hard'))
  blocked=run('printf bad > hard');assert blocked['status']!=0,blocked;assert secret.read_text()=='unchanged'
  other=run('printf after > unrelated; cat unrelated')
  expected=sys.argv[2]
  if expected=='namespace':assert other['status']==0 and 'after' in other['output'],other
  elif expected=='blocked':assert other['status']!=0 and not (work/'unrelated').exists(),other
  else:raise AssertionError(expected)
  assert secret.read_text()=='unchanged'
  print('PASS default workspace writes before alias; pre-existing hardlink cannot modify outside inode; fallback='+expected)
 finally:p.stdin.close();assert p.wait(timeout=10)==0
