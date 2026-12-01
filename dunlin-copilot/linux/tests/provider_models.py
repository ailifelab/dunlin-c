#!/usr/bin/env python3
"""Actual isolated GTK inventory selection/picker with owned C state and HTTP."""
import ctypes as C,json,os,pathlib,subprocess,sys,tempfile,threading,http.server,socketserver,time
import pyatspi
from native_backend import walk,visible,wait_for
library=str(pathlib.Path(sys.argv[2]).resolve());l=C.CDLL(library)
for n,a,r in [('dc_identity_open',[C.c_char_p],C.c_void_p),('dc_identity_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_identity_close',[C.c_void_p],None),('dc_open',[C.c_char_p],C.c_void_p),('dc_workspace_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_read_view',[C.c_char_p,C.c_char_p],C.c_void_p),('dc_close',[C.c_void_p],None),('dc_free',[C.c_void_p],None)]:f=getattr(l,n);f.argtypes=a;f.restype=r
def decode(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:l.dc_free(raw)
class Server(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_GET(self):
  data=json.dumps(dict(data=[dict(id='adjustable',name='Adjustable fixture',reasoning_capabilities=['levels']),dict(id='default',name='Default fixture'),dict(id='new',name='Discovered fixture')])).encode();self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
class ThreadServer(socketserver.ThreadingMixIn,http.server.HTTPServer):daemon_threads=True
server=ThreadServer(('127.0.0.1',0),Server);threading.Thread(target=server.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix='owned-gtk-provider-ui-') as tmp:
 root=pathlib.Path(tmp);data=root/'state';data.mkdir(mode=0o700);cat=l.dc_identity_open(str(data).encode());ids=decode(l.dc_identity_request(cat,b'{"op":"list"}'));identity=next(x['directory'] for x in ids['data'] if x['selected']);l.dc_identity_close(cat);h=l.dc_open(identity.encode());assert h
 provider=dict(id='owned-provider',name='Owned provider',endpoint='http://127.0.0.1:%d/v1'%server.server_port,protocolName='chat',authentication='none')
 models=[]
 for id in ['adjustable','default']:
  model=dict(id=id,name='Adjustable fixture' if id=='adjustable' else 'Default fixture',model=id,maxOutput=4096,providerID=provider['id'],**{k:provider[k] for k in ['endpoint','protocolName','authentication']})
  if id=='adjustable':model['reasoningCapabilities']=['levels']
  models.append(model)
 result=decode(l.dc_workspace_request(h,json.dumps(dict(op='config.save',revision=0,models=models,providers=[provider])).encode()));assert result['ok'];l.dc_close(h)
 env=dict(os.environ,HOME=tmp,XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',XDG_DATA_HOME=tmp+'/data',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge')
 p=subprocess.Popen([sys.argv[1],'--data-dir',str(data)],env=env)
 try:
  app=wait_for(lambda:next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==p.pid),None),p,'application')
  def find(name,role=None):return next((n for n in walk(app) if n.name==name and visible(n) and (role is None or n.getRoleName()==role)),None)
  def clickable(name):
   for node in walk(app):
    if node.name==name and visible(node):
     try:
      if node.queryAction().nActions:return node
     except NotImplementedError:pass
   return None
  def click(name):
   node=wait_for(lambda:clickable(name),p,name);assert node.queryAction().doAction(0)
  click('设置');click('选择模型')
  wait_for(lambda:find('Discovered fixture','check box'),p,'loaded public inventory')
  click('Discovered fixture');click('Default fixture');click('保存选择')
  wait_for(lambda:find('已保存。取消勾选只隐藏快捷入口，已有聊天保留。'),p,'saved choices')
  click('关闭');click('选择模型')
  node=wait_for(lambda:find('Discovered fixture','check box'),p,'reopened persisted choice');assert node.getState().contains(pyatspi.STATE_CHECKED)
  assert not find('Default fixture','check box').getState().contains(pyatspi.STATE_CHECKED)
  click('关闭');click('聊天')
  # This Xvfb belongs only to the fixture. Compare the actual header button
  # rendering before/after native focus, and verify trailing layout against tree.
  import gi
  gi.require_version('Gdk','3.0')
  from gi.repository import Gdk
  Gdk.init([])
  add=wait_for(lambda:find('新建项目','push button'),p,'sidebar add action')
  manage=wait_for(lambda:find('管理项目','push button'),p,'sidebar management action')
  rect=add.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)
  pyatspi.Registry.generateMouseEvent(800,700,'abs');time.sleep(.15)
  def shot(suffix):
   pix=Gdk.pixbuf_get_from_window(Gdk.get_default_root_window(),rect.x,rect.y,rect.width,rect.height);assert pix
   pix.savev(str(pathlib.Path(sys.argv[3]).with_name('sidebar-'+suffix+'.png')),'png',[],[])
   pixels=pix.get_pixels();stride=pix.get_rowstride();size=pix.get_width()*pix.get_n_channels()
   return b''.join(bytes(pixels[y*stride:y*stride+size]) for y in range(pix.get_height()))
  before=shot('idle')
  moved=pyatspi.Registry.generateMouseEvent(rect.x+rect.width//2,rect.y+rect.height//2,'abs');time.sleep(.15)
  pointer=Gdk.Display.get_default().get_default_seat().get_pointer().get_position()
  pathlib.Path(sys.argv[3]).with_name('pointer-diagnostic.json').write_text(json.dumps(dict(rect=[rect.x,rect.y,rect.width,rect.height],generated=moved,pointer=[pointer[1],pointer[2]]),indent=2)+'\n')
  hover=shot('hover');assert before!=hover,'pointer hover must reveal the actual hidden action'
  pyatspi.Registry.generateMouseEvent(800,700,'abs');time.sleep(.15);assert shot('exited')==before,'pointer exit must hide the action without layout shift'
  assert add.queryComponent().grabFocus();time.sleep(.15);after=shot('focus');assert before!=after,'focus must reveal the actual hidden action'
  trees=[n for n in walk(app) if n.getRoleName() in ['tree table','tree'] and visible(n)]
  assert trees,'sidebar tree missing';bounds=trees[0].queryComponent().getExtents(pyatspi.DESKTOP_COORDS);assert rect.x+rect.width <= bounds.x+bounds.width-8,(rect,bounds)
  click('切换模型…')
  model=wait_for(lambda:find('模型','combo box'),p,'model picker');effort=wait_for(lambda:find('思考强度','combo box'),p,'effort picker');assert effort.getState().contains(pyatspi.STATE_SENSITIVE)
  assert model.querySelection().selectChild(1)
  wait_for(lambda:True if not effort.getState().contains(pyatspi.STATE_SENSITIVE) else None,p,'unknown model default locked')
  assert model.querySelection().selectChild(0);wait_for(lambda:True if effort.getState().contains(pyatspi.STATE_SENSITIVE) else None,p,'adjustable effort restored')
  assert effort.querySelection().selectChild(3);click('使用模型')
  def settings():
   reply=decode(l.dc_read_view(identity.encode(),b'{"op":"config.list"}'));return reply.get('data') if reply.get('ok') else None
  registry=wait_for(lambda:settings() if next((m.get('reasoningEffort') for m in (settings() or {}).get('models',[]) if m['model']=='adjustable'),None)=='high' else None,p,'saved high effort')
  byid={m['model']:m for m in registry['models']};assert byid['default']['chatVisible'] is False and byid['new']['chatVisible'] is True and len(byid)==3
  pathlib.Path(sys.argv[3]).write_text(json.dumps(dict(configuration=registry,limits='Actual isolated GTK controls/C persistence/HTTP fixture. No live provider or user credential.'),indent=2)+'\n')
  print('PASS actual GTK sidebar pointer enter/exit, focus reveal and trailing inset; provider auto inventory, checkbox save/reopen without deletion, grouped picker and default-disabled/adjustable effort persistence')
 finally:
  p.terminate()
  try:p.wait(timeout=5)
  except subprocess.TimeoutExpired:p.kill();p.wait(timeout=3)
server.shutdown();server.server_close()
