"""只重编两个查询文件，静态依赖从现有 Xcode 目标只读链接到独立测试库。"""
from suite import *

tag=sys.argv[1]
assert tag.isalnum() and tag.isascii()
dest=work/tag
out=report/tag
dest.mkdir()
out.mkdir()
platform_root=root/"build/native-deps"
deps=platform_root/"macos26"
curl=platform_root/"media-curl-9088c1035b4fc7cd"
pcre=platform_root/"pcre2-10.49-macos26.0-arm64-39950c4c1b9a5169/lib/libpcre2-8.a"
build=root/"build/desktop/xcode-Debug"
cc=Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin/clang"
units=[root/"desktop/desktop.c", root/"desktop/index_control.c"]
libraries=[build/name for name in ("libdunlin-desktop.a","libdunlin.a","libdunlin-kernel.a")]
libraries.extend([deps/"lib/libjson-c.a",curl/"lib/libcurl.a",deps/"lib/libssl.a",deps/"lib/libcrypto.a",pcre])
inputs=[*units,*libraries,tests/"private.py",tests/"suite.py",root/"modules/config_yaml/build_config.h"]
for file in units:
    shutil_path=out/file.name
    with shutil_path.open("xb") as dst:dst.write(file.read_bytes())
pinned={relative(p):sha(p) for p in inputs}
record(out/"inputs.json",dict(start=now(),inputs=pinned))
commands=[]
def launch(cmd):
    commands.append(shlex.join(map(str,cmd)))
    with (out/"build.log").open("ab") as f:
        f.write((commands[-1]+"\n").encode())
        subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,check=True,timeout=90)
objs=[]
for unit in units:
    obj=dest/(unit.stem+".o")
    launch([cc,"-std=c11","-mmacosx-version-min=26.0","-D_DARWIN_C_SOURCE","-DDUNLIN_WITH_DSH",
            "-Wall","-Wextra","-O1","-Iinclude","-Ivendor/libyaml/include","-I"+os.environ["SDKROOT"]+"/usr/include/libxml2",
            "-include","modules/config_yaml/build_config.h","-I"+str(deps/"include"),"-I"+str(curl/"include"),
            "-c",unit,"-o",obj])
    objs.append(obj)
target=dest/"libhistory.dylib"
cmd=[cc,"-dynamiclib","-mmacosx-version-min=26.0",*objs,*libraries]
for framework in ["SystemConfiguration","Security","CoreFoundation","CoreServices","ImageIO","CoreGraphics"]:
    cmd+=["-framework",framework]
launch(cmd+["-lsqlite3","-lxml2","-liconv","-lz","-o",target])
assert pinned=={relative(p):sha(p) for p in inputs}
record(out/"result.json",dict(observed_at=now(),exit_code=0,commands=commands,objects={relative(p):sha(p) for p in objs},sdk=sha(target)))
print(target,sha(target))
