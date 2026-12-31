"""经签名命令检查配置。只保留脱敏摘要，不读取或写入凭据文件。"""
import collections,hashlib,json,os,re,subprocess,sys,time
from pathlib import Path

app=Path(sys.argv[1]).resolve(strict=True)
cli=app/'Contents/MacOS/dunlin'
folder=Path.home()/'Library/Application Support/Dunlin C'
assert sys.platform=='darwin' and app.parent.name=='Debug' and folder.is_dir()
assert not app.is_symlink() and app.name=='Dunlin Copilot.app'
def emit(**kw):
 print(json.dumps(kw,ensure_ascii=False),flush=True)
def call(*args,required=True,timeout=32):
 p=subprocess.run([cli,'--desktop-data',str(folder),'--json',*args],stdout=subprocess.PIPE,stderr=subprocess.PIPE,stdin=subprocess.DEVNULL,timeout=timeout)
 try:d=json.loads(p.stdout)
 except ValueError:d={}
 if p.returncode:
  known=['test failed','protocol','unexpected','no text','service','timeout','test invalid','refused','429','404','402','account session not current','system key store unavailable','configuration changed','busy','provider unavailable','requires','authentication','account unavailable','account_selection_changed','credential unavailable','credential invalid','saved credential','provider rejected','401','403','429','timeout','unreachable','connection','unavailable','expired','locked','no usage','rate limit','invalid','sign in','not found','approval','credential check','denied','quota','model','http','offline','disabled','inactive','unauthorized','not configured','network']
  msg=(str(d.get('text',''))+' '+p.stderr.decode(errors='replace')).lower()
  emit(code=p.returncode,reason=[s for s in known if s in msg])
  if required:raise SystemExit(1)
  return None
 return d
def digest(b):return hashlib.sha256(b).hexdigest()
def catalog_terminal(target,kind):
 import fcntl,pty,termios,select
 assert kind in ('kimi','deepseek') and target[0]=='--identity'
 master,slave=pty.openpty()
 def foreground():
  os.setsid()
  fcntl.ioctl(0,termios.TIOCSCTTY,0)
 try:
  with subprocess.Popen([cli,'--desktop-data',str(folder),'--json',*target,'account-models',kind],
       stdin=slave,stderr=slave,stdout=subprocess.PIPE,preexec_fn=foreground) as p:
   screen=b''
   prompt=b'Type refresh to confirm, or Enter to decline: '
   deadline=time.monotonic()+10
   while not screen.endswith(prompt):
    if time.monotonic()>=deadline or len(screen)>2048 or p.poll() is not None:
     if p.poll() is None:os.write(master,b'\n')
     raise RuntimeError('未收到预期的官方目录刷新提示')
    if select.select([master],[],[],.3)[0]:screen+=os.read(master,2048)
   # 仅接受当前身份和目标供应商的目录刷新提示。绝不处理登录、登出或工具调用。
   lines=screen.splitlines()
   if (len(lines)!=3 or not lines[0].startswith(('Identity '+target[1]+', official '+kind+' account (').encode())
      or lines[1]!=b'Contact the account catalog and renew expiring access if needed.'):
    os.write(master,b'\n')
    raise RuntimeError('目标或操作已变化')
   emit(foreground=True,operation='refresh',provider=kind)
   assert os.write(master,b'refresh\n')==8
   # macOS 退出前会排干终端输出。不持续读终端而只等 JSON 管道会使父子进程相互等待。
   raw=bytearray()
   until=time.monotonic()+75
   out=p.stdout.fileno()
   while p.poll() is None:
    if time.monotonic()>until:
     os.write(master,b'\n')
     os.close(master)
     master=-1
     raise TimeoutError('目录刷新观察期限已过，未重试')
    ready=select.select([master,out],[],[],.08)[0]
    if master in ready:os.read(master,4096)
    if out in ready:raw.extend(os.read(out,65536))
    assert len(raw)<4*1024*1024
   raw.extend(p.stdout.read())
   emit(exit_code=p.returncode,terminal_drained=True)
   data=json.loads(raw)
   if p.returncode:
    msg=str(data.get('text','')).lower()
    emit(code=p.returncode,reason=[x for x in ('cancel','expired','disabled','login','revoked','failed','timeout','unauthorized','unavailable','storage','account','model','refresh','rejected','unsupported','declined') if x in msg])
    raise SystemExit(1)
   return data
 finally:
  if master>=0:os.close(master)
  os.close(slave)
