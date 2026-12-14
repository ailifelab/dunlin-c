#!/usr/bin/env python3
"""Sign an owned desktop app with the stable installed Developer ID identity.

No credential export, Keychain ACL change, launch or user-data access. Signing
and local verification do not establish notarization or native acceptance.
"""
import argparse,datetime,hashlib,json,pathlib,plistlib,re,shutil,subprocess,sys,tempfile
from macos_vault_profile import COMMAND_APP_ID, read_vault_profile
from macos_project_command_bundle import EXECUTABLES, project_command_bundle, signing_commands, verify_project_command
from macos_workspace_runner import HELPERS, helper_file, seal_helper, verify_digest, verify_helper
root=pathlib.Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__);p.add_argument('app',type=pathlib.Path);p.add_argument('--report',required=True,type=pathlib.Path);p.add_argument('--expected-executable');p.add_argument('--vault-profile',type=pathlib.Path);p.add_argument('--command-vault-profile',type=pathlib.Path)
p.add_argument('--reuse-extension-assets-from', type=pathlib.Path, metavar='PRIOR_APP')
p.add_argument('--reuse-extension-assets-report', type=pathlib.Path, metavar='PRIOR_SIGNING_REPORT')
p.add_argument('--reuse-extension-assets-report-sha256', metavar='PRIOR_SIGNING_REPORT_SHA256')
a=p.parse_args()
reuse_inputs=(a.reuse_extension_assets_from,a.reuse_extension_assets_report,a.reuse_extension_assets_report_sha256)
if any(v is not None for v in reuse_inputs) and not all(v is not None for v in reuse_inputs):
 p.error('ExtensionAssets reuse requires prior app, signing report and pinned report SHA-256')
app=a.app.resolve();report=a.report.resolve()
if sys.platform!='darwin' or app.suffix!='.app' or not any(app.is_relative_to(root/x) for x in ['build','dist']):p.error('owned macOS build/dist app required')
if not report.is_relative_to(root/'reports') or report.exists():p.error('new report under reports required')
embedded_profile=app/'Contents/embedded.provisionprofile'
if embedded_profile.exists() or embedded_profile.is_symlink():
 p.error('signing requires a clean app without an embedded profile')
command_bundle=app/'Contents/Helpers/Dunlin Command.app'
if command_bundle.is_symlink() or command_bundle.exists() or command_bundle.resolve()!=command_bundle:
 p.error('signing requires a clean nested Command destination')
info=plistlib.loads((app/'Contents/Info.plist').read_bytes());identifier=info.get('CFBundleIdentifier');assert identifier=='org.dunlin.desktop'
if a.expected_executable and info.get('CFBundleExecutable')!=a.expected_executable:p.error('bundle entry does not match the intended compiled executable')
command_entry=app/'Contents/MacOS/dunlin'
host_broker=app/'Contents/Helpers/dunlin-docker-broker'
ssh_broker=app/'Contents/Helpers/dunlin-ssh-broker'
if info['CFBundleExecutable']!='dunlin':
 if command_entry.exists() or command_entry.is_symlink():
  if (command_entry.is_symlink() or command_entry.resolve()!=command_entry or
      not command_entry.is_file() or command_entry.stat().st_nlink!=1):
   p.error('invalid embedded Command path')
running=subprocess.check_output(['ps','-axo','comm='],text=True).splitlines()
if any(x.startswith((str(app)+'/Contents/MacOS/',str(app)+'/Contents/Helpers/')) for x in running):p.error('app is running; do not mutate it')
identities=subprocess.check_output(['security','find-identity','-v','-p','codesigning'],text=True)
found=re.findall(r'^\s*\d+\)\s+([A-F0-9]{40})\s+"Developer ID Application:[^\r\n"]*\(([A-Z0-9]{10})\)"',identities,re.M)
if len(found)!=1:p.error('exactly one installed valid Developer ID Application identity required')
signing_identity,team=found[0]
profile=None
command_profile=None
if a.command_vault_profile:
 if not a.vault_profile or info['CFBundleExecutable']=='dunlin' or not command_entry.is_file():
  p.error('Command profile requires a Copilot profile and the embedded Command executable')
