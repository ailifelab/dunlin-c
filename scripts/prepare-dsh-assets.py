#!/usr/bin/env python3
"""Build-only packaging of pinned optional hosts; never launches a plugin/engine."""
from pathlib import Path
import shutil,json,hashlib,sys,subprocess,argparse
root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('destination',nargs='?',default='build/v51/dsh-assets')
parser.add_argument('--linux-arch',choices=['arm64','x64'],help='resolve npm native modules for a glibc Linux target')
parser.add_argument('--isolated-work',help='use a dedicated Linux toolchain and browser output directory under build/')
parser.add_argument('--dsh-version',choices=['0.2.1-rc.3','0.2.1-rc.4'],default='0.2.1-rc.3')
parser.add_argument('--macos-manifest-tool',type=Path,help='use the native manifest generator for normal macOS Xcode assets')
args=parser.parse_args()
if args.isolated_work and not args.linux_arch:
 parser.error('--isolated-work requires --linux-arch')
isolated_work=(root/args.isolated_work).resolve() if args.isolated_work else None
if isolated_work and (not isolated_work.is_relative_to(root/'build') or isolated_work==root/'build'):
 parser.error('--isolated-work must be a dedicated directory under build/')
dest=(root/args.destination).resolve()
assert dest.is_relative_to(root/'build') and dest != root/'build'
pin=json.loads((root/'compat/dsh/pin.json').read_text())
alternate=args.dsh_version!=pin['dsh']
if args.macos_manifest_tool and (sys.platform!='darwin' or args.linux_arch or alternate):
 parser.error('--macos-manifest-tool requires the normal pinned macOS asset build')
toolchain_lock=root/'hosts/node-dsh/toolchain-lock.json'
if alternate:
 release=json.loads((root/'compat/dsh/release-rc4.json').read_text())
 assert release['dsh']==args.dsh_version
 toolchain_lock=root/release['toolchainLock']
 assert hashlib.sha256(toolchain_lock.read_bytes()).hexdigest()==release['toolchainLockSha256']
 pin.update(dsh=release['dsh'],commit=release['commit'])
if args.linux_arch or alternate:
 import os,tempfile
 target=dest
 target.parent.mkdir(parents=True,exist_ok=True)
 # Build the manifest exclusively from fresh, explicitly copied files. An
 # abandoned local log or unrelated asset in an old build must never ship.
 if target.exists() and any(target.iterdir()):
  old=target/'assets.json'
  if not old.is_file() or old.is_symlink():raise SystemExit('Unmanaged asset destination: '+str(target))
  previous=json.loads(old.read_text())
  valid={entry['path'] for entry in previous.get('files',[])}|{'assets.json'}
  if previous.get('protocol')!='dunlin.dsh.assets' or previous.get('commit')!=pin['commit'] or any(p.is_symlink() or (p.is_file() and str(p.relative_to(target)) not in valid) for p in target.rglob('*')):
   raise SystemExit('Unmanaged files in asset destination: '+str(target))
 stage=tempfile.TemporaryDirectory(prefix='.dsh-assets-',dir=target.parent)
 dest=Path(stage.name)/'assets'
compiler=root/'build/v51/dsh-toolchain-v2'
if alternate:
 compiler=Path(stage.name)/'toolchain'
elif args.linux_arch:
 compiler=(isolated_work or root/'build/linux-assets')/('toolchain-'+args.linux_arch)
if args.linux_arch:
 runtime_target={'os':'linux','cpu':args.linux_arch,'libc':'glibc'}
else:
 os_name,cpu=json.loads(subprocess.check_output(['node','-p','JSON.stringify([process.platform,process.arch])']))
 runtime_target={'os':os_name,'cpu':cpu}
locked=toolchain_lock.read_bytes()
toolchain_packages=json.loads(locked)['packages']

def missing_toolchain_package():
 # npm can succeed after skipping a target-specific optional dependency.
 for relative,metadata in toolchain_packages.items():
  selectors={key:metadata[key] for key in ('os','cpu','libc') if metadata.get(key)}
  if relative!='node_modules/esbuild' and (
      not selectors or any(runtime_target.get(key) not in values for key,values in selectors.items())):
   continue
  installed=compiler/relative/'package.json'
  try:
   if json.loads(installed.read_text()).get('version')==metadata['version']:
    continue
  except (FileNotFoundError, json.JSONDecodeError):
   pass
  return relative+'@'+metadata['version']
 return None

