from pathlib import Path
import hashlib,json,os,pty,select,subprocess,sys,tempfile,threading,time
from http.server import BaseHTTPRequestHandler
sys.path.insert(0,str(Path('tests').resolve()))
from desktop_live_goal_permissions import SDK,seed,ModelServer,wire
r=Path('reports/q23/quota/mac3').resolve()
from os import getuid
from pwd import getpwuid
app=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS")
host=r/'mac3host'
cli=app/'dunlin'
lead=r.parent.parent/'lead'
assert (lead/'mac3.ready').exists() and (lead/'sdk5.ready').exists()
lib=Path('build/q23-e/libdunlin-test.dylib').resolve()
def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()
files=[lib,host,cli,app/'Dunlin Copilot',app/'Dunlin Copilot.debug.dylib']
before={str(f):digest(f) for f in files}
print(json.dumps(before,indent=2))
for file in [lib,host,cli]:print(hashlib.sha256(file.read_bytes()).hexdigest(),file,flush=True)
with_tool='tool' in sys.argv[2:]
class Peer(BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  req=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
  assert not self.headers.get('Authorization') and req['model']=='fixture'
  prompts=sum(m['role']=='user' and 'restart fixture' in str(m['content']) for m in req['messages'])
  assert prompts==1
  self.server.calls.append(req['model'])
  phase=len(self.server.calls)-int(with_tool)
  if with_tool and phase==0:
   assert any(t['function']['name']=='read_file' for t in req['tools'])
   call=dict(id='quota-read',type='function',function=dict(name='read_file',arguments='{"path":"owned.txt"}'))
   if req.get('stream'):
    call['index']=0
    data=b'data: '+wire(dict(choices=[dict(index=0,delta=dict(tool_calls=[call]),finish_reason='tool_calls')]))+b'\n\ndata: [DONE]\n\n'
   else:
    data=wire(dict(choices=[dict(index=0,message=dict(role='assistant',content=None,tool_calls=[call]),finish_reason='tool_calls')]))
   self.send_response(200)
   self.send_header('Content-Type','text/event-stream' if req.get('stream') else 'application/json')
   self.send_header('Content-Length',str(len(data)))
   self.end_headers();self.wfile.write(data);return
  if with_tool:
   results=[m for m in req['messages'] if m['role']=='tool']
   print('tool observations',phase,len(results),'original marker present','FIRST_READ' in str(results))
   assert len(results)==1 and 'FIRST_READ' in str(results) and 'SECOND_READ' not in str(results)
  data=wire(dict(error=dict(code='insufficient_quota')))
  if phase>1:
   answer=dict(role='assistant',content='settled')
   if req.get('stream'):
    data=b'data: '+wire(dict(choices=[dict(index=0,delta=answer,finish_reason='stop')]))+b'\n\ndata: [DONE]\n\n'
   else:data=wire(dict(choices=[dict(index=0,message=answer,finish_reason='stop')]))
  self.send_response(429 if phase==1 else 200)
  self.send_header('Retry-After','2')
  self.send_header('Content-Type','text/event-stream' if phase>1 and req.get('stream') else 'application/json')
  self.send_header('Content-Length',str(len(data)))
  self.end_headers();self.wfile.write(data)
def wait(file,proc):
 for _ in range(500):
  if file.exists():return
  if proc.poll()!=None:break
  time.sleep(.05)
 raise AssertionError((file,proc.poll()))
with tempfile.TemporaryDirectory(dir=r) as t, ModelServer(('127.0.0.1',0),Peer) as peer:
 env=dict(HOME=t,CFFIXED_USER_HOME=t,TMPDIR=t,XDG_CONFIG_HOME=t,PATH='/usr/bin:/bin')
 os.environ.clear();os.environ.update(env)
 sdk=SDK(lib)
 root=Path(t)
 state,d=seed(sdk,root,dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1'),True)
 owned=root/'work/owned.txt'
 if with_tool:owned.write_text('FIRST_READ')
 peer.calls=[]
 threading.Thread(target=peer.serve_forever,daemon=True).start()
 base=[str(cli),'--desktop-data',str(state),'--identity','local']
 def run(cmd,rc=0,confirm=None,before_confirm=None):
  args=base+cmd.split()
  if confirm:
   pid,fd=pty.fork()
   if not pid:os.execve(args[0],args,env)
   out=b''
   while select.select([fd],[],[],5)[0]:
    data=os.read(fd,4096)
    if not data:break
    out+=data
    if confirm and (b'Type pause to confirm [cancel]' in out or b'Type retry to confirm [cancel]' in out):
     # 只响应本机夹具的命令确认，绝不响应模型工具审批。
     if confirm!='no':assert ('Type '+confirm+' to confirm [cancel]').encode() in out
     if before_confirm:before_confirm()
     os.write(fd,confirm.encode()+b'\n');confirm=None
   os.close(fd);code=os.waitstatus_to_exitcode(os.waitpid(pid,0)[1])
  else:
   p=subprocess.run(args,env=env,capture_output=True,stdin=subprocess.DEVNULL);code=p.returncode;out=p.stdout+p.stderr
  print(cmd,code,out.decode().strip())
  assert code==rc if rc!= -1 else code>0
  return out
 q='quota-wait goal-fixture'
 for mode in ['seed','reopen']:
  ready=d/'ready';finish=d/'finish';observed=d/'observed'
  for path in (ready,finish,observed):path.unlink(missing_ok=True)
  proc=subprocess.Popen([str(host),mode,'--data-dir',str(state)],env=env,cwd=t)
  try:
   wait(ready,proc);time.sleep(.5)
   f,=d.glob('restart-*.json')
   raw=f.read_bytes();a=json.loads(raw)
   print('mode',mode,'ticket',a,flush=True)
   p='quota-wait-pause goal-fixture '+a['run']
   if mode=='seed':
    if sys.argv[1]=='offline':break
    query=json.loads(run(q))
    assert query['automatic'] and query['status']=='saved' and f.read_bytes()==raw
    assert query['run']==a['run'] and query['checkAt']==a['quota']['checkAt']
    assert not {'route','pauseReceipt','profile','blocked','known'}.intersection(query)
    initial=a
    run(p,64);run(p,1,'no')
    run(p[:-1]+('1' if p[-1]=='0' else '0'),69,'pause')
    original=base[-1];base[-1]='other'
    run(p,69,'pause');base[-1]=original
    assert f.read_bytes()==raw
    if sys.argv[1]=='race':
     def clear_wait():
      (d/'guiPause').touch()
      for _ in range(60):
       if not f.exists():return
       time.sleep(.05)
      raise AssertionError('GUI did not remove wait')
     run(p,69,'pause',clear_wait)
     assert not f.exists() and b'absent' in run(q)
     print('PASS GUI removed wait before CLI confirmation; no resurrection')
     break
    import socket
    address=json.loads((d/'command-server.json').read_bytes())['socket']
    for change in [dict(epoch=9999),dict(identity='other'),dict(snapshot='0'*64),dict(run='f'*64),dict(chat='missing'),dict(extra=True),dict(action='resume'),dict(snapshot='XYZ'),dict(id='abc')]:
     args=dict(id='a'*32,chat='goal-fixture',action='quotaPause',run=a['run'],identity='local',epoch=1,snapshot=hashlib.sha256(raw).hexdigest())
     args.update(change)
     with socket.socket(socket.AF_UNIX) as client:
      client.settimeout(3);client.connect(address)
      client.sendall(wire(dict(jsonrpc='2.0',method='dunlin/command/quota.pause',id=1,params=args))+b'\n')
      result=json.loads(client.makefile('rb').readline())['result']
     print('invalid control',change,result)
     assert result['ok']==(not any(k in change for k in ('action','id','extra')) and change.get('snapshot')!='XYZ')
     time.sleep(.45);assert f.read_bytes()==raw and not observed.exists()
    assert b'paused' in run(p,0,'pause')
   wait(observed,proc)
   saved=json.loads(f.read_bytes());print('persisted',saved)
   assert saved['run']==a['run'] and saved['quota']['automatic']==False and len(saved['quota']['pauseReceipt'])==32
   # Codable 的集合顺序不固定。除自动标记和本次回执之外，暂停不能改变路线、时限或阻塞窗口。
   def unchanged(ticket):
    result=json.loads(json.dumps(ticket))
    quota=result['quota']
    quota.pop('pauseReceipt',None)
    quota.pop('automatic')
    for key in ('blocked','known'):quota[key]=sorted(quota[key])
    return result
   assert unchanged(initial)==unchanged(saved)
   if mode=='seed':receipt=saved['quota']['pauseReceipt']
   assert saved['quota']['pauseReceipt']==receipt
   status=json.loads(run(q))
   assert status['status']=='paused' and status['automatic']==False and status['run']==initial['run']
   assert not {'route','pauseReceipt','profile','blocked','known'}.intersection(status)
   print('PASS preserved route, windows, deadline and receipt; public query excludes private fields',mode)
   raw=f.read_bytes();run(p,69,'pause');assert f.read_bytes()==raw
   if mode=='reopen':
    (d/'guiPause').touch()
    for _ in range(60):
     if not f.exists():break
     time.sleep(.05)
    assert not f.exists() and b'absent' in run(q)
    print('GUI pauseQuotaWait cleared paused ticket')
  finally:
   finish.touch();assert proc.wait(timeout=25)==0
 if sys.argv[1]=='offline':
  assert b'saved' in run(q)
  # 写者已退出。确认提示出现后，分别模拟原位变化和原子替换。
  for replace in [False,True]:
   changed=raw+b' '
   def alter():
    if replace:
     tmp=d/'changed'
     tmp.write_bytes(changed);tmp.replace(f)
    else:f.write_bytes(changed)
   run(p,69,'pause',alter)
   assert f.read_bytes()==changed
   print('PASS stale confirmation kept replacement',replace)
   f.write_bytes(raw)
  # 同一有效票据被链接时不能查询或移除其他文件。
  backup=d/'original'
  f.rename(backup);f.symlink_to(backup)
  run(q,69);run(p,69,'pause')
  assert f.is_symlink() and backup.read_bytes()==raw
  f.unlink();os.link(backup,f)
  run(q,69);run(p,69,'pause')
  assert f.read_bytes()==backup.read_bytes()==raw
  backup.unlink()
  print('PASS symlink and multiple hard links refused')
  assert b'paused' in run(p,0,'pause') and not f.exists()
  assert b'absent' in run(q)
 assert peer.calls==['fixture']*(1+int(with_tool))
 print('before explicit retry',peer.calls)
 if 'retry' in sys.argv[2:]:
  # 仅合成回环模型，脚本不响应任何工具审批。
  assert cli==app/'dunlin' and peer.server_address[0]=='127.0.0.1'
  if with_tool:
   owned.write_text('SECOND_READ')
   items=json.loads(run('history-tools goal-fixture'))['items']
   assert len(items)==1 and items[0]['stage']=='committed'
  cmd='--terminal-approval --revision 1 recovery-retry goal-fixture '+a['run']
  run(cmd[:-1]+('0' if cmd[-1]!='0' else '1'),-1,'no')
  run(cmd, -1,'no')
  assert peer.calls==['fixture']*(1+int(with_tool))
  out=run(cmd,0,'retry')
  print('explicit local retry complete',len(peer.calls))
  run(cmd,-1,'no')
  assert len(peer.calls)==2+int(with_tool)
  if with_tool:
   assert json.loads(run('history-tools goal-fixture'))['items']==items
   assert owned.read_text()=='SECOND_READ'
   print('PASS one committed read retained after retry, no replay')
 peer.shutdown()
 print('local requests',peer.calls)
 assert before=={str(f):digest(f) for f in files}
 print('PASS stable inputs, single prompt per request')
