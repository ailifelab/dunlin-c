"""指定宿主和批次逐组运行，保存试验原件。每组重新建私有用户目录与数据根。"""
from pathlib import Path
import json
import re
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from current import ready,LIB,TESTS,DEBUG,MAC,SDK
from lab import (HERE,ROOT,OUT,WORK,CLI,batch,private,metadata,record,close,require,relative,
                 stamp,subprocess,fingerprint)
CASES="legacy corrupt identity guest lookup metadata indexfault draft branch rich single archive migration queued active reference protected protectedone protectedarchive batch".split()


def test(tag,link,render,*selected):
    ready()
    require(render in ("logic","offscreen") and re.fullmatch("link[0-9]+",link),"参数")
    build=OUT/link/"run.json"
    details=json.loads(build.read_text())
    host=WORK/link/"host"
    require(details["stable"] and details["exit"]==0 and details["host"]==fingerprint(host),"宿主已变化")
    drift={f:fingerprint(ROOT/f) for f,h in details["inputs"].items() if fingerprint(ROOT/f)!=h}
    require(not drift,"链接输入有变化，需另起编译批次")
    require(fingerprint(DEBUG) in MAC.read_text() and fingerprint(CLI) in MAC.read_text()
            and fingerprint(LIB) in SDK.read_text(),"与主线批次不符")
    out=batch(tag)
    paths=[TESTS/n for n in ["cli_desktop_transcript.py","cli_desktop_controls.py","desktop_fixture_sqlite.py",
        "cli_desktop_workspace.py","cli_desktop_workspace_plus.py","cli_desktop_identities.py","cli_q21_migration.py"]]
    paths.extend([build,host,*[HERE/f for f in ("exercise.py","current.py","cases.py","Host.swift","offline.py","archive_probe.py","stopcli.py")]])
    log=metadata(paths)
    log.update(tests=[],link=link,render=render,buildSourceDrift=drift)
    record(out/"cases.py",(HERE/"cases.py").read_text())
    record(out/"exercise.py",(HERE/"exercise.py").read_text())
    record(out/"offline.py",(HERE/"offline.py").read_text())
    record(out/"archive_probe.py",(HERE/"archive_probe.py").read_text())
    record(out/"stopcli.py",(HERE/"stopcli.py").read_text())
    names=selected or CASES
    try:
        for name in names:
            require(re.fullmatch("[a-z0-9]+",name),"场景名")
            with private(name) as (wd,env):
                (wd/"synthetic23").touch()
                argv=[sys.executable,"-IBu",str(HERE/"cases.py"),str(CLI),str(LIB),str(host),render,name]
                detail=dict(start=stamp(),argv=argv,cwd=relative(wd))
                path=out/(name+".log")
                with path.open("xb") as f:
                    try:
                        p=subprocess.run(argv,env=env,cwd=wd,stdout=f,stderr=subprocess.STDOUT,timeout=115)
                        result=p.returncode
                    except subprocess.TimeoutExpired:
                        result="timeout"
                if name in ("screen","button","guestbound","stopped","batchreview"):
                    images=[]
                    for png in sorted(wd.glob("*.png")):
                        require(png.is_file() and not png.is_symlink() and png.stat().st_size<1500000,"异常位图")
                        target=out/(name+"-"+png.name)
                        require(not target.exists(),"不得覆盖旧图")
                        png.rename(target)
                        images.append(dict(path=relative(target),sha256=fingerprint(target)))
                    detail["images"]=images
                body=path.read_bytes()
                detail.update(end=stamp(),exit=result,log=relative(path),sha256=fingerprint(path),
                              passed=bool(result==0 and body.endswith(("PASS "+name+"\n").encode())))
                log["tests"].append(detail)
                print(name,result,"OK" if detail["passed"] else body[-660:].decode(errors="replace"),flush=True)
    finally:
        close(out,log)
    require(len(log["tests"])==len(names) and all(t["passed"] for t in log["tests"]),"有场景未通过")


if __name__=="__main__":
    test(*sys.argv[1:])
