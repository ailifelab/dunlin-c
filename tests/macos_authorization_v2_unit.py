#!/usr/bin/env python3
"""Owned native C authorization suite. Builds no SDK, runs no installer/model/container.

Pass a matching scripts/build-desktop-test-macos.py SDK and a NEW scratch folder.
Artifacts remain owned by the parent task until archived/hash-verified and removed.
"""
import argparse,hashlib,json,os,platform,subprocess,sys
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__);p.add_argument('sdk',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--sanitize',action='store_true');a=p.parse_args()
root=Path(__file__).resolve().parents[1];assert platform.system()=='Darwin';sdk=a.sdk.resolve(strict=True);scratch=a.scratch.resolve();assert (root/'build') in scratch.parents;scratch.mkdir(parents=True,exist_ok=False)
(scratch/'OWNER').write_text('authorization-v2 native unit artifacts; parent archives and removes\n')
tests=[('readonly','tests/macos_authorization_v2_readonly.c'),('admission','tests/macos_readonly_admission.c'),('guard','tests/macos_authorization_v2_guard.c'),('hard-admission','tests/macos_authorization_v2_admission.c'),('risk','tests/macos_authorization_v2_risk.c'),('review','tests/macos_authorization_v2_review.c'),('docker','tests/macos_authorization_v2_docker.c'),('installation','tests/installation_policy.c')]
runs=[]
for name,source in tests:
 owned=scratch/name;owned.mkdir();paths=[]
 for key in ['work','home','outside']:
  folder=owned/key;folder.mkdir();(folder/'note.txt').write_text('alpha\nbeta\nbeta\n');paths.append(str(folder))
 (owned/'home/.ssh').mkdir();(owned/'home/link.txt').symlink_to(owned/'outside/note.txt')
 executable=owned/name;flags=['-fsanitize=address,undefined','-fno-omit-frame-pointer','-g'] if a.sanitize else []
 command=['cc','-std=c11','-D_DARWIN_C_SOURCE',*flags,'-Iinclude','-Idesktop','-I/opt/homebrew/opt/json-c/include',source,str(sdk),'-Wl,-rpath,'+str(sdk.parent),*(['-lsqlite3'] if name=='review' else []),'-o',str(executable)]
 compile_result=subprocess.run(command,cwd=root,capture_output=True,text=True)
 arguments=paths if name in ['readonly','admission'] else paths[:1] if name in ['hard-admission','docker'] else [paths[0],paths[2]] if name=='risk' else []
 environment=dict(os.environ,TMPDIR=str(owned),HOME=str(owned/'home'),ASAN_OPTIONS='detect_leaks=0:abort_on_error=1',UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
 result=subprocess.run([str(executable),*arguments],cwd=root,capture_output=True,text=True,env=environment) if compile_result.returncode==0 else compile_result
 log=a.report.with_name(a.report.stem+'-'+name+'.log');log.write_text(compile_result.stdout+compile_result.stderr+result.stdout+result.stderr)
 runs.append(dict(name=name,command=command,compile_exit=compile_result.returncode,run=[str(executable),*arguments],exit_code=result.returncode,log=str(log),source=source,source_sha256=hashlib.sha256((root/source).read_bytes()).hexdigest(),binary=str(executable),binary_sha256=hashlib.sha256(executable.read_bytes()).hexdigest() if executable.exists() else None,sdk=str(sdk),sdk_sha256=hashlib.sha256(sdk.read_bytes()).hexdigest(),sanitizers='ASan+UBSan; leak detector off' if a.sanitize else 'none'))
 a.report.write_text(json.dumps(runs,indent=2)+'\n');print(name,result.returncode,flush=True)
raise SystemExit(any(row['exit_code'] for row in runs))