if a.vault_profile:
 try:
  profile=read_vault_profile(a.vault_profile,team,signing_identity)
  if a.command_vault_profile:
   command_profile=read_vault_profile(a.command_vault_profile,team,signing_identity,COMMAND_APP_ID)
 except (ValueError,OSError,subprocess.CalledProcessError) as error:
  p.error(str(error))

result={'at':datetime.datetime.now(datetime.timezone.utc).isoformat(),'app':str(app.relative_to(root)),'identifier':identifier,'certificate_sha1':signing_identity,'commands':[],'limits':'Stable Developer ID signing and local verification only. No notarization, credential ACL change or product acceptance.'}
asset_relative=pathlib.Path('Contents/Resources/ExtensionAssets')
asset_root=app/asset_relative
asset_manifest=asset_root/'assets.json'
assets=json.loads(asset_manifest.read_text()) if asset_manifest.exists() else None
if assets:
 for item in assets['files']:
  path=asset_root/item['path']
  if not path.resolve().is_relative_to(asset_root) or not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest()!=item['sha256']:
   p.error('asset identity mismatch before signing: '+item['path'])
magic={b'\xcf\xfa\xed\xfe',b'\xce\xfa\xed\xfe',b'\xfe\xed\xfa\xcf',b'\xfe\xed\xfa\xce',b'\xca\xfe\xba\xbe',b'\xbe\xba\xfe\xca',b'\xca\xfe\xba\xbf',b'\xbf\xba\xfe\xca'}
nested=[]
helpers={path:helper for helper in HELPERS if (path:=helper_file(app,helper))}
project_command=project_command_bundle(app)
if project_command:verify_project_command(project_command)
for path,helper in helpers.items():
 verify_helper(path,helper)
 verify_digest(app,path,helper)
# Pinned optional-host native dependencies. These are build executables or Node
# libraries, not new permission grants. No camera/JIT/unsigned-memory entitlement
# is added to them; a future native dependency requires its own reviewed policy.
native_policies={
 'toolchain/node_modules/@esbuild/darwin-arm64/bin/esbuild':'esbuild',
 'toolchain/node_modules/@deepseek-ai/node-addon-system-darwin-arm64/bin/system.node':'system-addon',
 'toolchain/node_modules/@koromix/koffi-darwin-arm64/darwin_arm64/koffi.node':'koffi-addon',
 'toolchain/node_modules/@img/sharp-darwin-arm64/lib/sharp-darwin-arm64-0.35.5.node':'sharp-addon',
 'toolchain/node_modules/@img/sharp-libvips-darwin-arm64/lib/libvips-cpp.8.18.7.dylib':'libvips',
 'toolchain/node_modules/node-addon-require-builtin-darwin-arm64/prebuilt/darwin-arm64-napi-v9.node':'require-builtin-addon',
}

def verified_asset_files(tree,manifest):
 if tree.resolve(strict=True)!=tree or manifest.get('protocol')!='dunlin.dsh.assets':
  raise ValueError('invalid ExtensionAssets reuse tree')
 files={}
 for item in manifest['files']:
  name=item['path'];relative=pathlib.PurePosixPath(name)
  path=tree/relative
  if (not name or relative.is_absolute() or relative.as_posix()!=name or '..' in relative.parts or
      '\\' in name or name=='assets.json' or name in files or path.resolve(strict=True)!=path or
      not path.is_file() or path.stat().st_nlink!=1 or
      hashlib.sha256(path.read_bytes()).hexdigest()!=item['sha256']):
   raise ValueError('invalid ExtensionAssets reuse member: '+name)
  files[name]=item
 actual=set()
 for path in tree.rglob('*'):
  if path.is_symlink() or not (path.is_dir() or path.is_file()):
   raise ValueError('unsupported ExtensionAssets reuse member: '+path.relative_to(tree).as_posix())
  if path.is_file():actual.add(path.relative_to(tree).as_posix())
 if actual!=set(files)|{'assets.json'}:
  raise ValueError('ExtensionAssets reuse requires a complete asset manifest')
 return files

