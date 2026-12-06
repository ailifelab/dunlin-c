#!/usr/bin/env python3
"""Canonical preview and ordinary shell factories, in authenticated owned hosts.
No tool calls or approvals; fixed loopback model supplies one ordinary response.
Caller supplies already-built core/helper and one new owned child per run.
"""
from pathlib import Path
import argparse,hashlib,http.server,json,os,plistlib,shutil,subprocess,threading
ROOT=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser();p.add_argument('--stage',type=Path,required=True);p.add_argument('--core',type=Path,required=True);p.add_argument('--helper',type=Path,required=True);p.add_argument('--strict-initializers',action='store_true');args=p.parse_args()
s=args.stage.resolve();assert s.is_dir() and (s/'OWNER').exists();assert not (s/'commands.json').exists()
core=args.core.resolve();logs=[];requests=[]
def run(cmd):
 v=subprocess.run([str(x) for x in cmd],capture_output=True,text=True)
 logs.append(dict(command=[str(x) for x in cmd],exit_code=v.returncode,stdout=v.stdout,stderr=v.stderr));(s/'commands.json').write_text(json.dumps(logs,ensure_ascii=False,indent=2)+'\n');print(v.stdout+v.stderr,flush=True);return v.returncode
binary=s/'preview-host';native=ROOT/'build/native-deps/macos26';media=ROOT/'build/native-deps/media-current';sdk=subprocess.check_output(['xcrun','--show-sdk-path'],text=True).strip()
flags=['cc','-O0','-g','-std=c11','-D_DARWIN_C_SOURCE','-DDUNLIN_WITH_DSH','-Wall','-Wextra','-mmacosx-version-min=26.0','-I'+str(ROOT/'include'),'-I'+str(ROOT/'vendor/libyaml/include'),'-include',ROOT/'modules/config_yaml/build_config.h','-I'+str(native/'include'),'-I'+str(media/'include'),'-I'+sdk+'/usr/include/libxml2']
if args.strict_initializers:flags+=['-Werror=missing-field-initializers']
cmd=flags+[ROOT/'tests/macos_budget_preview_shell.c',core/'libdunlin-desktop.a',core/'libdunlin.a',core/'libdunlin-kernel.a',native/'lib/libjson-c.a',media/'lib/libcurl.a',native/'lib/libssl.a',native/'lib/libcrypto.a','-framework','SystemConfiguration','-framework','Security','-framework','CoreFoundation','-framework','CoreServices','-framework','ImageIO','-framework','CoreGraphics','-framework','Foundation','-framework','LocalAuthentication','-lsqlite3','-lxml2','-liconv','-lz','-lm','-o',binary]
assert run(cmd)==0,'compile failed; diagnostics preserved'
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  wire=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(wire);raw=json.dumps(dict(choices=[dict(index=0,finish_reason='stop',message=dict(role='assistant',content='PREVIEW-SCHEMA-OK'))])).encode();self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);thread=threading.Thread(target=server.serve_forever);thread.start();results=[]
try:
 for enabled in [0,1]:
  name='helper-present' if enabled else 'helper-missing';child=s/name;child.mkdir();app=child/'Preview Host.app';mac=app/'Contents/MacOS';mac.mkdir(parents=True);shutil.copy2(binary,mac/'preview-host');(app/'Contents/Info.plist').write_bytes(plistlib.dumps(dict(CFBundleIdentifier='org.dunlin.desktop.acceptance',CFBundleExecutable='preview-host',CFBundlePackageType='APPL')))
  if enabled:
   helpers=app/'Contents/Helpers';helpers.mkdir();shutil.copytree(args.helper,helpers/'Dunlin Project Command.app')
  assert run(['codesign','--force','--sign','-','--timestamp=none',app])==0;assert run(['codesign','--verify','--strict','--deep',app])==0
  for n in ['data','project']:(child/n).mkdir(mode=0o700)
  rc=run([mac/'preview-host',child/'data',child/'project',server.server_port,enabled]);results.append(dict(helper=bool(enabled),exit_code=rc,status='pass' if rc==0 else 'fail'))
finally:
 server.shutdown();thread.join();server.server_close();(s/'protocol.json').write_text(json.dumps(requests,ensure_ascii=False,indent=2)+'\n');(s/'results.json').write_text(json.dumps(dict(results=results,limits='Actual production code/SQLite/authenticated helper resolver. Fixed model response, no model competence claim; observer checks exact services without invoking commands.'),indent=2)+'\n')
print(json.dumps(results));raise SystemExit(0 if len(results)==2 and all(x['exit_code']==0 for x in results) else 1)
