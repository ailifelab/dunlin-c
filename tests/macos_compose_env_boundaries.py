"""Production plan host boundary checks. Own scratch only, no daemon or secrets.
Run with probe executable and an empty scratch directory. Fixture is repository-owned.
"""
import json,os,shutil,subprocess,sys
from pathlib import Path
host=Path(sys.argv[1]).resolve();root=Path(sys.argv[2]).resolve();root.mkdir()
fixture=Path(__file__).resolve().parent/'fixtures/compose';shutil.copytree(fixture,root/'work');work=root/'work';original=(work/'.env').read_bytes();rows=[]
def case(name,compose,allowed=False,error=None,env=None):
 (work/'.env').unlink(missing_ok=True);(work/'.env').write_bytes(original if env is None else env.encode())
 (work/'case.yaml').write_text(compose)
 p=subprocess.run([str(host),str(work),'case.yaml'],capture_output=True,text=True,timeout=15)
 rows.append(dict(case=name,exit_code=p.returncode,receipt=p.stdout,diagnostics=p.stderr))
 assert p.returncode==(0 if allowed else 1),rows[-1]
 if error:assert error in p.stdout,rows[-1]
def service(fields):return 'services:\n  owned:\n    image: redis:8.10.3\n'+fields
case('variable',service('    environment: {VALUE: "${FIXTURE_VALUE}"}\n'),True)
case('required',service('    environment: {VALUE: "${REQUIRED_VALUE:?missing fixture}"}\n'),True)
case('default',service('    environment: {VALUE: "${ABSENT:-literal}"}\n'),True)
case('bare-empty',service('    environment: {VALUE: "${EMPTY}"}\n'),True,env='EMPTY=\n')
case('default-empty',service('    environment: {VALUE: "${EMPTY:-literal}"}\n'),True,env='EMPTY=\n')
case('required-message',service('    environment: {VALUE: "${ABSENT:?specific missing message}"}\n'),error='specific missing message')
case('missing-variable',service('    environment: {VALUE: "${ABSENT}"}\n'),error='missing from bound workspace .env')
case('mount-after-expansion-outside',service('    volumes: ["${OUTSIDE}:/data"]\n'),error='解析后路径',env='OUTSIDE=/etc\n')
case('default-command-substitution',service('    environment: {VALUE: "${ABSENT:-$(id)}"}\n'),error='command substitution')
case('default-backtick',service('    environment: {VALUE: "${ABSENT:-`id`}"}\n'),error='backticks')
case('default-nested',service('    environment: {VALUE: "${ABSENT:-${OTHER}}"}\n'),error='nested interpolation')
case('replacement-expression',service('    environment: {VALUE: "${FIXTURE_VALUE/x/y}"}\n'),error='unsupported Compose variable')
case('env-command-substitution',service('    environment: {VALUE: "${BAD}"}\n'),error='command substitution',env='BAD=$(id)\n')
case('build-root',service('    build: {context: /}\n'),error='build resolved path')
case('build-parent',service('    build: {context: ../}\n'),error='build resolved path')
case('dockerfile-outside',service('    build: {context: ., dockerfile: /etc/hosts}\n'),error='build resolved path')
case('workspace-build-default',service('    build: {context: ., dockerfile: "${FILE:-Dockerfile}", args: {VALUE: "${ABSENT:-literal}"}}\n'),True)
case('workspace-create',service('    volumes: [{type: bind, source: ./created/nested, target: /data, bind: {create_host_path: true}}]\n'),True)
assert not (work/'created').exists(), 'planning must not create directories before approval'
case('outside-create',service('    volumes: [{type: bind, source: /tmp/escape, target: /data, bind: {create_host_path: true}}]\n'),error='解析后路径')
case('outside-create-relative',service('    volumes: [{type: bind, source: ../escape, target: /data, bind: {create_host_path: true}}]\n'),error='解析后路径')
(work/'link').symlink_to(root,target_is_directory=True)
case('symlink-create',service('    volumes: [{type: bind, source: ./link/missing, target: /data, bind: {create_host_path: true}}]\n'),error='解析后路径')
case('include',service('')+'include: other.yml\n',error='Compose')
case('extends',service('    extends: other.yml\n'),error='allowlist')
case('external-network',service('')+'networks:\n  forbidden:\n    external: true\n',error="External network 'forbidden' at line 5")
case('ignored-name','name: untrusted-project\n'+service(''),True,error='top-level name ignored, project derived from workspace identity')
case('literal-non-path',service('    environment: {VALUE: /outside/literal}\n    labels: {value: /outside/literal}\n'),True)
case('no-host-env-array',service('    environment: [HOME]\n'),error='host environment inheritance forbidden')
case('no-host-env-null',service('    environment: {HOME: null}\n'),error='host environment inheritance forbidden')
case('no-host-build-args',service('    build: {context: ., args: [HOME]}\n'),error='build resolved path')
case('expanded-total-cap',service('    environment: {A: "${BIG}", B: "${BIG}", C: "${BIG}", D: "${BIG}", E: "${BIG}"}\n'),error='expanded Compose total exceeds byte limit',env='BIG='+'x'*262144+'\n')
case('privileged-stays-denied' ,service('    privileged: true\n'),error='privilege-or-device')
case('external-volume-stays-denied',service('')+'volumes: {external: {external: true}}\n')
(work/'.env').unlink();(root/'outside.env').write_text('FIXTURE_VALUE=outside\n');(work/'.env').symlink_to(root/'outside.env')
(work/'case.yaml').write_text(service('    environment: {VALUE: "${FIXTURE_VALUE}"}\n'))
p=subprocess.run([str(host),str(work),'case.yaml'],capture_output=True,text=True,timeout=15)
rows.append(dict(case='env-symlink-outside',exit_code=p.returncode,receipt=p.stdout,diagnostics=p.stderr));assert p.returncode==1 and '.env must be' in p.stdout,rows[-1]
print(json.dumps(rows,indent=2))
