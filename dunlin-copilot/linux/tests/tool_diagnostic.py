#!/usr/bin/env python3
"""Installed GTK rendering of an explicit owned unknown-record appearance fixture.
Real transport and persistence are separately covered by desktop_mcp_diagnostic.
"""
import ctypes as C,json,os,pathlib,subprocess,sys,tempfile,time,sqlite3
import pyatspi
from native_backend import walk,visible,wait_for
l=C.CDLL(sys.argv[2]);P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_identity_open',[S],P),('dc_identity_request',[P,S],P),('dc_identity_close',[P],None),('dc_open',[S],P),('dc_close',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_free',[P],None)]:f=getattr(l,n);f.argtypes=a;f.restype=r
with tempfile.TemporaryDirectory(prefix='owned-gtk-diagnostic-') as tmp:
 root=pathlib.Path(tmp);data=root/'state';data.mkdir(mode=0o700);catalog=l.dc_identity_open(str(data).encode());assert catalog;raw=l.dc_identity_request(catalog,b'{"op":"list"}');assert raw
 try:ids=json.loads(C.string_at(raw))
 finally:l.dc_free(raw)
 identity=pathlib.Path(next(x['directory'] for x in ids['data'] if x['selected']));l.dc_identity_close(catalog);h=l.dc_open(str(identity).encode());assert h;work=root/'work';work.mkdir();assert l.dc_add_chat(h,b'owned-chat',b'Owned diagnostic fixture',str(work).encode());l.dc_close(h)
 with sqlite3.connect(str(identity/'conversations.sqlite')) as db:
  db.create_function('unixepoch',0,lambda:int(time.time()))
  db.execute('INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,diagnostic) VALUES(?,?,?,?,?,?,?,?)',('owned-chat','owned-appearance',0,'owned-call','mcp__owned__fixture','{}','unknown',json.dumps(dict(cause='timeout',budgetMs=90000,waitMs=90004))))
 env=dict(os.environ,HOME=tmp,XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',XDG_DATA_HOME=tmp+'/data',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge')
 p=subprocess.Popen([sys.argv[1],'--data-dir',str(data)],env=env)
 try:
  app=wait_for(lambda:next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==p.pid),None),p,'application')
  def click(name):
   def find():
    for n in walk(app):
     if n.name==name and visible(n):
      try:
       if n.queryAction().nActions:return n
      except NotImplementedError:pass
    return None
   try:n=wait_for(find,p,name)
   except BaseException:
    print('AX failure',ascii(name),ascii([(n.getRoleName(),n.name) for n in walk(app) if visible(n)]));raise
   assert n.queryAction().doAction(0)
  def selected_chat():
   if any(n.getRoleName()=='label' and n.name=='Owned diagnostic fixture' and visible(n) for n in walk(app)):
    return True
   cell=next((n for n in walk(app) if n.getRoleName()=='table cell' and n.name=='Owned diagnostic fixture' and visible(n)),None)
   if cell is None:return None
   table=cell.parent.queryTable()
   for row in range(table.nRows):
    entry=table.getAccessibleAt(row,0)
    if entry and entry.name=='Owned diagnostic fixture':
     table.addRowSelection(row)
     break
   return None
  wait_for(selected_chat,p,'owned chat selected in content')
  click('工具记录');click('详情')
  def text():
   texts=[]
   for n in walk(app):
    try:
     t=n.queryText();texts.append(t.getText(0,t.characterCount))
    except NotImplementedError:pass
   return '\n'.join(texts)
  wait_for(lambda:True if '等待工具响应超时' in text() else None,p,'timeout diagnosis')
  actual=text();assert '90004 ms / 上限 90000 ms' in actual and '未确认原因' in actual,actual
  print('PASS installed GTK unknown detail shows timeout cause and wait budget; appearance-only fixture, no tool approval/effect')
 finally:
  p.terminate()
  try:p.wait(timeout=5)
  except subprocess.TimeoutExpired:p.kill();p.wait()
