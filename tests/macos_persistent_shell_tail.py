#!/usr/bin/env python3
"""Real same-group completion-tail regression with bounded END-read gate."""
from pathlib import Path
import json,plistlib,subprocess,sys
ROOT=Path(__file__).resolve().parents[1];stage=Path(sys.argv[1]).resolve(strict=True)
assert (stage/'OWNER').is_file();logs=[]
def run(cmd):
 p=subprocess.run(list(map(str,cmd)),capture_output=True,text=True,timeout=60);logs.append(dict(command=list(map(str,cmd)),exit_code=p.returncode,stdout=p.stdout,stderr=p.stderr));(stage/'commands.json').write_text(json.dumps(logs,indent=2)+'\n');print(p.stdout+p.stderr,flush=True)
 if p.returncode:raise SystemExit(p.returncode)
app=stage/'Tail Host.app';mac=app/'Contents/MacOS';mac.mkdir(parents=True);(app/'Contents/Helpers').mkdir()
(app/'Contents/Info.plist').write_bytes(plistlib.dumps(dict(CFBundleIdentifier='org.dunlin.desktop.acceptance',CFBundleExecutable='tail-host',CFBundlePackageType='APPL')))
helper=app/'Contents/Helpers/Dunlin Project Command.app'
run(['sh',ROOT/'scripts/build-macos-project-command.sh',helper,'-',helper/'Contents/MacOS/dunlin-project-command-supervisor'])
flags=['cc','-std=c11','-D_DARWIN_C_SOURCE','-Wall','-Wextra','-Werror','-I'+str(ROOT/'include')]
if '--sanitize' in sys.argv:flags+=['-fsanitize=address,undefined','-fno-omit-frame-pointer','-g']
run(flags+['-Dread=p2_tail_read','-c',ROOT/'dunlin-compact/platform/macos/workspace_local_command.c','-o',stage/'local.o'])
run(flags+[ROOT/'tests/macos_persistent_shell_tail.c',ROOT/'modules/persistent_shell/session.c',ROOT/'dunlin-compact/platform/macos/workspace_local_bundle.c',ROOT/'dunlin-compact/platform/macos/workspace_runner_bundle.c',stage/'local.o','-framework','CoreFoundation','-framework','Security','-o',mac/'tail-host'])
run(['codesign','--force','--sign','-','--options','runtime','--timestamp=none',app]);run(['codesign','--verify','--strict','--deep',app])
root=stage/'project';root.mkdir(mode=0o700);run([mac/'tail-host',root])
