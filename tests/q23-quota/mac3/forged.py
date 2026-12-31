import os,pty,subprocess,json,tempfile,hashlib,select,sys,fcntl,time
from pathlib import Path
r=Path('reports/q23/quota/mac3').resolve()
from os import getuid
from pwd import getpwuid
app=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS")
assert (r.parent.parent/'lead/mac3.ready').is_file() and (r.parent.parent/'lead/sdk5.ready').is_file()
cli=app/'dunlin'
for p in [cli,*app.glob('Dunlin*'),Path('build/q23-e/libdunlin-test.dylib')]:
 if p.is_file(): print(hashlib.sha256(p.read_bytes()).hexdigest(),p)
with tempfile.TemporaryDirectory(dir=r) as t:
 d=Path(t)/'data';d.mkdir(mode=0o700)
 env=dict(HOME=t,CFFIXED_USER_HOME=t,TMPDIR=t,XDG_CONFIG_HOME=t,PATH='/usr/bin:/bin')
 base=[str(cli),'--desktop-data',str(d),'--identity','local']
 f=d/('restart-'+hashlib.sha256(b'abc').hexdigest()+'.json')
 def run(cmd,rc=0,confirm=None):
  args=base+cmd.split()
  if confirm:
   pid,fd=pty.fork()
   if not pid:os.execve(args[0],args,env)
   out=b''
   while select.select([fd],[],[],5)[0]:
    data=os.read(fd,4096)
    if not data:break
    out+=data
    if b'[cancel]' in out and confirm:
     os.write(fd,confirm.encode()+b'\n');confirm=None
   os.close(fd);code=os.waitstatus_to_exitcode(os.waitpid(pid,0)[1])
  else:
   p=subprocess.run(args,env=env,capture_output=True,stdin=subprocess.DEVNULL);code=p.returncode;out=p.stdout+p.stderr
  print(cmd,code,out[:280].decode().strip())
  assert code==rc if rc!= -1 else code!=0
  return out
 run('identity-init');run('session-add abc sample')
 q='quota-wait abc';p='quota-wait-pause abc run1'
 assert b'absent' in run(q)
 a=dict(identity='local',chat='abc',run='run1',profile='fake',exiting=False,quota=dict(route='PRIVATE',automatic=True,checkAt=123.5,blocked=[],attempts=0,known=[],retryDepth=0,lookupUnavailable=False))
 def seed(x):f.write_text(json.dumps(x));return f.read_bytes()
 a['quota']['route']='a'*64
 a['run']='b'*64
 p='quota-wait-pause abc '+a['run']
 for invalid in [a,dict(a,chat='other'),dict(a,identity='other'),dict(a,exiting=True),dict(a,quota={}),dict(a,run='run1')]:
  raw=seed(invalid)
  run(q,69)
  run(p,69,'pause')
  assert f.read_bytes()==raw
  with (d/'desktop.lock').open('rb') as lock:
   fcntl.flock(lock,fcntl.LOCK_EX)
   run(p,69,'pause')
   assert f.read_bytes()==raw
 print('PASS forged, wrong identity/chat, ordinary exit, incomplete, short run, locked and offline unchanged')
