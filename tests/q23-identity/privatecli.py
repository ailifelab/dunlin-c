"""仅编译 macOS 命令分派，复用 CLI 独立对象和完整 SDK，不链接任何旧桌面静态库。"""
from pathlib import Path
import sys,json,subprocess
sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab
from lab import ROOT,OUT,TOOL,WORK,HERE,private,batch,metadata,record,close,require,relative,fingerprint,hashes
from offline import LIB,READY


def build(name):
    out=batch(name)
    lab.TARGETS=[LIB,READY]
    require(fingerprint(LIB) in READY.read_text(),"仅使用主线当前标记的 SDK")
    source=ROOT/"dunlin-command/src"
    directory=ROOT/"build/desktop/xcode-Debug"
    objects=[directory/"dunlin-command/src"/(item+".o") for item in
        ("desktop_owner","desktop_owner_macos","main","policy","input","view")]+[directory/"modules/terminal_display/display.o"]
    inputs=[*objects,HERE/"privatecli.py",HERE/"offline.py",ROOT/"include/dunlin/desktop.h",ROOT/"desktop/chat_cleanup_macos.h",
            *[p for p in source.iterdir() if p.suffix in (".inc",".c",".h") and "windows" not in p.name]]
    log=metadata(inputs)
    work=WORK/name
    work.mkdir()
    target=work/"dunlin"
    for f in ["desktop_workspace.inc","desktop_features.inc"]:
        record(out/f,(source/f).read_text())
    try:
        with private("cli") as (wd,env):
            cmd=[str(TOOL/"clang"),"-std=c11","-Wall","-Wextra","-Werror=implicit-function-declaration",
                 "-mmacosx-version-min=26.0","-DDUNLIN_CLI_DESKTOP_SDK","-D_DARWIN_C_SOURCE","-I"+str(ROOT/"include"),
                 "-I"+str(ROOT/"build/native-deps/macos26/include"),str(source/"desktop_providers.c"),*map(str,objects),
                 str(LIB),"-framework","LocalAuthentication","-framework","CoreFoundation","-framework","CoreServices",
                 "-framework","Security","-framework","Foundation","-ledit","-lsqlite3","-lcurl","-o",str(target)]
            log.update(cmd=cmd)
            with (out/"build.log").open("xb") as f:
                p=subprocess.run(cmd,env=env,cwd=wd,stdout=f,stderr=subprocess.STDOUT,timeout=75)
                log["exit"]=p.returncode
                if not p.returncode:
                    log["cli"]=fingerprint(target)
                    subprocess.run([str(TOOL/"otool"),"-L",str(target)],cwd=wd,env=env,stdout=f,stderr=f,check=True)
            print(log.get("cli") or (out/"build.log").read_text()[:860])
    finally:close(out,log)
    require(not log["exit"],"私有重链失败")


if __name__=="__main__":build(sys.argv[1])