installed_lock=compiler/'package-lock.json'
if (args.linux_arch or alternate or not installed_lock.is_file()
    or installed_lock.read_bytes()!=locked or missing_toolchain_package()):
 compiler.mkdir(parents=True,exist_ok=True)
 if alternate:
  dependencies=toolchain_packages['']['dependencies']
  (compiler/'package.json').write_text(json.dumps({'private':True,'dependencies':dependencies},indent=2)+'\n')
 else:
  shutil.copyfile(root/'hosts/node-dsh/toolchain-package.json',compiler/'package.json')
 installed_lock.write_bytes(locked)
 platform=['--os=linux','--cpu='+args.linux_arch,'--libc=glibc'] if args.linux_arch else []
 cache=Path(stage.name)/'npm-cache' if alternate else (
  isolated_work/'npm-cache' if isolated_work else root/'build/v51/dsh-dependency-cache')
 subprocess.run(['npm','ci','--prefix',str(compiler),*platform,'--ignore-scripts','--no-audit','--no-fund','--userconfig','/dev/null','--cache',str(cache)],check=True)
assert installed_lock.read_bytes()==locked,'Rebuild the pinned optional host toolchain'
missing=missing_toolchain_package()
if missing:
 raise SystemExit('Missing or incompatible target toolchain package: '+missing)
# This is a build-time dependency, independent of the opt-in runtime engine.
web=root/'build/v51/dsh-web-toolchain-v2'
lock=root/'compat/dsh/web/package-lock.json'
npm_web=['npm','ci','--ignore-scripts','--no-audit','--no-fund','--userconfig','/dev/null',
         '--cache',str(root/'build/v51/dsh-dependency-cache')]
if args.macos_manifest_tool:
 import tempfile
 manifest_tool=str(args.macos_manifest_tool.resolve())
 native_lock=[str(lock),runtime_target['cpu']]
 check=subprocess.run([manifest_tool,'check-web-cache',str(web),*native_lock])
 if check.returncode==3:
  with tempfile.TemporaryDirectory(prefix='.dsh-web-toolchain-',dir=web.parent) as scratch:
   candidate=Path(scratch)/'web'
   candidate.mkdir()
   shutil.copyfile(root/'compat/dsh/web/package.json',candidate/'package.json')
   shutil.copyfile(lock,candidate/'package-lock.json')
   subprocess.run([*npm_web,'--prefix',str(candidate)],check=True)
   subprocess.run([manifest_tool,'publish-web-cache',str(candidate),str(web),*native_lock],check=True)
 else:
  check.check_returncode()
elif not (web/'package-lock.json').exists() or (web/'package-lock.json').read_bytes()!=lock.read_bytes() or not (web/'node_modules/react/package.json').exists():
 web.mkdir(parents=True,exist_ok=True)
 shutil.copyfile(root/'compat/dsh/web/package.json',web/'package.json');shutil.copyfile(lock,web/'package-lock.json')
 subprocess.run([*npm_web,'--prefix',str(web)],check=True)
browser_out=Path(stage.name)/'web' if alternate else (
 (isolated_work or root/'build/linux-assets')/('web-'+args.linux_arch)
 if args.linux_arch else root/'build/v51/dsh-web-runtime')
if args.macos_manifest_tool:
 browser_out=dest.parent/'dsh-web-runtime'
web_command=['node',str(root/'scripts/build-dsh-web.mjs'),str(web),str(browser_out)]
if args.linux_arch:web_command.append('linux')
subprocess.run(web_command,cwd=root,check=True)
dest.mkdir(parents=True,exist_ok=True)
(dest/'web').mkdir(parents=True,exist_ok=True)
shutil.copyfile(browser_out/'runtime.js',dest/'web/runtime.js')
shutil.copyfile(browser_out/'runtime.css',dest/'web/runtime.css')
shutil.copyfile(root/'compat/dsh/web/pin.json',dest/'web/pin.json')
# Match the immutable image workbench's embedded tldraw SDK exactly.
notices=dest/'web/licenses';notices.mkdir(exist_ok=True)
if args.macos_manifest_tool:
 subprocess.run([str(args.macos_manifest_tool.resolve()),'canvas-assets',str(web),
                 str(root/'compat/dsh/web'),str(dest/'web')],check=True)
else:
 canvas_pin=json.loads((root/'compat/dsh/web/static-assets.json').read_text());canvas_notice=root/'compat/dsh/web'/canvas_pin['notice']
 assert hashlib.sha256(canvas_notice.read_bytes()).hexdigest()==canvas_pin['notice_sha256']
 assert json.loads(lock.read_text())['packages']['node_modules/@tldraw/assets']['integrity']==canvas_pin['integrity']
 canvas_assets=web/'node_modules/@tldraw/assets'
 assert json.loads((canvas_assets/'package.json').read_text())['version']=='5.3.0'
 canvas_dest=dest/'web/tldraw/5.3.0';canvas_dest.mkdir(parents=True,exist_ok=True)
 for directory in ['fonts','icons','translations','embed-icons','watermarks']:
  if (canvas_assets/directory).is_dir():shutil.copytree(canvas_assets/directory,canvas_dest/directory,dirs_exist_ok=True,ignore=shutil.ignore_patterns('.DS_Store'))
 shutil.copyfile(canvas_notice,notices/'tldraw-5.3.0-LICENSE.md')
 shutil.copyfile(root/'compat/dsh/web/static-assets.json',notices/'tldraw-assets-provenance.json')

