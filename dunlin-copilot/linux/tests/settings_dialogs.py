#!/usr/bin/env python3
"""Owned X11 actual app/dialogs. Inspect WM_TRANSIENT_FOR; no real vault or account."""
import ctypes as C,json,os,re,subprocess,sys,tempfile,time
import ctypes.util
from pathlib import Path
import pyatspi
from native_backend import walk,visible,wait_for
l=C.CDLL(str(Path(sys.argv[2]).resolve()))
for n,a,r in [('dc_identity_open',[C.c_char_p],C.c_void_p),('dc_identity_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_identity_close',[C.c_void_p],None),('dc_open',[C.c_char_p],C.c_void_p),('dc_workspace_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_close',[C.c_void_p],None),('dc_free',[C.c_void_p],None)]:
 f=getattr(l,n);f.argtypes=a;f.restype=r

def decode(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:l.dc_free(raw)

def xid(title):
 text=subprocess.check_output(['xwininfo','-root','-tree'],universal_newlines=True)
 for line in text.splitlines():
  if '"'+title+'":' in line:
   m=re.match(r'\s*(0x[0-9a-fA-F]+)',line)
   if m:return int(m.group(1),16)
 raise AssertionError('Missing owned X window '+title)

def optional_xid(title):
 try:return xid(title)
 except AssertionError:return None

def cancel_owned_window(wid,pid):
 prop=subprocess.check_output(['xprop','-id',hex(wid),'_NET_WM_PID'],universal_newlines=True)
 assert int(prop.rsplit('=',1)[1].strip())==pid,prop
 x=C.CDLL(C.util.find_library('X11'));t=C.CDLL(C.util.find_library('Xtst'))
 x.XOpenDisplay.argtypes=[C.c_char_p];x.XOpenDisplay.restype=C.c_void_p
 x.XSetInputFocus.argtypes=[C.c_void_p,C.c_ulong,C.c_int,C.c_ulong];x.XFlush.argtypes=[C.c_void_p];x.XCloseDisplay.argtypes=[C.c_void_p]
 x.XStringToKeysym.argtypes=[C.c_char_p];x.XStringToKeysym.restype=C.c_ulong
 x.XKeysymToKeycode.argtypes=[C.c_void_p,C.c_ulong];x.XKeysymToKeycode.restype=C.c_uint
 t.XTestFakeKeyEvent.argtypes=[C.c_void_p,C.c_uint,C.c_int,C.c_ulong]
 display=x.XOpenDisplay(None);assert display
 try:
  x.XSetInputFocus(display,wid,2,0);x.XFlush(display);key=x.XKeysymToKeycode(display,x.XStringToKeysym(b'Escape'));assert key
  t.XTestFakeKeyEvent(display,key,1,0);x.XFlush(display);time.sleep(.05);t.XTestFakeKeyEvent(display,key,0,0);x.XFlush(display)
 finally:x.XCloseDisplay(display)

with tempfile.TemporaryDirectory(prefix='dunlin-settings-window-') as tmp:
 root=Path(tmp);data=root/'state';data.mkdir(mode=0o700)
 cat=l.dc_identity_open(str(data).encode());ids=decode(l.dc_identity_request(cat,b'{"op":"list"}'));identity=next(x['directory'] for x in ids['data'] if x['selected']);l.dc_identity_close(cat)
 h=l.dc_open(identity.encode());assert h
 provider=dict(id='owned-provider',name='Owned provider',endpoint='http://127.0.0.1:9/v1',protocolName='chat',authentication='none')
 result=decode(l.dc_workspace_request(h,json.dumps(dict(op='config.save',revision=0,providers=[provider],models=[])).encode()));assert result['ok'];l.dc_close(h)
 env=dict(os.environ,HOME=tmp,XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',XDG_DATA_HOME=tmp+'/data',LC_ALL='C.UTF-8',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge')
 p=subprocess.Popen([str(Path(sys.argv[1]).resolve()),'--data-dir',str(data)],env=env)
 try:
  app=wait_for(lambda:next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==p.pid),None),p,'owned application')
  def click(name,within=None):
   def find():
    for n in walk(within or app):
     if n.name==name and visible(n):
      try:
       if n.queryAction().nActions:return n
      except NotImplementedError:pass
   n=wait_for(find,p,name);n.clearCache();print('CLICK',name,n.getRoleName(),n.getState().contains(pyatspi.STATE_SENSITIVE),flush=True);assert n.queryAction().doAction(0);time.sleep(.2)
  def window(title):
   return next((n for n in app if n.name==title and visible(n)),None)
  click('新聊天');click('设置…');wait_for(lambda:window('Dunlin Copilot 设置'),p,'settings window');settings=xid('Dunlin Copilot 设置')
  cases=[(['服务商'],'添加服务商','添加服务商','取消'),(['模型'],'在此服务商下手动添加模型…','添加模型','取消'),(['导入配置'],'导入本地配置…','导入本地模型配置','取消'),(['MCP 工具'],'配置 MCP 工具服务器…','MCP 工具','关闭'),(['记忆与知识库'],'添加描述对象','添加描述对象','取消'),([], '添加候选','保存记忆候选','取消'),(['权限与数据'],'从备份恢复…','从 JSON 恢复聊天正文','取消'),(['插件'],'从本地目录导入…','选择本地扩展目录','取消'),(['商店与来源'],'添加签名商店…','目录名称','取消'),(['授权记录'],'关联远端账号…','关联远端账号','取消')]
  for routes,button,title,cancel in cases:
   for route in routes:click(route)
   click(button);wid=wait_for(lambda:optional_xid(title),p,title)
   prop=subprocess.check_output(['xprop','-id',hex(wid),'WM_TRANSIENT_FOR'],universal_newlines=True);parent=re.findall(r'0x[0-9a-fA-F]+',prop);assert parent and int(parent[-1],16)==settings,(title,prop,hex(settings))
   cancel_owned_window(wid,p.pid);wait_for(lambda:True if optional_xid(title) is None else None,p,'closed '+title);time.sleep(.2)
   print('PASS actual settings dialog owner/cancel:',title)
  # Closing settings and navigating back to chat still works after every cancel.
  click('新聊天');wait_for(lambda:next((n for n in walk(app) if n.name=='发送' and visible(n)),None),p,'chat recovery')
  assert p.poll() is None
  print('PASS ten actual native app dialogs use settings owner; cancel recovers navigation; no account login or effect approval')
 except Exception:
  print('OWNED APP WINDOWS',[(n.name,n.getRoleName()) for n in app],flush=True)
  print(subprocess.check_output(['xwininfo','-root','-tree'],universal_newlines=True),flush=True)
  raise
 finally:
  p.terminate()
  try:p.wait(timeout=5)
  except subprocess.TimeoutExpired:p.kill();p.wait()

 h=l.dc_open(identity.encode());assert h
 try:
  after=decode(l.dc_workspace_request(h,b'{"op":"config.list"}'));assert after['ok'] and after['data']==result['data']
 finally:l.dc_close(h)
 print('PASS cancelled dialogs preserve provider/model registry exactly')
