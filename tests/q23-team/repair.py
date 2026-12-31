"""在自有临时目录中重编桌面和命令源文件，复用不含桌面私有布局的内核库。"""
import os,sys,json,subprocess
from pathlib import Path
from run import root,out,digest,run
here=Path(__file__).resolve().parent
report=out/'fix'
stage,tag=sys.argv[1:3]
assert tag.isalnum()
work=out/'.work'/tag
lib=work/'team-store.dylib'
cli=work/'team-command'
swift=work/'team.dylib'
core=root/'build/desktop/xcode-Debug'
sdk=Path('/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
os.environ['SDKROOT']=str(sdk)
def build():
    from concurrent.futures import ThreadPoolExecutor
    work.mkdir(mode=0o700)
    index=root/'build/q22-h/inputs.json'
    inputs=json.loads(index.read_text())
    pcre=next(Path(p) for p in inputs['command'] if p.endswith('/libpcre2-8.a'))
    native=root/'build/native-deps/macos26'
    # 只把原生静态库用作本次 macOS 源目录清单，绝不再链接其内部布局旧对象。
    archive=core/'libdunlin-desktop.a'
    names=set(subprocess.check_output(['ar','-t',archive],text=True).splitlines())
    desktop=[Path(n) for n in inputs['command']+['desktop/project_files.c']
             if n.endswith('.c') and n.replace('/','_')+'o' in names]
    assert {str(p).replace('/','_')+'o' for p in desktop}=={n for n in names if n.endswith('.co')}
    command=[Path('dunlin-command/src')/n for n in ('main.c','desktop_owner.c','desktop_owner_macos.m','input.c','policy.c','view.c','desktop_providers.c')]
    display=Path('modules/terminal_display/display.c')
    extras=[display,Path('modules/tool_batch/scheduler.c')]
    libs=[core/'libdunlin.a',core/'libdunlin-kernel.a',native/'lib/libjson-c.a',
          Path('build/native-deps/media-current/lib/libcurl.a'),native/'lib/libssl.a',native/'lib/libcrypto.a',pcre]
    fw=[arg for name in ('LocalAuthentication','Foundation','SystemConfiguration','Security','CoreFoundation','CoreServices','ImageIO','CoreGraphics') for arg in ('-framework',name)]
    flags=['/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang','-mmacosx-version-min=26.0','-isysroot',sdk]
    common=['-std=c11','-D_DARWIN_C_SOURCE','-Wall','-Wextra','-Iinclude','-I'+str(native/'include')]
    ds=['-DDUNLIN_WITH_DSH','-DDUNLIN_WITH_PCRE2','-Ivendor/libyaml/include','-I'+str(pcre.parent.parent/'include'),'-I'+str(sdk/'usr/include/libxml2'),'-include','modules/config_yaml/build_config.h']
    link=[*libs,*fw,'-ledit','-lsqlite3','-lxml2','-liconv','-lz','-lm']
    sources=desktop+extras+command
    direct=[index,archive,Path('desktop/internal.h'),Path('dunlin-command/src/desktop_collab.inc'),*sources,*libs]
    snap=lambda:{str(p):digest(p) for p in direct}
    before=snap()
    def invoke(cmd):
        args=list(map(str,cmd))
        print(json.dumps(args),flush=True)
        subprocess.run(args,check=True)
    def obj(p):
        return work/(str(p).replace('/','_')+'.o')
    def compile_one(p):
        extra=['-DDUNLIN_CLI_DESKTOP_SDK'] if p in command else ds
        if p.suffix=='.m':extra=extra+['-fobjc-arc']
        invoke([*flags,*common,*extra,'-MMD','-c',p,'-o',obj(p)])
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(compile_one,sources))
    base=list(map(obj,desktop+extras))
    invoke([*flags,'-dynamiclib',*base,*link,'-o',lib])
    invoke([*flags,*map(obj,command),*base,*link,'-o',cli])
    assert before==snap()
    for p in sources:
        dep=obj(p).with_suffix('.d').read_text().replace('\\\n',' ').split(':',1)[1]
        for path in dep.split():
            before[path]=digest(Path(path))
    (report/(tag+'-link.json')).write_text(json.dumps(dict(inputs=before,outputs={str(p):digest(p) for p in (cli,lib)}),indent=2))
    print('PASS fresh desktop and Command sources',len(sources),'stable inputs',len(before))
def host():
    os.environ['Q23_TEAM_SWIFT']=str(swift)
    subprocess.run([sys.executable,'-B',here/'compile.py','swift'+tag],check=True)
if stage=='build':build()
elif stage=='swift':host()
elif stage=='check':
    assert swift.is_file()
    os.environ['Q23_TEAM_SWIFT']=str(swift)
    errors=[]
    for name in sys.argv[3:]:
        os.environ['CASES']=name
        path={'cli':'cli_desktop_collab','live':'cli_desktop_collab_live','closed':'q23-team/lineage_closed','bounds':'q23-team/bounds'}.get(name,'q23-team/roundtrip')
        if not run(name+tag,[sys.executable,'-Bu','tests/'+path+'.py',cli,lib]):errors.append(name)
    if errors:sys.exit(str(errors))
else:raise ValueError(stage)
