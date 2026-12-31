"""锁定 E12 之前的 mac1 Swift 回调和 C 头，只链接 mac1 的真实 Debug 动态库。"""
from pathlib import Path
import json
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from current import ready,DEBUG,MAC
from lab import (BIN,BUNDLE,HERE,ROOT,OUT,WORK,SWIFT,SRC,TOOL,batch,private,record,metadata,
                 close,subprocess,require,fingerprint,relative)
from native import swift_flags


def build(tag):
    ready(False)
    out=batch(tag)
    work=WORK/tag
    work.mkdir()
    host=work/"host"
    prior=OUT/"link2"
    link=json.loads((prior/"run.json").read_text())
    require(link["stable"] and link["exit"]==0 and fingerprint(DEBUG)==link["inputs"][str(DEBUG)],"不是 mac1")
    callbacks=prior/"Callbacks.swift"
    require(fingerprint(callbacks)==link["adapter"] and "dc_read_macos_preferences" not in callbacks.read_text(),"回调有变化")
    # 兄弟组只读快照与本组 link2 的原始头哈希逐字节一致，保留原件供单组复跑。
    source=ROOT/"reports/q23/live/mac1/final/sources/desktop.h"
    header=OUT/"desktop-mac1.h"
    key="include/dunlin/desktop.h"
    if not header.exists():
        require(fingerprint(source)==link["inputs"][key],"头文件来源不符")
        record(header,source.read_text())
    require(fingerprint(header)==link["inputs"][key],"旧接口不匹配")
    module=SRC/"CDesktop/module.modulemap"
    headers=[ROOT/f for f in link["inputs"] if f.endswith(".h") and f!=key]
    for path in [module,*headers]:
        require(fingerprint(path)==link["inputs"][relative(path)],"传递接口有变化 "+str(path))
    # 保留 Xcode 模块内嵌的原路径，仅在这个编译器进程的虚拟文件系统里读取旧头。
    overlay=out/"overlay.json"
    record(overlay,{"version":0,"use-external-names":False,"roots":[
        {"type":"file","name":str(ROOT/key),"external-contents":str(header)}]})
    record(out/"Host.swift",(HERE/"Host.swift").read_text())
    inputs=[callbacks,prior/"run.json",HERE/"Host.swift",HERE/"mac1.py",HERE/"current.py",HERE/"native.py",
            module,header,module.parent/"GuestAdmin.h",*headers,overlay]
    log=metadata(inputs)
    log.update(headerOrigin=relative(source),adapter=fingerprint(callbacks))
    try:
        flags=swift_flags(work)
        flags[flags.index(str(WORK/"cache"))]=str(WORK/"mac1-cache")
        with private("link") as (wd,env):
            argv=flags+["-vfsoverlay",str(overlay),"-Xcc","-ivfsoverlay","-Xcc",str(overlay),"-I",str(BUNDLE.parent),str(HERE/"Host.swift"),str(callbacks),
                 str(DEBUG),"-Xlinker","-rpath","-Xlinker",str(BIN),"-o",str(host)]
            log.update(cmd=argv,compiler=subprocess.check_output([str(SWIFT),"--version"],env=env,cwd=wd,text=True))
            with (out/"compile.log").open("xb") as f:
                p=subprocess.run(argv,env=env,cwd=wd,stdout=f,stderr=subprocess.STDOUT,timeout=110)
                log.update(exit=p.returncode)
                if p.returncode==0:
                    log["host"]=fingerprint(host)
                    subprocess.run([str(TOOL/"otool"),"-L",str(host)],cwd=wd,env=env,stdout=f,stderr=f,check=True)
        print(log.get("host") or (out/"compile.log").read_text()[:2000])
    finally:
        close(out,log)
    require(log["exit"]==0,"测试宿主链接失败")


if __name__=="__main__":
    build(sys.argv[1])
