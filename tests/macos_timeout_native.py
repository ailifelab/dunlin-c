"""Owned signed C desktop host; fixed reviewed command, no live model/UI."""
from pathlib import Path
import hashlib,http.server,json,os,plistlib,shutil,subprocess,sys,threading,time
root=Path(__file__).resolve().parents[1]
effect_timeout='--effect-timeout' in sys.argv[4:]
stage=Path(sys.argv[1]).resolve();sdk=Path(sys.argv[2]).resolve()
report=Path(sys.argv[3]).resolve()
assert stage.is_relative_to(root/'build/desktop') and not stage.exists() and not report.exists()
stage.mkdir();report.mkdir();(stage/'OWNER').write_text('macOS timeout signed native host, task-owned\n')
app=stage/'Timeout Host.app';mac=app/'Contents/MacOS';mac.mkdir(parents=True)
frameworks=app/'Contents/Frameworks';frameworks.mkdir()
(app/'Contents/Info.plist').write_bytes(plistlib.dumps(dict(CFBundleIdentifier='org.dunlin.desktop.acceptance',CFBundleExecutable='timeout-host',CFBundlePackageType='APPL',LSBackgroundOnly=True)))
logs=[];requests=[];errors=[]
def run(command,timeout=90,env=None):
 command=list(map(str,command));started=time.monotonic()
 value=subprocess.run(command,capture_output=True,text=True,timeout=timeout,env=env)
 logs.append(dict(command=command,exit=value.returncode,seconds=time.monotonic()-started,stdout=value.stdout,stderr=value.stderr))
 (report/'commands.json').write_text(json.dumps(logs,ensure_ascii=False,indent=2)+'\n')
 print(value.stdout+value.stderr,flush=True);assert value.returncode==0
helper=app/'Contents/Helpers/Dunlin Project Command.app'
helper.parent.mkdir()
run(['sh',root/'scripts/build-macos-project-command.sh',helper,'-',helper/'Contents/MacOS/dunlin-project-command-supervisor'])
local=frameworks/'libdunlin-test.dylib';shutil.copy2(sdk,local)
run(['install_name_tool','-id','@rpath/libdunlin-test.dylib',local])
run(['codesign','--force','--sign','-','--timestamp=none',local])
source=root/'tests'/('macos_timeout_native_effect.c' if effect_timeout else 'macos_timeout_native.c')
run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I'+str(root/'include'),'-I/opt/homebrew/opt/json-c/include',source,local,'-Wl,-rpath,@executable_path/../Frameworks','-o',mac/'timeout-host'])
run(['codesign','--force','--sign','-','--timestamp=none',app])
run(['codesign','--verify','--strict','--deep',app])
identity={str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [sdk,source,root/'tests/macos_timeout_native.c',Path(__file__),*app.rglob('*')] if p.is_file()}
(report/'inputs.json').write_text(json.dumps(identity,indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  try:
   request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(request)
   if any(m['role']=='tool' for m in request['messages']):
    message=dict(role='assistant',content='Fixed native command settled.')
   else:
    names=[t['function']['name'] for t in request['tools']];assert 'exec' in names
    args=dict(executable='/bin/sleep',argv=['300'],timeout_ms=1000 if effect_timeout else 310000)
    message=dict(role='assistant',content=None,tool_calls=[dict(id='sleep-300',type='function',function=dict(name='exec',arguments=json.dumps(args)))])
   wire=json.dumps(dict(choices=[dict(index=0,finish_reason='tool_calls' if message.get('tool_calls') else 'stop',message=message)])).encode()
   self.send_response(200);self.send_header('Content-Length',str(len(wire)));self.end_headers();self.wfile.write(wire)
  except Exception as e:errors.append(repr(e));self.send_error(500)
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);thread=threading.Thread(target=server.serve_forever);thread.start()
for n in ('state','project','home','tmp'):(stage/n).mkdir(mode=0o700)
env=dict(os.environ,HOME=str(stage/'home'),CFFIXED_USER_HOME=str(stage/'home'),TMPDIR=str(stage/'tmp'))
try:
 run([mac/'timeout-host',stage/'state',stage/'project',server.server_port],timeout=345,env=env)
 assert not errors,errors
finally:
 server.shutdown();thread.join();server.server_close()
 (report/'protocol.json').write_text(json.dumps(dict(requests=requests,errors=errors),ensure_ascii=False,indent=2)+'\n')
print('PASS signed native C SDK '+('timeout/cold non-replay' if effect_timeout else 'settlement/cancellation')+'; no SwiftUI or real-provider claim')
