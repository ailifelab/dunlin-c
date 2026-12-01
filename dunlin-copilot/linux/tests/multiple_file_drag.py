"""Real X11 pointer DnD from a separate owned GTK process, then C readback."""
import ctypes as C,json,pathlib,sys,tempfile,os,subprocess,time
import pyatspi
from native_backend import walk,visible,wait_for
lib=C.CDLL(sys.argv[2]);P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_identity_open',[S],P),('dc_identity_request',[P,S],P),('dc_identity_close',[P],None),('dc_open',[S],P),('dc_close',[P],None),('dc_workspace_request',[P,S],P),('dc_add_chat',[P,S,S,S],C.c_int),('dc_read_view',[S,S],P),('dc_free',[P],None)]:f=getattr(lib,n);f.argtypes=a;f.restype=r

def val(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:lib.dc_free(raw)
with tempfile.TemporaryDirectory(prefix='owned-external-file-drag-') as tmp:
 root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir();files=[root/'first.txt',root/'second file.txt']
 for i,f in enumerate(files):f.write_text('owned unchanged source %d'%i)
 catalog=lib.dc_identity_open(str(state).encode());ids=val(lib.dc_identity_request(catalog,b'{"op":"list"}'));directory=next(x['directory'] for x in ids['data'] if x['selected']);lib.dc_identity_close(catalog);store=lib.dc_open(directory.encode());assert store
 assert lib.dc_add_chat(store,b'owned-drag',b'Owned drag chat',str(work).encode());lib.dc_close(store)
 env=dict(os.environ,HOME=tmp,XDG_DATA_HOME=tmp+'/data',XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge')
 app_process=subprocess.Popen([sys.argv[1],'--data-dir',str(state)],env=env);source_process=subprocess.Popen([sys.executable,str(pathlib.Path(__file__).with_name('file_drag_source.py')),*map(str,files)],env=env)
 try:
  def application(pid):return next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==pid),None)
  app=wait_for(lambda:application(app_process.pid),app_process,'Dunlin app');source=wait_for(lambda:application(source_process.pid),source_process,'owned source app')
  frame=wait_for(lambda:next((n for n in app if n.getRoleName()=='frame' and visible(n)),None),app_process,'Dunlin frame');source_label=wait_for(lambda:next((n for n in walk(source) if n.name=='Drag owned files' and visible(n)),None),source_process,'source label')
  cell=wait_for(lambda:next((n for n in walk(app) if n.name=='Owned drag chat' and n.getRoleName()=='table cell' and visible(n)),None),app_process,'owned chat row');cell_rect=cell.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);pyatspi.Registry.generateMouseEvent(cell_rect.x+cell_rect.width//2,cell_rect.y+cell_rect.height//2,'b1c');time.sleep(.2)
  def pending():return val(lib.dc_read_view(directory.encode(),b'{"op":"attachments.pendingList","chat":"owned-drag"}'))['data']['items']
  def drag(target):
   rect=source_label.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);x,y=rect.x+rect.width//2,rect.y+rect.height//2;tx,ty=target
   print("OWNED_DND_COORDS",(x,y),(tx,ty),flush=True);pyatspi.Registry.generateMouseEvent(x,y,'abs');time.sleep(.1);pyatspi.Registry.generateMouseEvent(x,y,'b1p');time.sleep(.1)
   for i in range(1,31):pyatspi.Registry.generateMouseEvent(x+(tx-x)*i//30,y+(ty-y)*i//30,'abs');time.sleep(.02)
   pyatspi.Registry.generateMouseEvent(tx,ty,'b1r');time.sleep(.3)
  rect=frame.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);drag((rect.x+rect.width*2//3,rect.y+230));wait_for(lambda:True if len(pending())==2 else None,app_process,'two actual drop attachments');before=pending()
  entry=wait_for(lambda:next((n for n in walk(app) if n.getRoleName()=='text' and visible(n) and n.getState().contains(pyatspi.STATE_EDITABLE) and n.getState().contains(pyatspi.STATE_MULTI_LINE)),None),app_process,'chat input');bounds=entry.queryComponent().getExtents(pyatspi.DESKTOP_COORDS);drag((bounds.x+bounds.width//2,bounds.y+bounds.height//2));wait_for(lambda:True if all(str(f) in entry.queryText().getText(0,-1) for f in files) else None,app_process,'absolute paths only in input drop');assert len(pending())==2,dict(count=len(pending()),text=entry.queryText().getText(0,-1),source=list(source_label.queryComponent().getExtents(pyatspi.DESKTOP_COORDS)),target=list(bounds),frame=list(rect),chats=val(lib.dc_read_view(directory.encode(),b'{\"op\":\"chats.list\"}')))
  assert all(f.read_text()=='owned unchanged source %d'%i for i,f in enumerate(files));assert len({x['id'] for x in before})==2;assert all(entry.queryText().getText(0,-1).count(str(f))==1 for f in files),entry.queryText().getText(0,-1)
  print('PASS real external multi-file GTK DnD: transcript adds2 distinct attachments; input inserts2 absolute paths and no extra attachment; source files unchanged')
  def find(name,roles=None):return next((n for n in walk(app) if n.name==name and visible(n) and (roles is None or n.getRoleName() in roles)),None)
  def click(name):
   n=wait_for(lambda:find(name,['push button','toggle button','menu item']),app_process,name);assert n.queryAction().doAction(0)
  click('添加附件与上下文');click('选择 Skills…')
  wait_for(lambda:find('当前聊天',['combo box']),app_process,'chat-scoped Skills')
  print('PASS composer Skills shortcut opens current-chat scope',flush=True)
  settings=next(n for n in app if n.getRoleName()=='frame' and visible(n) and n!=frame)
  settings.queryComponent().grabFocus()
  pyatspi.Registry.generateKeyboardEvent(0,'<Alt>F4',pyatspi.KEY_STRING);time.sleep(.3)
  click('添加附件与上下文');click('查看工具授权…')
  wait_for(lambda:find('关联远端账号…'),app_process,'tool authorization records')
  print('PASS composer tool-grants shortcut opens authorization records',flush=True)

 finally:
  for p in [source_process,app_process]:
   p.terminate();p.wait(timeout=8)