def inventory():
 current=call('identity-current')['identity']
 target=['--identity',current]
 inv=call(*target,'providers')
 prefs=call(*target,'profile-default',required=False) or {}
 active=prefs.get("defaultProfileID")
 return target,inv,active
def family(s):
 s=s.lower()
 return next((x for x in ('deepseek','kimi','qwen','glm','claude','gpt','gemini','minimax','ollama','doubao','mimo','moonshot','grok','local','llama','gemma','seed') if x in s),'custom')
def describe():
 target,inv,active=inventory()
 routes={x['id']:x for x in inv['providers']}
 models=inv['models']
 emit(cli=digest(cli.read_bytes()),profiles=len(models),providers=len(routes),cfg_revision=inv['revision'],default_set=bool(active),default_visible=any(m['id']==active for m in models))
 for i,m in enumerate(models):
  p=routes.get(m.get('providerID'))
  auth=(p or {}).get('authentication','standalone')
  emit(index=i,default=active==m['id'],family=family(m['model']),auth=auth if auth in ('auto','none','bearer','deepseek-account','chatgpt-account','kimi-account','standalone') else 'other',protocol=m['protocolName'] if m['protocolName'] in ('chat','responses','anthropic','ollama') else 'other',provider=list(routes).index(p['id']) if p else None)
 return target,inv,active
if __name__=='__main__':
 target,inv,active=inventory() if len(sys.argv)>2 else describe()
 if len(sys.argv)>2:
  mode=sys.argv[2]
  if mode=='state':
   for kind in ('kimi','deepseek'):
    for op in ('account-status','account-available'):
     obj=call(*target,op,kind,required=False)
     if not obj:continue
     emit(kind=kind,op=op,flags={k:v for k,v in obj.items() if type(v) is bool})
   assert inventory()==(target,inv,active)
   raise SystemExit(0)
  assert mode in ('check','test','renew','usage','catalog')
  profiles=inv['models']
  if len(sys.argv)>3:
   assert sys.argv[3] in ('kimi','deepseek')
   route=next(p for p in inv['providers'] if p.get('authentication')==sys.argv[3]+'-account')
   selected=next(m for m in profiles if m.get('providerID')==route['id'])
  else:selected=next(m for m in profiles if m['id']==active)
  provider=next(x for x in inv['providers'] if x['id']==selected['providerID'])
  if provider['authentication'] not in ('kimi-account','deepseek-account'):
   raise SystemExit('当前路线不在授权实测范围')
  args=[*target,'--revision',str(inv['revision'])]
  if mode=='renew':
   assert provider['authentication']=='kimi-account'
   assert selected['id']==active or len(sys.argv)>3
   assert call(*target,'account-available',provider['authentication'].split('-')[0])['signedIn']
  check=call(*args,'provider-check',provider['id'],required=mode not in ('usage','renew','catalog')) or {}
  emit(status=check.get('credential'),route=provider['authentication'],revision=inv['revision'])
  assert mode in ('renew','usage','catalog') or check['credential']=='available'
  if mode=='catalog':
   before=time.monotonic()
   data=catalog_terminal(target,provider['authentication'].split('-')[0])
   assert isinstance(data['models'],list) and data['models']
   emit(elapsed=round(time.monotonic()-before,3),catalog_count=len(data['models']))
  if mode=='usage':
   before=time.monotonic()
   data=call(*args,'provider-usage',provider['id'],timeout=70)['usage']
   for k in ('balances','windows'):assert isinstance(data[k],list)
   assert data['balances'] or data['windows']
   emit(elapsed=round(time.monotonic()-before,3),balances=len(data['balances']),windows=len(data['windows']))
  if mode in ('test','renew'):
   before=time.monotonic()
   info=call(*args,'provider-test',provider['id'],selected['model'],timeout=160)
   emit(result=info.get('status')=='passed',http=info.get('httpStatus'),elapsed=round(time.monotonic()-before,3))
   assert info['status']=='passed'
  assert call(*args,'provider-check',provider['id'])['credential']=='available'
  assert inventory()==(target,inv,active)
  emit(configuration_unchanged=True)
