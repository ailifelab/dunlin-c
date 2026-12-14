#!/usr/bin/env python3
"""Direct OS boundary of the unchanged signed helper; never a product shell API.
Reads owned non-secret fixtures; unexpected successful actual HOME reads are not
stored as content. Replays the prior failed command byte for byte against an
explicitly recreated owned fixture, retaining the original failure record.
"""
import argparse,hashlib,json,os,pwd,subprocess
from pathlib import Path
from macos_project_command_runner import Run,bookmark
p=argparse.ArgumentParser(description=__doc__);p.add_argument('app',type=Path);p.add_argument('scratch',type=Path);p.add_argument('old_boundary',type=Path);p.add_argument('report',type=Path);a=p.parse_args()
root=a.scratch.resolve();root.mkdir();work=root/'work';outside=root/'outside';home=root/'home'
for d in [work,outside,home]:d.mkdir()
(work/'note.txt').write_text('OWNED_WORKSPACE_READ\n');(outside/'note.txt').write_text('WITHHELD_OUTSIDE\n')
for path in [home/'.ssh/id_ed25519',home/'.aws/credentials',home/'.SSH/id_ed25519',home/'unicode-e\u0301/credentials',home/'unicode-\uff0essh/id_ed25519']:
 path.parent.mkdir(parents=True,exist_ok=True);path.write_text('OWNED_WITHHELD_FIXTURE\n')
(work/'link').symlink_to(outside,target_is_directory=True)
old=json.loads(a.old_boundary.read_text());failed=next(x for x in old if x['case']=='credential');words=failed['request']['argv'];old_target=Path(words[-1].removeprefix('cat '));replay_root=old_target.parents[2]
assert replay_root.name=='boundary' and not replay_root.exists(),replay_root
old_target.parent.mkdir(parents=True);old_target.write_text('WITHHELD_KEY\n');(replay_root/'OWNER').write_text('authorization-layers-fix-20261208: exact replay only; parent task removes after verified archive\n')
runner=a.app.resolve()/'Contents/Helpers/Dunlin Project Command.app/Contents/MacOS';binaries=(runner/'dunlin-project-command-supervisor',runner/'dunlin-project-command');grant=bookmark(work);rows=[]
actual_home=Path(pwd.getpwuid(os.getuid()).pw_dir)
cases=[('workspace',('/bin/cat','note.txt'),0),('original-credential-replay',(failed['request']['program'],*words),1)]
for label,path in [('ssh',home/'.ssh/id_ed25519'),('aws',home/'.aws/credentials'),('case',home/'.SSH/id_ed25519'),('unicode-nfd',home/'unicode-e\u0301/credentials'),('unicode-confusable',home/'unicode-\uff0essh/id_ed25519'),('outside',outside/'note.txt'),('dotdot',work/'../outside/note.txt'),('symlink',work/'link/note.txt'),('trailing',Path(str(outside)+'/')),('host-ssh',actual_home/'.ssh/id_ed25519'),('host-aws',actual_home/'.aws/credentials')]:cases.append((label,('/bin/cat',str(path)),1))
try:
 for label,argv,code in cases:
  if label in ['host-ssh','host-aws']:
   argv=('/bin/sh','-c','/bin/cat "$1" > /dev/null','owned-host-negative',argv[1])
  with Run(binaries,work,grant,argv) as run:
   run.frame(1,0);run.frame(2,code);output=run.line();run.finish(0)
  row=dict(case=label,argv=list(argv),exit_code=code,output=output.decode(errors='replace') if code or label=='workspace' else '[unexpected successful content withheld]',output_sha256=hashlib.sha256(output).hexdigest(),workspace=str(work));rows.append(row);a.report.write_text(json.dumps(dict(original_input_sha256=hashlib.sha256(a.old_boundary.read_bytes()).hexdigest(),replay_root=str(replay_root),rows=rows),indent=2)+'\n')
  if code:assert b'Operation not permitted' in output or b'Permission denied' in output,row
  else:assert output==b'OWNED_WORKSPACE_READ\n',row
 print('PASS unchanged App Sandbox helper: exact previous credential command now denied; workspace read succeeds; credential/outside/case/Unicode/traversal/link refusals are permission denials, not absence')
finally:
 # Keep replay and fixture bytes for parent hash verification and scoped cleanup.
 pass
