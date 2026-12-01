#!/usr/bin/env python3
"""Owned-state hard-crash, corrupt journal and private transport negatives."""
import ctypes as C,json,pathlib,sys,tempfile,socket,subprocess,os,time
library=str(pathlib.Path(sys.argv[1]).resolve());bridge=str(pathlib.Path(sys.argv[2]).resolve())
lib=C.CDLL(library);lib.dc_mcp_local_open.argtypes=[C.c_char_p];lib.dc_mcp_local_open.restype=C.c_void_p;lib.dc_mcp_local_close.argtypes=[C.c_void_p]
with tempfile.TemporaryDirectory(prefix='dunlin-mcp-negative-') as tmp:
 root=pathlib.Path(tmp);private=root/'identity';private.mkdir(mode=0o700)
 # A hostile special file must fail before a blocking read, both at bridge and journal.
 fifo=root/'fifo';os.mkfifo(str(fifo),0o600)
 p=subprocess.run([bridge,'--descriptor',str(fifo)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=3);assert p.returncode==3 and not p.stdout
 private.chmod(0o755);assert not lib.dc_mcp_local_open(os.fsencode(private));private.chmod(0o700)
 link=root/'alias';link.symlink_to(private,target_is_directory=True);assert not lib.dc_mcp_local_open(os.fsencode(link))
 jobs=private/'MCP Jobs';jobs.mkdir(mode=0o700);os.mkfifo(str(jobs/'task_bad.json'),0o600)
 code='import ctypes,sys; c=ctypes.CDLL(sys.argv[1]);c.dc_mcp_local_open.argtypes=[ctypes.c_char_p];c.dc_mcp_local_open.restype=ctypes.c_void_p;assert not c.dc_mcp_local_open(sys.argv[2].encode())'
 subprocess.run([sys.executable,'-B','-c',code,library,str(private)],check=True,timeout=3);(jobs/'task_bad.json').unlink()
 # A hard crash after admitted intent must retain it without replaying work.
 code='''import ctypes as C,sys,time,json,socket,pathlib,os
l=C.CDLL(sys.argv[1]);l.dc_mcp_local_open.argtypes=[C.c_char_p];l.dc_mcp_local_open.restype=C.c_void_p;h=l.dc_mcp_local_open(sys.argv[2].encode());assert h
l.dc_mcp_local_catalog.argtypes=[C.c_void_p,C.c_char_p,C.c_int];assert l.dc_mcp_local_catalog(h,b'{"models":[],"projects":[]}',1)
d=json.loads((pathlib.Path(sys.argv[2])/'mcp-server.json').read_text());s=socket.socket(socket.AF_UNIX);s.connect(d['socket']);f=s.makefile('rwb')
def send(x):f.write(json.dumps(x).encode()+b'\\n');f.flush()
send({'jsonrpc':'2.0','id':1,'method':'initialize','params':{'protocolVersion':'2025-11-25','capabilities':{},'clientInfo':{'name':'fixture','version':'1'}}});assert f.readline()
send({'jsonrpc':'2.0','method':'notifications/initialized'})
send({'jsonrpc':'2.0','id':2,'method':'tools/call','params':{'name':'dunlin_start_task','arguments':{'request_id':'crash-owned','prompt':'Must never replay'}}});assert b'queued' in f.readline();print('accepted',flush=True)
time.sleep(30)
'''
 child=subprocess.Popen([sys.executable,'-B','-c',code,library,str(private)],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
 try:
  assert child.stdout.readline()==b'accepted\n';descriptor=json.loads((private/'mcp-server.json').read_text());child.kill();child.wait(timeout=3)
 finally:
  if child.poll() is None:child.kill();child.wait(timeout=3)
 partial=jobs/('.mcp-write-'+'a'*32);partial.write_text('owned incomplete fixture');partial.chmod(0o600)
 unrelated=jobs/'owned-keep.txt';unrelated.write_text('not disposable')
 h=lib.dc_mcp_local_open(os.fsencode(private));assert h
 assert not partial.exists() and unrelated.read_text()=='not disposable'
 lib.dc_mcp_local_take.argtypes=[C.c_void_p];lib.dc_mcp_local_take.restype=C.c_void_p;assert not lib.dc_mcp_local_take(h)
 records=[json.loads(p.read_text()) for p in jobs.glob('*.json')];assert len(records)==1 and records[0]['state']=='interrupted' and records[0]['native_recovery_required']
 if sys.platform.startswith('linux') and os.geteuid()==0:
  current=json.loads((private/'mcp-server.json').read_text());endpoint=pathlib.Path(current['socket']);runtime=endpoint.parent
  # Deliberately relax only this isolated container fixture's filesystem gate:
  # the live peer-credential check must still reject another uid after connect.
  runtime.chmod(0o711);endpoint.chmod(0o666)
  def other_uid():os.setgroups([]);os.setgid(65534);os.setuid(65534)
  try:
   code="import socket,sys;s=socket.socket(socket.AF_UNIX);s.settimeout(3);s.connect(sys.argv[1]);assert s.recv(1)==b''"
   subprocess.run([sys.executable,'-B','-c',code,str(endpoint)],preexec_fn=other_uid,check=True,timeout=5)
  finally:endpoint.chmod(0o600);runtime.chmod(0o700)
  print('PASS actual different-uid peer rejected after successful socket connect in isolated Linux fixture',flush=True)
 lib.dc_mcp_local_close(h)
 # Remove exactly this fixture's hard-crash orphan; no global socket sweep.
 pathlib.Path(descriptor['socket']).unlink()
 print('PASS actual FIFO/symlink/permissions rejection, hard-crash durable intent and no replay',flush=True)
