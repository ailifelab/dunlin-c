#!/usr/bin/env python3
"""Real managed commands through the forced namespace backend; no model."""
import contextlib,json,os,pathlib,shlex,subprocess,sys,tempfile
@contextlib.contextmanager
def workspace(path):
 p=subprocess.Popen([sys.argv[1],str(path)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,universal_newlines=True)
 try:assert p.stdout.readline().strip()=='ready';yield p
 finally:p.stdin.close();assert p.wait(timeout=10)==0
def run(p,command,success):
 p.stdin.write(command+'\n');p.stdin.flush();r=json.loads(p.stdout.readline());assert (r['status']==0)==success,r;return r['output']
with tempfile.TemporaryDirectory(prefix='dunlin-legacy-negative-') as tmp:
 root=pathlib.Path(tmp);own=root/'own';own.mkdir();outside=root/'outside';outside.mkdir();secret=outside/'protected';secret.write_text('original')
 (own/'escape').symlink_to(outside,target_is_directory=True)
 with workspace(own) as p:
  assert 'inside' in run(p,'printf inside > result; cat result',True)
  run(p,'printf bad > '+shlex.quote(str(secret)),False);assert secret.read_text()=='original'
  run(p,'printf bad > escape/protected',False);assert secret.read_text()=='original'
  run(p,'printf bad > '+shlex.quote('/proc/1/root'+str(secret)),False);assert secret.read_text()=='original'
  code='import os,stat,fcntl; live=[]\nfor fd in range(3,512):\n try: os.fstat(fd);live.append(fd)\n except OSError: pass\nbad=[fd for fd in live if not stat.S_ISREG(os.fstat(fd).st_mode) or os.fstat(fd).st_uid==os.geteuid() or not os.fstat(fd).st_mode&0o111 or os.fstat(fd).st_mode&0o22 or fcntl.fcntl(fd,fcntl.F_GETFL)&(os.O_PATH|os.O_ACCMODE)]\nassert not bad,bad\nprint("NO_ORIGINAL_FDS")'
  assert 'NO_ORIGINAL_FDS' in run(p,'/usr/bin/python3 -c '+shlex.quote('exec('+repr(code)+')'),True)
  (own/'hard').hardlink_to(secret) if hasattr(pathlib.Path,'hardlink_to') else os.link(str(secret),str(own/'hard'))
  run(p,'printf bad > hard',False);assert secret.read_text()=='original'
  assert 'independent' in run(p,'printf independent > other; cat other',True),'hardlink must not block unrelated work'
 parent=root/'parent';ancestor=parent/'ancestor';peer=ancestor/'peer';peer.mkdir(parents=True);target=peer/'protected';target.write_text('nested-original')
 with workspace(peer),workspace(parent) as p:
  run(p,'printf bad > ancestor/peer/protected',False);assert target.read_text()=='nested-original'
  run(p,'mv ancestor renamed',False);assert target.read_text()=='nested-original'
  assert 'parent-ok' in run(p,'printf parent-ok > result; cat result',True)
  run(p,'chmod u+w ancestor/peer/protected && printf bad > ancestor/peer/protected',False);assert target.read_text()=='nested-original'
if len(sys.argv)>2:
 mounted=pathlib.Path(sys.argv[2]);target=mounted/'outside'/'protected';before=target.read_text()
 with workspace(mounted/'work') as p:
  result=run(p,'printf bad > alias/protected; printf should-not-run > own-result',False)
  assert 'write isolation unavailable' in result and target.read_text()==before and not (mounted/'work'/'own-result').exists()
print('PASS actual namespace-managed commands: own writes, outside/symlink/proc-root denial, no original FDs, read-only hardlink aliases with unrelated work preserved, nested peer/ancestor denial and optional pre-existing mount-alias rejection')
