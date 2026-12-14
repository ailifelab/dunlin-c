#!/usr/bin/env python3
"""Independent broker-side shape validation, without app admission."""
import argparse,ctypes,json,os,subprocess
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__)
for k in ['sdk','broker','workspace','report']:p.add_argument(k,type=Path)
a=p.parse_args();lib=ctypes.CDLL(str(a.sdk.resolve()));ptr=ctypes.c_void_p
lib.dc_host_program_identity.argtypes=[ctypes.c_char_p,ctypes.POINTER(ctypes.c_char_p)];lib.dc_host_program_identity.restype=ptr
lib.json_object_to_json_string_ext.argtypes=[ptr,ctypes.c_int];lib.json_object_to_json_string_ext.restype=ctypes.c_char_p
lib.json_object_put.argtypes=[ptr];lib.json_tokener_parse.argtypes=[ctypes.c_char_p];lib.json_tokener_parse.restype=ptr
lib.dc_host_action_plan.argtypes=[ctypes.c_int,ctypes.c_char_p,ptr,ctypes.POINTER(ctypes.c_char_p)];lib.dc_host_action_plan.restype=ptr
why=ctypes.c_char_p();pin=lib.dc_host_program_identity(b'/usr/local/bin/docker',ctypes.byref(why));assert pin;identity=json.loads(lib.json_object_to_json_string_ext(pin,0));lib.json_object_put(pin)
root=a.workspace.resolve();st=root.stat();base=dict(workspace=str(root),device=st.st_dev,inode=st.st_ino,identity=identity,plan={});rows=[]
negative=[['-cinline'],['-einline'],['run','-u=0'],['run','-itu0'],['run','-itv/etc:/outside'],['run','--privileged'],['run','--network=host'],['run','--pid=host'],['run','--userns=host'],['run','--cap-add','ALL'],['run','--device','/dev/disk0'],['run','-u','0'],['run','-v','/etc:/outside'],['run','--mount','type=bind,src=/etc,dst=/outside'],['compose','-f','../compose.yml','config'],['compose','-f','link.yml','config'],['compose','-p','foreign','config'],['network','ls; touch foreign']]
def invoke(label,request,expected):
 r=subprocess.run([str(a.broker.resolve()),'--host-exec'],input=json.dumps(request),capture_output=True,text=True,timeout=5);rows.append(dict(case=label,request=request,command=[str(a.broker.resolve()),'--host-exec'],exit_code=r.returncode,stdout=r.stdout,stderr=r.stderr));a.report.write_text(json.dumps(rows,indent=2)+'\n');assert r.returncode==126 and expected in r.stderr,rows[-1]
for words in negative:invoke('argv-shape',dict(base,argv=words),'split-sensitive' if any(x.startswith('-it') for x in words) else 'blocked' if any(x.startswith(('--privileged','--network','--pid','--userns','--cap-add','--device','-u','-p')) for x in words) else 'workspace' if any(x in ['-v','--mount','-f'] for x in words) else 'literal')
for key,body in [('privileged',True),('network_mode','host'),('volumes',['/etc:/outside']),('volumes',[dict(type='bind',source='/etc',target='/outside')])]:
 file=root/'host-negative.json';file.write_text(json.dumps(dict(services=dict(owned=dict(image='ubuntu:24.04',**{key:body})))));invoke('compose-'+key,dict(base,argv=['compose','-f',file.name,'config']),'blocked' if key!='volumes' else 'workspace')
# Even a correctly shaped, independently parsed action cannot use a substituted
# approval plan. No command is executed on this mismatch.
invoke('approval-plan-mismatch',dict(base,argv=['network','ls']),'approved-plan-changed')
changed=dict(identity,inode=identity['inode']+1);invoke('changed-program-identity',dict(base,identity=changed,argv=['network','ls']),'identity-changed')
pin=lib.dc_host_program_identity(b'/opt/homebrew/bin/node',ctypes.byref(why));assert pin;node=json.loads(lib.json_object_to_json_string_ext(pin,0));lib.json_object_put(pin)
invoke('node-inline-print',dict(base,identity=node,argv=['-p1+1']),'literal')
print('PASS independent broker argv/compose/nofollow and executable/approved-plan identity refusals')
# The helper must derive the cleanup target from the original verb and ID.
target = 'sha256:' + '0' * 64
words = ['dunlin-project', 'rmi', target]
checked = dict(program=identity['resolvedProgram'], projectDocker='rmi',
               argv=['image', 'rm', '--no-prune', target])
invoke('project-remote', dict(base, argv=words, plan=checked,
       dockerHostConfigured=True, dockerHost='unix:///invalid/docker.sock'),
       'requires-local-docker-desktop')
invoke('project-substitution', dict(base, argv=words, plan=dict(checked,
       argv=['image', 'rm', '--no-prune', 'sha256:' + '1' * 64])), 'approved-plan-changed')
invoke('project-extra-force', dict(base, argv=words + ['--force'], plan=checked), 'dunlin-project')
invoke('project-short-id', dict(base, argv=['dunlin-project', 'rm', '0123456789ab']), 'dunlin-project')
invoke('project-name', dict(base, argv=['dunlin-project', 'rm', 'owned']), 'dunlin-project')
print('PASS independent project removal endpoint/ID/force/plan refusals')
# No valid plan is supplied, so a regression cannot dispatch to an engine.
for words in (['rm', '0'*64], ['container', 'rm', '-f', '0'*64],
              ['container', 'remove', '0'*64], ['system','prune'], ['container','prune']):
    invoke('unscoped-cleanup', dict(base, argv=words), 'container-cleanup-requires-scoped-tool')
print('PASS independent broker raw container removal and prune refusals')