def reuse_signature(path,identifier,certificate,deep=False):
 requirement=(f'anchor apple generic and identifier "{identifier}" and certificate leaf[subject.OU] = "{team}" '
              'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists '
              f'and certificate leaf = H"{certificate}"')
 for command in (['codesign','--verify','--strict',*(['--deep'] if deep else []),'-R='+requirement,str(path)],
                 ['codesign','--display','--verbose=2',str(path)]):
  checked=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
  result['commands'].append({'command':command,'exit_code':checked.returncode,'output':checked.stdout})
  if checked.returncode:raise ValueError('prior signing identity or integrity check failed: '+str(path))
 if not re.search(r'\bflags=0x[0-9a-f]+\([^\n)]*\bruntime\b',checked.stdout) or 'Timestamp=' not in checked.stdout:
  raise ValueError('prior Developer ID signature lacks hardened runtime or secure timestamp')

def reuse_extension_assets():
 prior=a.reuse_extension_assets_from.resolve(strict=True)
 prior_report=a.reuse_extension_assets_report.resolve(strict=True)
 if (prior.suffix!='.app' or prior.is_relative_to(app) or app.is_relative_to(prior) or
     not any(prior.is_relative_to(root/name) for name in ('build','dist')) or
     not prior_report.is_relative_to(root/'reports')):
  raise ValueError('ExtensionAssets reuse requires an owned prior bundle and retained signing report')
 proof=prior_report.read_bytes()
 proof_digest=hashlib.sha256(proof).hexdigest()
 if proof_digest!=a.reuse_extension_assets_report_sha256:
  raise ValueError('prior signing report hash mismatch')
 recorded=json.loads(proof)
 certificate=recorded.get('certificate_sha1','')
 if (recorded.get('status')!='pass' or recorded.get('identifier')!=identifier or
     not re.fullmatch('[0-9a-fA-F]{40}',certificate)):
  raise ValueError('prior signing report has no verified Developer ID identity')
 reuse_signature(prior,identifier,certificate,deep=True)
 prior_info=plistlib.loads((prior/'Contents/Info.plist').read_bytes())
 entry=prior/'Contents/MacOS'/info['CFBundleExecutable']
 if (prior_info.get('CFBundleExecutable')!=info['CFBundleExecutable'] or entry.resolve(strict=True)!=entry or
     hashlib.sha256(entry.read_bytes()).hexdigest()!=recorded.get('executable_sha256')):
  raise ValueError('prior bundle executable does not match pinned signing report')
 prior_assets=prior/asset_relative
 prior_manifest=prior_assets/'assets.json'
 if prior_manifest.resolve(strict=True)!=prior_manifest:
  raise ValueError('prior ExtensionAssets manifest must be a direct bundle file')
 prior_bytes=prior_manifest.read_bytes()
 earlier=json.loads(prior_bytes)
 current_files=verified_asset_files(asset_root,assets or {})
 prior_files=verified_asset_files(prior_assets,earlier)
 if (current_files.keys()!=prior_files.keys() or
     {k:v for k,v in assets.items() if k!='files'}!={k:v for k,v in earlier.items() if k!='files'}):
  raise ValueError('ExtensionAssets runtime changed, existing signing policy cannot be reused')
 recorded_code={row['path']:row for row in recorded['nested_code']}
 reuse=[]
 provenance=[]
 for name,current in current_files.items():
  old=prior_files[name];path=asset_root/name;previous=prior_assets/name
  if ((path.stat().st_mode & 0o777)!=(previous.stat().st_mode & 0o777) or
      {k:v for k,v in current.items() if k!='sha256'}!={k:v for k,v in old.items() if k!='sha256'}):
   raise ValueError('ExtensionAssets member metadata changed: '+name)
  relative=(asset_relative/name).as_posix()
  source=recorded_code.get(relative,{})
  policy=native_policies.get(name)
  same_bytes=current['sha256']==old['sha256']
  if same_bytes and not policy:continue
  if not policy or old['sha256']!=source.get('signed_sha256'):
   raise ValueError('ExtensionAssets signing proof does not match: '+name)
  if not same_bytes and current['sha256']!=source.get('source_sha256'):
   raise ValueError('ExtensionAssets payload changed: '+name)
  reuse_signature(previous,'org.dunlin.optional.'+policy,certificate)
  provenance.append(dict(source,reused=True))
  if not same_bytes:reuse.append((previous,path,source))
 for previous,path,source in reuse:
  shutil.copyfile(previous,path)
  if hashlib.sha256(path.read_bytes()).hexdigest()!=source['signed_sha256']:
   raise ValueError('retained signed ExtensionAssets copy changed: '+str(path))
 asset_manifest.write_bytes(prior_bytes)
 result['extension_assets_reuse']={'prior_app':str(prior.relative_to(root)),
  'signing_report':str(prior_report.relative_to(root)),'signing_report_sha256':proof_digest,
  'manifest_sha256':hashlib.sha256(prior_bytes).hexdigest(),'reused_count':len(reuse)}
 return provenance