for name in ['react','react-dom','use-sync-external-store']:
 shutil.copyfile(web/'node_modules'/name/'LICENSE',dest/'web'/(name+'-LICENSE.txt'))
shutil.copyfile(root/'compat/dsh/web/vendor/ui-slots/LICENSE',dest/'web/DSH-LICENSE.txt')
# Retain notices for every locked browser dependency, including embedded fonts.
if args.macos_manifest_tool:
 subprocess.run([str(args.macos_manifest_tool.resolve()),'notices',str(web),str(lock),str(notices)],check=True)
else:
 packages=json.loads(lock.read_text())['packages'];licenses=[]
 for relative,metadata in packages.items():
  if not relative:continue
  directory=web/relative
  if not directory.is_dir():continue
  name=relative.replace('node_modules/','').replace('/','__')
  files=[]
  for item in directory.iterdir():
   if item.is_file() and item.name.lower().startswith(('license','licence','copying','notice')):
    output=notices/(name+'__'+item.name);shutil.copyfile(item,output);files.append(output.name)
  licenses.append({'package':relative,'version':metadata.get('version'),'license':metadata.get('license'),'files':files})
 (notices/'index.json').write_text(json.dumps(licenses,indent=2)+'\n')

shutil.copytree(root/'compat/dsh/vendor',dest/'compat/dsh/vendor',dirs_exist_ok=True,ignore=shutil.ignore_patterns('.DS_Store'))
if alternate:
 (dest/'compat/dsh/pin.json').write_text(json.dumps(pin,ensure_ascii=False,indent=2)+'\n')
else:
 shutil.copyfile(root/'compat/dsh/pin.json',dest/'compat/dsh/pin.json')
(dest/'hosts/node-dsh').mkdir(parents=True,exist_ok=True)
for source in (root/'hosts/node-dsh').glob('*.mjs'):shutil.copyfile(source,dest/'hosts/node-dsh'/source.name)
(dest/'hosts/python').mkdir(parents=True,exist_ok=True)
for source in (root/'hosts/python').glob('*.py'):shutil.copyfile(source,dest/'hosts/python'/source.name)
shutil.copytree(compiler/'node_modules',dest/'toolchain/node_modules',dirs_exist_ok=True,ignore=shutil.ignore_patterns('.bin','.DS_Store'))
shutil.copyfile(compiler/'package.json',dest/'toolchain/package.json')
shutil.copyfile(compiler/'package-lock.json',dest/'toolchain/package-lock.json')
# Finder can rewrite this metadata at any time. It is neither code nor a build
# input: omit it from identity and remove copies left by an earlier build.
for metadata in dest.rglob('.DS_Store'):
 if metadata.is_file():metadata.unlink()
manifest={'protocol':'dunlin.dsh.assets','commit':pin['commit'],'compiler':'esbuild@0.28.2','node':'26.13.0'}
if args.macos_manifest_tool:
 subprocess.run([str(args.macos_manifest_tool.resolve()),str(dest),str(dest/'assets.json'),
                 manifest['commit'],manifest['compiler'],manifest['node']],check=True)
else:
 manifest['files']=[{'path':str(p.relative_to(dest)),'sha256':hashlib.sha256(p.read_bytes()).hexdigest()} for p in sorted(dest.rglob('*')) if p.is_file() and p.name not in ('assets.json','.DS_Store')]
 if alternate:manifest['dsh']=pin['dsh']
 (dest/'assets.json').write_text(json.dumps(manifest,indent=2)+'\n')
if args.linux_arch:
 # Reject previously populated destinations containing foreign package trees,
 # even if an incremental copy left the correct binary alongside them.
 import struct
 for relative,metadata in toolchain_packages.items():
  if not relative or not (dest/'toolchain'/relative).exists():continue
  for key,expected in [('os','linux'),('cpu',args.linux_arch),('libc','glibc')]:
   if metadata.get(key) and expected not in metadata[key]:raise SystemExit('Foreign native npm module: '+relative)
 binary=dest/'toolchain/node_modules/@esbuild'/('linux-'+args.linux_arch)/'bin/esbuild'
 native_header=binary.read_bytes()[:20]
 if native_header[:4]!=b'\x7fELF' or len(native_header)<20 or struct.unpack_from('<H',native_header,18)[0]!={'arm64':183,'x64':62}[args.linux_arch]:
  raise SystemExit('Target esbuild is missing or has the wrong machine type')
 binary.chmod(0o755)
if args.linux_arch or alternate:
 if target.exists():
  old=Path(stage.name)/'previous'
  os.rename(target,old)
  try:os.rename(dest,target)
  except BaseException:
   os.rename(old,target)
   raise
 else:os.rename(dest,target)
 stage.cleanup()
 dest=target
print(dest)
