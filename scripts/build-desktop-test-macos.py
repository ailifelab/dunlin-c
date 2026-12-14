#!/usr/bin/env python3
"""Owned macOS C service test build. No app/model/user-state launch or reset."""
from pathlib import Path
import subprocess,sys,hashlib,json,platform,datetime,argparse
root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('output',nargs='?',default='build/v51/coretest');parser.add_argument('--sanitize',action='store_true');parser.add_argument('--deps-prefix',type=Path);options=parser.parse_args()
out=(root/options.output).resolve()
assert out.is_relative_to(root/'build') and platform.system()=='Darwin'
out.mkdir(parents=True,exist_ok=True)
sanitize=options.sanitize
flags=['-O1','-g','-fno-omit-frame-pointer','-fsanitize=address,undefined'] if sanitize else []
dependencies=[];dependency_flags=[];json_prefix=Path('/opt/homebrew/opt/json-c');crypto_prefix=Path('/opt/homebrew/opt/openssl@3')
if options.deps_prefix:
 dependency_prefix=options.deps_prefix.resolve();assert dependency_prefix.is_relative_to(root/'build/native-deps')
 stamp=dependency_prefix/'manifest.json';saved=json.loads(stamp.read_text());assert saved['pins']['deployment']=='26.0' and saved['key']['arch']==platform.machine()
 for item in saved['artifacts']:
  path=dependency_prefix/item['path'];assert path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest()==item['sha256'],path
 dependencies=[stamp,root/'vendor/native-macos/pins.json',root/'scripts/build-macos-deps.py',dependency_prefix/'lib/libjson-c.a',dependency_prefix/'lib/libcrypto.a',*dependency_prefix.joinpath('include').rglob('*.h')]
 json_prefix=crypto_prefix=dependency_prefix
 flags=[*(flags or ['-O2','-g']),'-mmacosx-version-min=26.0'];dependency_flags=['JSON_C_PREFIX='+str(dependency_prefix)]
subprocess.run(['make',f'BUILD={out.relative_to(root)}',*dependency_flags,str(out.relative_to(root)/'libdunlin.a'),str(out.relative_to(root)/'libdunlin-kernel.a'),*(['CFLAGS=-std=c11 -Wall -Wextra '+ ' '.join(flags)] if flags else [])],cwd=root,check=True)
media_prefix=Path(subprocess.check_output([sys.executable,'-B',str(root/'scripts/build-media-curl.py')],cwd=root,text=True).strip())
crypto_prefix=root/'build/native-deps/macos26'
dependencies += [media_prefix/'manifest.json',media_prefix/'lib/libcurl.a',crypto_prefix/'lib/libssl.a',crypto_prefix/'lib/libcrypto.a',root/'vendor/media-curl/pin.json',root/'scripts/build-media-curl.py',*media_prefix.joinpath('include').rglob('*.h')]
pcre2_builder=root/'scripts/build-macos-pcre2.py'
pcre2_pin=root/'vendor/native-macos/pcre2.json'
pcre2_prefix=Path(subprocess.check_output([sys.executable,'-B',str(pcre2_builder)],cwd=root,text=True).strip()).resolve(strict=True)
assert pcre2_prefix.is_relative_to(root/'build/native-deps')
pcre2_archive=pcre2_prefix/'lib/libpcre2-8.a'
pcre2_manifest=pcre2_prefix/'manifest.json'
pcre2_key=json.loads(pcre2_manifest.read_text())['key']
pcre2_sources={pcre2_pin:pcre2_key['pin_sha256'],pcre2_builder:pcre2_key['builder_sha256']}
for path,expected in pcre2_sources.items():
 assert hashlib.sha256(path.read_bytes()).hexdigest()==expected,path
dependencies += [*pcre2_sources,pcre2_manifest,
                 pcre2_prefix/'LICENSE',pcre2_prefix/'include/pcre2.h',pcre2_archive]