try:
 result['nested_code']=reuse_extension_assets() if a.reuse_extension_assets_from else []
except (ValueError,OSError,KeyError,subprocess.SubprocessError) as error:
 p.error(str(error))

for path in sorted(app.rglob('*')):
 if not path.is_file():continue
 if not path.resolve().is_relative_to(app):p.error('bundle file escapes app')
 with path.open('rb') as stream:is_code=stream.read(4) in magic
 if not is_code or path==app/'Contents/MacOS'/info['CFBundleExecutable']:continue
 if project_command and path.parent==project_command/'Contents/MacOS' and path.name in EXECUTABLES:continue
 if path.stat().st_nlink!=1:p.error('nested code has shared hardlinks')
 if path in helpers:
  nested.append((path,hashlib.sha256(path.read_bytes()).hexdigest(),helpers[path].name,None))
  continue
 if path==command_entry:
  nested.append((path,hashlib.sha256(path.read_bytes()).hexdigest(),'command',None))
  continue
 if path==host_broker:
  # Existing unsandboxed host broker, exactly the identifier already required
  # by the native loader. No entitlement or protocol expansion.
  checked=subprocess.run(['codesign','--verify','--strict',
      '-R=identifier "org.dunlin.desktop.docker-broker"',str(path)],
      stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
  if checked.returncode:p.error('invalid existing Docker broker signature')
  claims=subprocess.run(['codesign','-d','--entitlements','-','--xml',str(path)],
      stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  if claims.returncode or (claims.stdout and plistlib.loads(claims.stdout)):
   p.error('Docker broker must not acquire entitlements')
  nested.append((path,hashlib.sha256(path.read_bytes()).hexdigest(),'docker-broker',None))
  continue
 if path==ssh_broker:
  # Dedicated unsandboxed SSH capability at the exact native loader path/ID.
  # Validate its existing signature and require an empty entitlement set.
  checked=subprocess.run(['codesign','--verify','--strict',
      '-R=identifier "org.dunlin.desktop.ssh-broker"',str(path)],
      stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
  if checked.returncode:p.error('invalid existing SSH broker signature')
  claims=subprocess.run(['codesign','-d','--entitlements','-','--xml',str(path)],
      stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  if claims.returncode or (claims.stdout and plistlib.loads(claims.stdout)):
   p.error('SSH broker must not acquire entitlements')
  nested.append((path,hashlib.sha256(path.read_bytes()).hexdigest(),'ssh-broker',None))
  continue
 metadata=subprocess.run(['codesign','-d','--verbose=2',str(path)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
 if metadata.returncode==0 and 'Authority=Developer ID Application:' in metadata.stdout and 'runtime' in metadata.stdout:
  if subprocess.run(['codesign','--verify','--strict',str(path)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT).returncode:
   p.error('invalid existing nested signature')
  continue
 asset=path.relative_to(asset_root).as_posix() if path.is_relative_to(asset_root) else None
 policy=native_policies.get(asset)
 if policy is None:
  p.error('unsigned nested executable needs an explicit signing policy: '+path.relative_to(app).as_posix())
 if asset and not assets:p.error('nested helper asset manifest missing')
 nested.append((path,hashlib.sha256(path.read_bytes()).hexdigest(),policy,asset))
default_entitlements=root/'dunlin-copilot/macos/Configuration/DunlinCopilot.entitlements'
signing_entitlements=str(default_entitlements)
commands=[['codesign','--force','--options','runtime','--timestamp','--identifier',identifier,'--entitlements',signing_entitlements,'--sign',signing_identity,str(app)],['codesign','--verify','--deep','--strict','--verbose=2',str(app)],['codesign','-d','-r-','--verbose=2',str(app)],['codesign','-d','-r-','--verbose=2',str(app/'Contents/MacOS'/info['CFBundleExecutable'])]]
try:
 if command_profile:
  if not any(path==command_entry for path,_,_,_ in nested):
   raise RuntimeError('embedded Command must be a Mach-O executable')
  with tempfile.TemporaryDirectory(dir=app.parent,prefix='.command-sign-') as directory:
   stage=pathlib.Path(directory)
   launcher=stage/'dunlin'
   staged_bundle=stage/command_bundle.name
   contents=staged_bundle/'Contents'
   executable=contents/'MacOS/dunlin'
   executable.parent.mkdir(parents=True)
   shutil.copy2(command_entry,executable)
   (contents/'Info.plist').write_bytes(plistlib.dumps(dict(
       CFBundleIdentifier=COMMAND_APP_ID,CFBundleExecutable='dunlin',
       CFBundleName='Dunlin Command',CFBundlePackageType='APPL',
       CFBundleVersion=info['CFBundleVersion'])))
   nested_profile=contents/'embedded.provisionprofile'
   nested_profile.write_bytes(command_profile.content)
   grants=stage/'command.entitlements'
   grants.write_bytes(plistlib.dumps(command_profile.entitlements))
   subprocess.run(['xcrun','clang','-std=c11','-D_DARWIN_C_SOURCE',
                   '-mmacosx-version-min=26.0','-Werror',
                   str(root/'scripts/macos-embedded-command.c'),'-o',launcher],check=True)
   subprocess.run(['codesign','--force','--options','runtime','--timestamp','--identifier',COMMAND_APP_ID,
                   '--entitlements',grants,'--sign',signing_identity,staged_bundle],check=True)
   subprocess.run(['codesign','--verify','--strict','-R=anchor apple generic and identifier "org.dunlin.command"',
                   staged_bundle],check=True)
   claims=subprocess.check_output(['codesign','-d','--entitlements','-','--xml',staged_bundle],
                                  stderr=subprocess.PIPE)
   if (plistlib.loads(claims)!=command_profile.entitlements or
       nested_profile.read_bytes()!=command_profile.content):
    raise RuntimeError('signed Command vault claims or embedded profile differ from preflight')
   command_bundle.parent.mkdir(exist_ok=True)
   staged_bundle.rename(command_bundle)
   try:
    launcher.replace(command_entry)
   except OSError:
    command_bundle.rename(staged_bundle)
    raise
  result['command_profile_sha256']=hashlib.sha256(command_profile.content).hexdigest()
 for path,before,policy,asset in nested:
  nested_identifier='org.dunlin.optional.'+policy if asset else 'org.dunlin.desktop.command'
  entitlements=[]
  if path in helpers:
   nested_identifier=helpers[path].identifier
   entitlements=['--entitlements',str(helpers[path].entitlements)]
  if path==host_broker:nested_identifier='org.dunlin.desktop.docker-broker' 
  if path==ssh_broker:nested_identifier='org.dunlin.desktop.ssh-broker'
  command=['codesign','--force','--options','runtime','--timestamp','--identifier',nested_identifier,*entitlements,'--sign',signing_identity,str(path)]
  run=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
  result['commands'].append({'command':command,'exit_code':run.returncode,'output':run.stdout})
  if run.returncode:raise RuntimeError('nested signing failed')
  requirement=f'-R=anchor apple generic and identifier "{nested_identifier}"'
  for command in [['codesign','--verify','--strict',requirement,str(path)],['codesign','-d','--verbose=2',str(path)]]:
   checked=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
   result['commands'].append({'command':command,'exit_code':checked.returncode,'output':checked.stdout})
   if checked.returncode:raise RuntimeError('nested signature verification failed')
  if 'Authority=Developer ID Application:' not in checked.stdout or 'runtime' not in checked.stdout:
   raise RuntimeError('nested helper lacks Developer ID hardened runtime')
  if path in helpers:verify_helper(path,helpers[path])
  after=hashlib.sha256(path.read_bytes()).hexdigest()
  result['nested_code'].append({'path':str(path.relative_to(app)),'source_sha256':before,'signed_sha256':after})
  if asset:
   item=next((v for v in assets['files'] if v['path']==asset),None)
   if item is None:raise RuntimeError('nested helper missing from asset manifest')
   item['sha256']=after
 if any(asset for _,_,_,asset in nested):asset_manifest.write_text(json.dumps(assets,indent=2)+'\n')
 if project_command:
  for command in signing_commands(project_command,signing_identity,'--timestamp'):
   run=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
   result['commands'].append({'command':command,'exit_code':run.returncode,'output':run.stdout})
   if run.returncode:raise RuntimeError('project command bundle signing failed')
  verify_project_command(project_command)
 for helper in helpers.values():seal_helper(app,helper)
 if profile:
  merged=plistlib.loads(default_entitlements.read_bytes())
  merged.update(profile.entitlements)
  with tempfile.NamedTemporaryFile(dir=app.parent,suffix='.entitlements') as grants:
   grants.write(plistlib.dumps(merged));grants.flush()
   commands[0][commands[0].index('--entitlements')+1]=grants.name
   with embedded_profile.open('xb') as staged_profile:
    staged_profile.write(profile.content)
   result['vault_profile_sha256']=hashlib.sha256(profile.content).hexdigest()
   run=subprocess.run(commands[0],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
   result['commands'].append({'command':commands[0],'exit_code':run.returncode,'output':run.stdout})
   if run.returncode:raise RuntimeError('vault app signing failed')
  commands=commands[1:]
 for command in commands:
  run=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,timeout=90)
  result['commands'].append({'command':command,'exit_code':run.returncode,'output':run.stdout})
  if run.returncode:raise RuntimeError('signing or verification failed')
 result['executable_sha256']=hashlib.sha256((app/'Contents/MacOS'/info['CFBundleExecutable']).read_bytes()).hexdigest()
 if 'Authority=Developer ID Application:' not in result['commands'][-1]['output'] or 'TeamIdentifier=not set' in result['commands'][-1]['output']:raise RuntimeError('actual bundle entry is not Developer ID signed')
 if profile:
  verified=subprocess.check_output(['codesign','-d','--entitlements','-','--xml',str(app)],stderr=subprocess.PIPE)
  if plistlib.loads(verified)!=merged or embedded_profile.read_bytes()!=profile.content:
   raise RuntimeError('signed vault claims or embedded profile differ from preflight')
 result['status']='pass';print('PASS stable Developer ID application signature and local deep/strict verification; no notarization claim')
except BaseException as e:
 result['status']='unverified';result['error']=str(e);raise
finally:
 report.parent.mkdir(parents=True,exist_ok=True);report.write_text(json.dumps(result,indent=2)+'\n')
