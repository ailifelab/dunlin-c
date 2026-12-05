#!/usr/bin/env python3
"""Real dc_run_message + current SDK/project tools + signed helper integration.
No UI/live provider/user state. Callback in C accepts only the two fixed scripts.
SDK must already be built/hash-bound by the task owner; all writes below stage.
"""
from pathlib import Path
import hashlib,http.server,json,os,plistlib,re,shutil,subprocess,sys,threading
ROOT=Path(__file__).resolve().parents[1]
stage=Path(sys.argv[1]).resolve(strict=True);sdk=Path(sys.argv[2]).resolve(strict=True)
assert (stage/'OWNER').is_file()
FIRST='P2_ENTRY_VALUE=kept; cd nested; builtin printf \'first=%s\\n\' "$P2_ENTRY_VALUE"; builtin pwd'
SECOND='builtin printf \'second=%s\\n\' "$P2_ENTRY_VALUE"; builtin pwd'
logs=[];requests=[];receipts=[];sessions={};errors=[]
def run(cmd,env=None):
 p=subprocess.run(list(map(str,cmd)),capture_output=True,text=True,env=env,timeout=120)
 logs.append(dict(command=list(map(str,cmd)),exit_code=p.returncode,stdout=p.stdout,stderr=p.stderr))
 (stage/'commands.json').write_text(json.dumps(logs,indent=2)+'\n')
 print(p.stdout+p.stderr,flush=True)
 if p.returncode:raise SystemExit(p.returncode)
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_POST(self):
  try:
   body=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(body)
   messages=body['messages'];index=None;match=None
   for i in range(len(messages)-1,-1,-1):
    if messages[i]['role']=='user':
     m=re.search(r'P2_ENTRY_(request|agent|full-access)_(first|second)',str(messages[i].get('content','')))
     if m:index=i;match=m;break
   assert match is not None
   mode,step=match.groups();results=[m for m in messages[index+1:] if m['role']=='tool']
   if results:
    assert len(results)==1
    receipt=json.loads(results[0]['content']);assert receipt['state']=='completed' and receipt['exit_code']==0
    assert len(receipt['session_id'])==64
    if step=='first':sessions[mode]=receipt['session_id']
    else:assert sessions[mode]==receipt['session_id']
    assert receipt['output']==f'{step}=kept\n{stage}/project/nested\n'
    receipts.append(dict(mode=mode,step=step,receipt=receipt))
    message=dict(role='assistant',content='Owned fixed shell exchange accepted.')
   else:
    assert 'shell_session_run' in [t['function']['name'] for t in body.get('tools',[])]
    args=dict(command=FIRST if step=='first' else SECOND)
    if step=='second':args['session_id']=sessions[mode]
    message=dict(role='assistant',content=None,tool_calls=[dict(id=f'entry-{mode}-{step}',type='function',function=dict(name='shell_session_run',arguments=json.dumps(args)))])
   data=json.dumps(dict(choices=[dict(index=0,finish_reason='tool_calls' if message.get('tool_calls') else 'stop',message=message)])).encode()
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
  except Exception as exc:
   errors.append(repr(exc));self.send_error(500,'owned integration assertion failed')
app=stage/'Entry Host.app';mac=app/'Contents/MacOS';mac.mkdir(parents=True)
(app/'Contents/Helpers').mkdir();frameworks=app/'Contents/Frameworks';frameworks.mkdir()
(app/'Contents/Info.plist').write_bytes(plistlib.dumps(dict(CFBundleIdentifier='org.dunlin.desktop.acceptance',CFBundleExecutable='entry-host',CFBundlePackageType='APPL')))
helper=app/'Contents/Helpers/Dunlin Project Command.app'
run(['sh',ROOT/'scripts/build-macos-project-command.sh',helper,'-',helper/'Contents/MacOS/dunlin-project-command-supervisor'])
local=frameworks/'libdunlin-test.dylib';shutil.copy2(sdk,local)
run(['install_name_tool','-id','@rpath/libdunlin-test.dylib',local])
run(['codesign','--force','--sign','-','--timestamp=none',local])
run(['cc','-std=c11','-D_DARWIN_C_SOURCE','-Wall','-Wextra','-Werror','-I'+str(ROOT/'include'),'-I'+str(ROOT/'build/native-deps/macos26/include'),ROOT/'tests/macos_persistent_shell_entry.c',local,'-Wl,-rpath,@executable_path/../Frameworks','-lsqlite3','-o',mac/'entry-host'])
# Signed CLI containing host; sandboxed nested helper keeps its existing runtime/entitlements.
run(['codesign','--force','--sign','-','--timestamp=none',app])
run(['codesign','--verify','--strict','--deep',app])
for name in ['state','project','home','tmp']:(stage/name).mkdir(mode=0o700)
(stage/'project/nested').mkdir(mode=0o700)
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer)
thread=threading.Thread(target=server.serve_forever);thread.start()
try:
 env=os.environ.copy();env.update(HOME=str(stage/'home'),CFFIXED_USER_HOME=str(stage/'home'),TMPDIR=str(stage/'tmp'))
 run([mac/'entry-host',stage/'state',stage/'project',str(server.server_port)],env=env)
 assert not errors,errors
 assert len(requests)==12 and len(receipts)==6 and len(sessions)==3
 assert len(set(sessions.values()))==3
finally:
 server.shutdown();thread.join();server.server_close()
 (stage/'protocol.json').write_text(json.dumps(dict(requests=requests,receipts=receipts,sessions=sessions,errors=errors),indent=2)+'\n')
 (stage/'artifact-identity.json').write_text(json.dumps(dict(source_sdk=str(sdk),source_sdk_sha256=hashlib.sha256(sdk.read_bytes()).hexdigest(),owned_loadable_sdk_sha256=hashlib.sha256(local.read_bytes()).hexdigest(),limits='Real signed CLI host/current Desktop SDK/SQLite/loopback/helper; scripted provider, no live model or UI. Only owned dylib install name/signature changed.'),indent=2)+'\n')
print('PASS ordinary dc_run_message all 3 modes; 12 real HTTP requests, 6 actual shell receipts and 6 exact forced-REQUEST callbacks/grants')