guest_platform=root/'dunlin-compact/platform/macos'
xml_include=Path(subprocess.check_output(['xcrun','--show-sdk-path'],text=True).strip())/'usr/include/libxml2'
sources=sorted([guest_platform/'worker_guest_bundle.c',guest_platform/'worker_guest_helper.c',*root.joinpath('desktop').glob('*.c'),*root.joinpath('modules').rglob('*.c'),*root.joinpath('compat/dsh').glob('*.c'),*root.joinpath('vendor/libyaml/src').glob('*.c')])
compile_flags=[*flags,'-std=c11','-D_DARWIN_C_SOURCE','-DDUNLIN_WITH_DSH','-Wall','-Wextra',
               '-Iinclude','-Ivendor/libyaml/include','-I'+str(xml_include),
               '-include','modules/config_yaml/build_config.h','-I'+str(json_prefix/'include'),
               '-I'+str(crypto_prefix/'include'),'-I'+str(media_prefix/'include')]
project_files=root/'desktop/project_files.c'
project_object=out/'project_files.o'
project_command=['cc',*compile_flags,'-DDUNLIN_WITH_PCRE2','-I'+str(pcre2_prefix/'include'),
                 '-c',str(project_files.relative_to(root)),'-o',str(project_object)]
subprocess.run(project_command,cwd=root,check=True)
lib=out/'libdunlin-test.dylib'
command=['cc','-dynamiclib',*compile_flags,
         *[str(p.relative_to(root)) for p in sources if p!=project_files],str(project_object),
         str(out/'libdunlin.a'),str(out/'libdunlin-kernel.a'),str(json_prefix/'lib/libjson-c.a'),
         str(media_prefix/'lib/libcurl.a'),str(crypto_prefix/'lib/libssl.a'),
         str(crypto_prefix/'lib/libcrypto.a'),str(pcre2_archive),'-framework','SystemConfiguration',
         '-framework','Security','-framework','CoreFoundation','-framework','CoreServices',
         '-framework','ImageIO','-framework','CoreGraphics','-lsqlite3','-lxml2','-liconv','-lz','-o',str(lib)]
subprocess.run(command,cwd=root,check=True)
plugins=root/'dunlin-compact/plugins'
inputs=[*sources,*root.joinpath('dunlin-compact/platform/macos').glob('worker_guest_*.h'),*root.joinpath('modules').rglob('*.h'),*root.joinpath('modules').rglob('*.inc'),*root.joinpath('vendor/libyaml').rglob('*.h'),root/'vendor/libyaml/pin.json',root/'vendor/libyaml/License',*root.joinpath('desktop').glob('*.h'),*root.joinpath('desktop').glob('*.inc'),*root.joinpath('compat').rglob('*.h'),*root.joinpath('include').rglob('*.h'),*root.joinpath('dunlin-compact/runtime').glob('*.c'),
        *plugins.rglob('*.c'),*plugins.rglob('*.h'),
        *root.joinpath('dunlin-compact/platform').glob('*.c'),*root.joinpath('dunlin-compact/platform').glob('*.h'),*root.joinpath('dunlin-compact/platform').glob('*.inc'),*root.joinpath('dunlin-compact/platform/macos').glob('*.inc'),*root.joinpath('dunlin-compact/kernel').glob('*.c'),root/'Makefile',Path(__file__),*dependencies]
input_hashes={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(inputs))}
for path,expected in pcre2_sources.items():
 assert input_hashes[path]==expected,path
identity={'at':datetime.datetime.now(datetime.timezone.utc).isoformat(),'environment':platform.platform(),
          'project_files_command':project_command,'command':command,
          'inputs':[{'path':str(p.relative_to(root)),'sha256':sha} for p,sha in input_hashes.items()],
          'artifact':{'path':str(lib.relative_to(root)),'sha256':hashlib.sha256(lib.read_bytes()).hexdigest()}}
snapshot=out/'history';snapshot.mkdir(exist_ok=True)
artifact=snapshot/('libdunlin-'+identity['artifact']['sha256']+'.dylib')
if not artifact.exists():
 import shutil
 shutil.copy2(lib,artifact)
identity['frozen_artifact']={'path':str(artifact.relative_to(root)),'sha256':identity['artifact']['sha256']}
manifest=snapshot/(identity['artifact']['sha256']+'.json')
manifest.write_text(json.dumps(identity,indent=2)+'\n')
(out/'inputs.json').write_text(json.dumps(identity,indent=2)+'\n');print('Test library',lib);print('Input manifest',manifest)
