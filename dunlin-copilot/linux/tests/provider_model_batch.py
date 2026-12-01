#!/usr/bin/env python3
"""Actual isolated GTK inventory selection/picker with owned C state and HTTP."""
import ctypes as C,json,os,pathlib,subprocess,sys,tempfile,threading,http.server,socketserver,time
import pyatspi
import gi
gi.require_version('Gdk','3.0')
from gi.repository import Gdk
Gdk.init([])
from native_backend import walk,visible,wait_for
library=str(pathlib.Path(sys.argv[2]).resolve());l=C.CDLL(library)
for n,a,r in [('dc_identity_open',[C.c_char_p],C.c_void_p),('dc_identity_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_identity_close',[C.c_void_p],None),('dc_open',[C.c_char_p],C.c_void_p),('dc_workspace_request',[C.c_void_p,C.c_char_p],C.c_void_p),('dc_read_view',[C.c_char_p,C.c_char_p],C.c_void_p),('dc_close',[C.c_void_p],None),('dc_free',[C.c_void_p],None)]:f=getattr(l,n);f.argtypes=a;f.restype=r
def decode(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:l.dc_free(raw)
class Server(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  self.rfile.read(int(self.headers.get('Content-Length','0')))
  data=('data: '+json.dumps(dict(id='owned-ui-reply',model='adjustable',choices=[dict(index=0,delta=dict(role='assistant',content='Ubuntu UI parity fixture reply\n\n**Markdown** render stays available.'),finish_reason=None)]))+'\n\ndata: '+json.dumps(dict(choices=[dict(index=0,delta={},finish_reason='stop')]))+'\n\ndata: [DONE]\n\n').encode();self.send_response(200);self.send_header('Content-Type','text/event-stream');self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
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
 result=decode(l.dc_workspace_request(h,json.dumps(dict(op='config.save',revision=0,models=models,providers=[provider])).encode()));assert result['ok']
 for number in [1,2]:
  folder=root/('project-'+str(number));folder.mkdir();project=decode(l.dc_workspace_request(h,json.dumps(dict(op='projects.create',id='ui-project-'+str(number),name='界面验收项目 '+str(number),path=str(folder),model='adjustable',instructions='',policy='ask',context=[])).encode()));assert project['ok']
 l.dc_close(h)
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
  def click(name,role=None):
   node=wait_for(lambda:find(name,role) if role else clickable(name),p,name);assert node.queryAction().doAction(0)
  def fullshot(name):
   root_window=Gdk.get_default_root_window();frame=next(n for n in app if n.name=='Dunlin Copilot');bounds=frame.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);pix=Gdk.pixbuf_get_from_window(root_window,max(0,bounds.x),max(0,bounds.y),min(bounds.width,root_window.get_width()-max(0,bounds.x)),min(bounds.height,root_window.get_height()-max(0,bounds.y)));assert pix;pix.savev(str(pathlib.Path(sys.argv[3]).with_name(name+'.png')),'png',[],[])
  click('项目');wait_for(lambda:find('界面验收项目 1','push button'),p,'project card');fullshot('projects-index')
  query=wait_for(lambda:find('搜索项目名称或路径','text'),p,'project search');query.queryEditableText().setTextContents('project-1')
  wait_for(lambda:True if find('界面验收项目 1','push button') and not find('界面验收项目 2','push button') else None,p,'project name/path filter')
  query.queryEditableText().setTextContents('');wait_for(lambda:find('界面验收项目 2','push button'),p,'clear project filter');click('界面验收项目 1','push button');wait_for(lambda:find('新建项目对话','push button'),p,'project home');fullshot('project-home')
  click('新聊天')
  click('设置…');click('模型');assert not find('选择模型','push button');group=wait_for(lambda:find('Configuration provider','combo box'),p,'model group');assert group.querySelection().selectChild(2);click('刷新模型列表')
  wait_for(lambda:find('Discovered fixture','check box'),p,'loaded public inventory')
  click('Discovered fixture');click('Default fixture');click('保存选择')
  wait_for(lambda:find('已保存。取消勾选只隐藏快捷入口，已有聊天保留。'),p,'saved choices')
  click('通用');click('模型')
  node=wait_for(lambda:find('Discovered fixture','check box'),p,'reopened persisted choice');assert node.getState().contains(pyatspi.STATE_CHECKED)
  assert not find('Default fixture','check box').getState().contains(pyatspi.STATE_CHECKED)
  click('批量设置已勾选模型…')
  click('\u4fee\u6539\u6700\u5927\u8f93\u51fa')
  spin=wait_for(lambda:find('\u6279\u91cf\u6700\u5927\u8f93\u51fa','spin button'),p,'batch output');spin.queryValue().currentValue=2048
  click('\u4fee\u6539\u601d\u8003\u5f3a\u5ea6')
  effort=wait_for(lambda:find('\u6279\u91cf\u601d\u8003\u5f3a\u5ea6','combo box'),p,'batch effort');assert effort.querySelection().selectChild(4)
  def config_snapshot():
   reply=decode(l.dc_read_view(identity.encode(),b'{"op":"config.list"}'));assert reply['ok'];return reply['data']
  before=config_snapshot();click('\u4fdd\u5b58');time.sleep(.2)
  assert config_snapshot()==before,'Unsupported batch partially saved models'
  assert find('\u6279\u91cf\u8bbe\u7f6e\u6a21\u578b\u53c2\u6570','dialog'),'Invalid batch did not keep editable form'
  click('\u4fee\u6539\u601d\u8003\u5f3a\u5ea6');click('\u4fdd\u5b58')
  changed=wait_for(lambda:config_snapshot() if next(m for m in config_snapshot()['models'] if m['model']=='new')['maxOutput']==2048 else None,p,'atomic batch saved')
  assert next(m for m in changed['models'] if m['model']=='adjustable')['maxOutput']==2048
  assert next(m for m in changed['models'] if m['model']=='default')['maxOutput']==4096
  assert [m.get('chatVisible') for m in changed['models']]==[m.get('chatVisible') for m in before['models']]
  
  click('新聊天')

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
   # Compare the visible foreground, not 1/255 GTK gradient repaint rounding.
   # The contract is hidden icons and unchanged geometry, not bit-identical
   # background rasterization after an independently clipped redraw.
   channels=pix.get_n_channels();mask=[]
   for y in range(pix.get_height()):
    edge=pixels[y*stride:y*stride+3]
    for x in range(pix.get_width()):
     rgb=pixels[y*stride+x*channels:y*stride+x*channels+3]
     mask.append(max(abs(int(rgb[k])-int(edge[k])) for k in range(3))>32)
   return tuple(mask)
  before=shot('idle');initial_rect=tuple(rect)
  moved=pyatspi.Registry.generateMouseEvent(rect.x+rect.width//2,rect.y+rect.height//2,'abs');time.sleep(.15)
  pointer=Gdk.Display.get_default().get_default_seat().get_pointer().get_position()
  pathlib.Path(sys.argv[3]).with_name('pointer-diagnostic.json').write_text(json.dumps(dict(rect=[rect.x,rect.y,rect.width,rect.height],generated=moved,pointer=[pointer[1],pointer[2]]),indent=2)+'\n')
  hover=shot('hover');assert before!=hover,'pointer hover must reveal the actual hidden action'
  pyatspi.Registry.generateMouseEvent(800,700,'abs');time.sleep(.15);assert shot('exited')==before,'pointer exit must hide the action';assert tuple(add.queryComponent().getExtents(pyatspi.DESKTOP_COORDS))==initial_rect,'hover changed action geometry'
  assert add.queryComponent().grabFocus();time.sleep(.15);after=shot('focus');assert before!=after,'focus must reveal the actual hidden action'
  trees=[n for n in walk(app) if n.getRoleName() in ['tree table','tree'] and visible(n)]
  assert trees,'sidebar tree missing';bounds=trees[0].queryComponent().getExtents(pyatspi.DESKTOP_COORDS);assert rect.x+rect.width <= bounds.x+bounds.width-8,(rect,bounds)
  main=next(n for n in app if n.name=='Dunlin Copilot');frame=main.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);assert bounds.x==frame.x,'Sidebar must start at the window edge, without implicit GtkBox expansion gaps';assert bounds.x+bounds.width<=frame.x+246,(frame,bounds)
  click('切换模型…')
  model=wait_for(lambda:find('模型','list box'),p,'model picker');effort=wait_for(lambda:find('思考强度','list box'),p,'effort picker');assert effort.getState().contains(pyatspi.STATE_SENSITIVE);time.sleep(.2);fullshot('model-picker')
  assert model.querySelection().selectChild(1)
  wait_for(lambda:True if not effort.getState().contains(pyatspi.STATE_SENSITIVE) else None,p,'unknown model default locked')
  assert model.querySelection().selectChild(0);wait_for(lambda:True if effort.getState().contains(pyatspi.STATE_SENSITIVE) else None,p,'adjustable effort restored')
  assert effort.querySelection().selectChild(3);click('使用模型')
  def settings():
   reply=decode(l.dc_read_view(identity.encode(),b'{"op":"config.list"}'));return reply.get('data') if reply.get('ok') else None
  registry=wait_for(lambda:settings() if next((m.get('reasoningEffort') for m in (settings() or {}).get('models',[]) if m['model']=='adjustable'),None)=='high' else None,p,'saved high effort')
  byid={m['model']:m for m in registry['models']};assert byid['default']['chatVisible'] is False and byid['new']['chatVisible'] is True and len(byid)==3
  click('确认切换')
  entry=wait_for(lambda:next((n for n in walk(app) if n.getRoleName()=='text' and visible(n) and n.getState().contains(pyatspi.STATE_EDITABLE)),None),p,'chat input')
  entry.queryEditableText().setTextContents('Owned presentation fixture. Reply with a short Markdown response; no tools.');click('发送')
  wait_for(lambda:next((n for n in walk(app) if visible(n) and 'Ubuntu UI parity fixture reply' in n.name),None),p,'actual rendered reply');fullshot('chat-populated')
  pathlib.Path(sys.argv[3]).write_text(json.dumps(dict(configuration=registry,limits='Actual isolated GTK controls/C persistence/HTTP fixture. No live provider or user credential.'),indent=2)+'\n')
  print('PASS actual GTK provider-scoped batch max-output save, unsupported-effort atomic rejection and untouched hidden model; sidebar pointer enter/exit, focus reveal and trailing inset; model-page explicit inventory, checkbox save/reopen without deletion, grouped picker and default-disabled/adjustable effort persistence')
 except Exception:
  import gi
  gi.require_version('Gdk','3.0')
  from gi.repository import Gdk
  Gdk.init([]);window=Gdk.get_default_root_window();Gdk.pixbuf_get_from_window(window,0,0,window.get_width(),window.get_height()).savev(str(pathlib.Path(sys.argv[3]).with_suffix('.png')),'png',[],[])
  raise
 finally:
  p.terminate()
  try:p.wait(timeout=5)
  except subprocess.TimeoutExpired:p.kill();p.wait(timeout=3)
server.shutdown();server.server_close()
