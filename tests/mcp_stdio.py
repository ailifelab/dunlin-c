#!/usr/bin/env python3
"""Actual C stdio transport + MCP core, owned Python peer only as server."""
import ctypes as C,json,os,pathlib,sys,tempfile,time
if len(sys.argv)>1 and sys.argv[1]=='--peer':
 import subprocess
 root=pathlib.Path.cwd();mode=sys.argv[2]
 marker="dunlin-owned-stdio-descendant:"+str(root)
 child_code="import signal,time,pathlib;signal.signal(signal.SIGTERM,signal.SIG_IGN);pathlib.Path('descendant-ready').write_text("+repr(marker)+");time.sleep(60)"
 child=subprocess.Popen([sys.executable,'-B','-c',child_code])
 for _ in range(300):
  if (root/'descendant-ready').exists():break
  time.sleep(.01)
 else:raise RuntimeError("owned descendant did not initialize")
 (root/'pids.json').write_text(json.dumps([os.getpid(),child.pid]));sys.stderr.write('owned diagnostic '*10000);sys.stderr.flush()
 for line in sys.stdin:
  q=json.loads(line);method=q.get('method');rid=q.get('id')
  if method=='initialize':r={'protocolVersion':'2025-11-25','capabilities':{'tools':{}},'serverInfo':{'name':'owned-native-peer','version':'1'}}
  elif method=='ping':r={}
  elif method=='tools/list':r={'tools':[{'name':'owned_effect','inputSchema':{'type':'object'}}]}
  elif method=='tools/call':
   with (root/'effects.txt').open('a') as out:out.write('effect\n')
   if mode=='disconnect':os._exit(3)
   if mode=='delay':time.sleep(10)
   r={'content':[{'type':'text','text':'owned done'}]}
  else:continue
  sys.stdout.write(json.dumps({'jsonrpc':'2.0','id':rid,'result':r})+'\n');sys.stdout.flush()
 sys.exit(0)
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p;Z=C.c_size_t
Now=C.CFUNCTYPE(C.c_uint64,P);Cancel=C.CFUNCTYPE(C.c_int,P)
class Control(C.Structure):_fields_=[('user',P),('now',Now),('cancel',Cancel),('deadline',C.c_uint64)]
class IO(C.Structure):_fields_=[('user',P),('send',P),('receive',P),('close',P)]
Vec=C.POINTER(S)
for n,a,r in [('dc_mcp_stdio_io',[S,Vec,Vec,S,C.POINTER(IO)],C.c_int),('dc_mcp_open',[C.POINTER(IO),P],P),('dc_mcp_initialize',[P,C.POINTER(Control)],C.c_int),('dc_mcp_tools',[P,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_call',[P,S,S,C.POINTER(Control),C.POINTER(P)],C.c_int),('dc_mcp_close',[P],None)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
allocator=C.CDLL(None);allocator.free.argtypes=[P]
now=Now(lambda _:int(time.monotonic()*1000));cancel=Cancel(lambda _:0)
for mode in ['normal','disconnect','delay']:
 with tempfile.TemporaryDirectory(prefix='dunlin-mcp-stdio-') as tmp:
  root=pathlib.Path(tmp);exe=os.fsencode(pathlib.Path(sys.executable).resolve());argv=(S*5)(exe,os.fsencode(pathlib.Path(__file__).resolve()),b'--peer',mode.encode(),None);env=(S*3)(b'PATH=/usr/bin:/bin',b'LANG=C.UTF-8',None)
  io=IO();assert lib.dc_mcp_stdio_io(exe,argv,env,os.fsencode(root),C.byref(io))
  client=lib.dc_mcp_open(C.byref(io),None);assert client
  try:
   control=Control(None,now,cancel,now(None)+5000);assert lib.dc_mcp_initialize(client,C.byref(control))==0
   result=P();assert lib.dc_mcp_tools(client,C.byref(control),C.byref(result))==0;allocator.free(result)
   control.deadline=now(None)+(150 if mode=='delay' else 5000);result=P();started=time.monotonic();rc=lib.dc_mcp_call(client,b'owned_effect',b'{}',C.byref(control),C.byref(result))
   assert rc==(0 if mode=='normal' else 7),(mode,rc)
   if result:allocator.free(result)
   assert (root/'effects.txt').read_text()=='effect\n'
   if mode=='delay':assert time.monotonic()-started<2
   if mode!='normal':
    result=P();assert lib.dc_mcp_call(client,b'owned_effect',b'{}',C.byref(control),C.byref(result))!=0;assert (root/'effects.txt').read_text()=='effect\n'
   pids=json.loads((root/'pids.json').read_text())
  finally:lib.dc_mcp_close(client)
  for pid in pids:
   # A killed descendant can briefly remain a zombie owned by its OS reaper.
   for _ in range(50):
    try:os.kill(pid,0)
    except ProcessLookupError:break
    time.sleep(.02)
   else:
    import subprocess
    state=subprocess.check_output(['ps','-o','stat=','-p',str(pid)],universal_newlines=True).strip()
    if not state.startswith('Z'):
     command=subprocess.check_output(['ps','-o','command=','-p',str(pid)],universal_newlines=True)
     if 'dunlin-owned-stdio-descendant:'+str(root) in command:os.kill(pid,9)
    assert state.startswith('Z'),(pid,state)
print('PASS actual C stdio subprocess MCP discovery/call, stderr flood draining, bounded timeout, post-effect disconnect unknown/no replay, and owned process group cleanup; server fixture uses Python, client does not')
