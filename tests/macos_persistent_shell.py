#!/usr/bin/env python3
"""Build/run a signed owned CLI host and actual sandbox helper. No normal App.
Stage must be exclusive and contain OWNER. All outputs stay below it.
"""
from pathlib import Path
import json,plistlib,subprocess,sys,shutil
ROOT=Path(__file__).resolve().parents[1]
stage=Path(sys.argv[1]).resolve(strict=True)
assert (stage/'OWNER').is_file()
logs=[]
def run(cmd):
 p=subprocess.run(list(map(str,cmd)),capture_output=True,text=True)
 logs.append(dict(command=list(map(str,cmd)),exit_code=p.returncode,stdout=p.stdout,stderr=p.stderr))
 (stage/'commands.json').write_text(json.dumps(logs,indent=2)+'\n')
 print(p.stdout+p.stderr,flush=True)
 if p.returncode:raise SystemExit(p.returncode)
app=stage/'Shell Host.app';mac=app/'Contents/MacOS';mac.mkdir(parents=True)
helpers=app/'Contents/Helpers';helpers.mkdir()
(app/'Contents/Info.plist').write_bytes(plistlib.dumps(dict(CFBundleIdentifier='org.dunlin.desktop.acceptance',CFBundleExecutable='shell-host',CFBundlePackageType='APPL')))
helper=helpers/'Dunlin Project Command.app'
# Existing builder authenticates/signs exactly the unchanged entitlement policy.
run(['sh',ROOT/'scripts/build-macos-project-command.sh',helper,'-',stage/'supervisor'])
(helper/'Contents/MacOS/dunlin-project-command-supervisor').write_bytes((stage/'supervisor').read_bytes())
(helper/'Contents/MacOS/dunlin-project-command-supervisor').chmod(0o755)
run(['codesign','--force','--sign','-','--options','runtime','--timestamp=none','--entitlements',ROOT/'dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements',helper])
flags=['cc','-D_DARWIN_C_SOURCE','-std=c11','-Wall','-Wextra','-Werror','-I'+str(ROOT/'include')]
if '--sanitize' in sys.argv:flags+=['-fsanitize=address,undefined','-fno-omit-frame-pointer','-g']
run(flags+[ROOT/'tests/macos_persistent_shell.c',ROOT/'modules/persistent_shell/session.c',ROOT/'dunlin-compact/platform/macos/workspace_local_command.c',ROOT/'dunlin-compact/platform/macos/workspace_local_bundle.c',ROOT/'dunlin-compact/platform/macos/workspace_runner_bundle.c','-framework','CoreFoundation','-framework','Security','-o',mac/'shell-host'])
run(['codesign','--force','--sign','-','--options','runtime','--timestamp=none',app])
run(['codesign','--verify','--strict','--deep',app])
workspace=stage/'project';workspace.mkdir()
run([mac/'shell-host',workspace])

shutil.copy2(mac/'shell-host',stage/'lowlevel-host')
run(flags+['-Wl,-undefined,dynamic_lookup,-dead_strip','-I'+str(ROOT/'desktop'),'-I'+str(ROOT/'build/native-deps/macos26/include'),ROOT/'tests/macos_persistent_shell_desktop.c',ROOT/'desktop/persistent_shell.c',ROOT/'desktop/background_jobs.c',ROOT/'modules/grants/broker.c',ROOT/'modules/grants/cancellation.c',ROOT/'modules/content/hash.c',ROOT/'dunlin-compact/plugins/text.c',ROOT/'dunlin-compact/runtime/json.c',ROOT/'dunlin-compact/runtime/runtime.c',ROOT/'modules/persistent_shell/session.c',ROOT/'dunlin-compact/platform/macos/workspace_local_command.c',ROOT/'dunlin-compact/platform/macos/workspace_local_bundle.c',ROOT/'dunlin-compact/platform/macos/workspace_runner_bundle.c',ROOT/'build/native-deps/macos26/lib/libjson-c.a','-lsqlite3','-framework','CoreFoundation','-framework','Security','-o',mac/'shell-host'])
run(['codesign','--force','--sign','-','--options','runtime','--timestamp=none',app])
run(['codesign','--verify','--strict','--deep',app])
run([mac/'shell-host',workspace])
