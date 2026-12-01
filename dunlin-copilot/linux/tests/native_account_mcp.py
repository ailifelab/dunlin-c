#!/usr/bin/env python3
"""Actual installed GTK dialogs, isolated config; no account login or real tool calls."""
import json,os,pathlib,subprocess,sys,tempfile
import pyatspi
from native_backend import walk,visible,wait_for
with tempfile.TemporaryDirectory(prefix='dunlin-native-account-mcp-') as tmp:
 env=dict(os.environ,HOME=tmp,XDG_CONFIG_HOME=tmp+'/config',XDG_CACHE_HOME=tmp+'/cache',XDG_DATA_HOME=tmp+'/data',NO_AT_BRIDGE='0',GTK_MODULES='gail:atk-bridge')
 process=subprocess.Popen([sys.argv[1],'--data-dir',tmp+'/identity'],env=env)
 try:
  def app():
   return next((a for a in pyatspi.Registry.getDesktop(0) if a.get_process_id()==process.pid),None)
  application=wait_for(app,process,'application')
  def find(root,name):return next((n for n in walk(root) if n.name==name and visible(n)),None)
  def click(root,name):
   node=wait_for(lambda:find(root,name),process,name);assert node.queryAction().doAction(0)
  click(application,'设置…');click(application,'MCP 工具')
  click(application,'配置 MCP 工具服务器…')
  dialog=wait_for(lambda:next((n for n in application if n.name=='MCP 工具' and visible(n)),None),process,'MCP dialog')
  def editor():
   for n in walk(dialog):
    try:
     if visible(n) and n.getState().contains(pyatspi.STATE_EDITABLE):return n
    except RuntimeError:pass
  text=wait_for(editor,process,'configuration editor');text.queryEditableText().setTextContents('{invalid')
  click(dialog,'保存服务器');wait_for(lambda:find(dialog,'请填写服务器配置 JSON 数组。'),process,'invalid JSON rejection')
  fixture=[dict(serverName='owned-fixture',transport='stdio',enabled=False,command='/usr/bin/false',args=[],env={},cwd='/tmp',toolResultBytes=262144)]
  text.queryEditableText().setTextContents(json.dumps(fixture));click(dialog,'保存服务器')
  wait_for(lambda:find(dialog,'已保存，回读配置已显示在上方，下次工具聊天生效。'),process,'save readback')
  raw=text.queryText().getText(0,-1);assert json.loads(raw)==fixture
  click(dialog,'检查已保存的连接与工具列表')
  wait_for(lambda:find(dialog,'已连接；尚未执行工具。'),process,'empty enabled-server probe')
  click(dialog,'关闭')
  click(application,'配置 MCP 工具服务器…')
  dialog=wait_for(lambda:next((n for n in application if n.name=='MCP 工具' and visible(n)),None),process,'reopened MCP dialog')
  text=wait_for(editor,process,'persisted editor');assert json.loads(text.queryText().getText(0,-1))==fixture
  click(dialog,'检查已保存的连接与工具列表');click(dialog,'关闭')
  print('PASS native MCP invalid input, save/readback/reopen, disabled background probe and close',flush=True)
  click(application,'服务商');click(application,'网页登录 DeepSeek 账号…')
  account=wait_for(lambda:next((n for n in application if n.name=='DeepSeek 账号' and visible(n)),None),process,'account dialog')
  wait_for(lambda:find(account,'网页登录 DeepSeek…'),process,'native sign-in control')
  try:
   wait_for(lambda:find(account,'账号未登录。'),process,'real Secret Service signed-out status')
  except RuntimeError:
   # Owned signed-out fixture only; never dump account values from user state.
   print('Owned signed-out dialog labels:',[n.name for n in walk(account) if n.getRoleName()=='label'],flush=True)
   raise
  click(account,'关闭');assert process.poll() is None
  click(application,'网页登录 DeepSeek 账号…')
  account=wait_for(lambda:next((n for n in application if n.name=='DeepSeek 账号' and visible(n)),None),process,'reopened account dialog')
  click(account,'关闭');assert process.poll() is None
  print('PASS installed native GTK MCP invalid-input rejection, save/readback/reopen, disabled-server background probe and close; native DeepSeek account controls open/close. No browser authentication, secret persistence or live model claim.')
 finally:
  process.terminate()
  try:process.wait(timeout=5)
  except subprocess.TimeoutExpired:process.kill();process.wait()
