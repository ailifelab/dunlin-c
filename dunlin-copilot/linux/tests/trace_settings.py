"""Actual isolated GTK trace configuration, durable readback, not just navigation."""
import ctypes as C,json,pathlib,sys,tempfile,os,subprocess
import pyatspi
from native_backend import walk,visible,wait_for
l=C.CDLL(sys.argv[2]);S=C.c_char_p;P=C.c_void_p
for n,a,r in [('dc_identity_open',[S],P),('dc_identity_request',[P,S],P),('dc_identity_close',[P],None),('dc_read_view',[S,S],P),('dc_free',[P],None)]:f=getattr(l,n);f.argtypes=a;f.restype=r

def val(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:l.dc_free(raw)
with tempfile.TemporaryDirectory(prefix='owned-trace-settings-') as tmp:
 root=pathlib.Path(tmp)/'state';root.mkdir(mode=0o700);catalog=l.dc_identity_open(str(root).encode());ids=val(l.dc_identity_request(catalog,b'{"op":"list"}'));directory=next(v['directory'] for v in ids['data'] if v['selected']);l.dc_identity_close(catalog)
 env=dict(os.environ,HOME=tmp,XDG_DATA_HOME=tmp+'/data',XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge');p=subprocess.Popen([sys.argv[1],'--data-dir',str(root)],env=env)
 try:
  app=wait_for(lambda:next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==p.pid),None),p,'owned app')
  def find(name,role=None):return next((n for n in walk(app) if n.name==name and visible(n) and (role is None or n.getRoleName()==role)),None)
  def click(name):
   n=wait_for(lambda:next((n for n in walk(app) if n.name==name and visible(n) and n.getRoleName() in ['push button','toggle button','check box']),None),p,name);assert n.queryAction().doAction(0)
  def status():return val(l.dc_read_view(directory.encode(),b'{"op":"trace.status"}'))['data']
  click('设置…');click('运行轨迹');wait_for(lambda:find('记录模型与工具运行轨迹'),p,'trace toggle');assert not find('创建任务')
  before=status();click('记录模型与工具运行轨迹');wait_for(lambda:True if status()['enabled']!=before['enabled'] else None,p,'durable enabled')
  before=status();click('保留脱敏后的输入与输出详情');wait_for(lambda:True if status()['capture']!=before['capture'] else None,p,'durable capture')
  spin=find('轨迹内容配额','spin button');assert spin;spin.queryValue().set_currentValue(8);click('应用');wait_for(lambda:True if status()['quota']==8*1048576 else None,p,'durable exact quota')
  click('通用');click('运行轨迹');wait_for(lambda:find('轨迹内容配额','spin button'),p,'reopened quota');assert int(find('轨迹内容配额','spin button').queryValue().currentValue)==8
  print('PASS installed GTK trace settings separate from Agent collaboration; recording/capture switches, exact8MiB quota and reopen persist through real C backend')
 finally:p.terminate();p.wait(timeout=8)
