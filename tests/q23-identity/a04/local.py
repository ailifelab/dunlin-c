"""A04 只使用经主线标记的 mac3 和 SDK5。每次运行的 HOME、目录及输出均独立。"""
from pathlib import Path
from contextlib import contextmanager
import json,os,re,resource,sys,subprocess,tempfile
HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
from current import ready,DEBUG,LIB,MOD,SDK,MAC
from lab import ROOT,APP,DEV,TOOL,SRC,CLI,SWIFT,BUNDLE,BIN,require,fingerprint,relative,stamp,hashes
import lab
OUT=ROOT/"reports/q23/identity/a04"
WORK=OUT/".work"


def init(tag):
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    os.umask(0o077)
    require(sys.platform=="darwin" and not sys.flags.optimize and re.fullmatch("[a-z]+[0-9]+",tag),"仅隔离 Mac 批次")
    require(OUT.resolve()==OUT and WORK.resolve()==WORK and HERE==ROOT/"tests/q23-identity/a04","目录")
    ready()
    WORK.mkdir(exist_ok=True,mode=0o700)
    dest=OUT/tag
    dest.mkdir(mode=0o700)
    return dest


@contextmanager
def private(label):
    with tempfile.TemporaryDirectory(prefix=label+"-",dir=WORK) as tmp:
        base=Path(tmp)
        env=dict(PATH=str(TOOL)+":/usr/bin:/bin:/usr/sbin:/sbin",LANG="en_US.UTF-8",TZ="UTC",
                 DEVELOPER_DIR=str(DEV),SDKROOT=str(DEV/"Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
                 PYTHONDONTWRITEBYTECODE="1",PYTHONUNBUFFERED="1",NO_PROXY="127.0.0.1",no_proxy="127.0.0.1")
        for name in ("HOME","TMPDIR","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_STATE_HOME","XDG_CACHE_HOME","XDG_RUNTIME_DIR"):
            (base/name).mkdir(mode=0o700)
            env[name]=str(base/name)
        env["CFFIXED_USER_HOME"]=env["HOME"]
        env["TMPDIR"]+="/"
        (base/"isolated").touch(exist_ok=False)
        yield base,env


def write(p,data):
    require(p.parent.resolve()==p.parent and p.is_relative_to(OUT),"仅限本组")
    with p.open("x") as stream:
        json.dump(data,stream,ensure_ascii=False,sort_keys=True,indent=2)
        stream.write("\n")


def begin(folder,inputs):
    files=[*inputs,Path(__file__).resolve(),HERE.parent/"lab.py",HERE.parent/"current.py"]
    log=lab.metadata(files)
    for p in files:
        if p.parent==HERE:
            with (folder/p.name).open("xb") as out:out.write(p.read_bytes())
    return log


def finish(folder,log):
    log.update(end=stamp(),stable=all((ROOT/k).is_file() and fingerprint(ROOT/k)==h for k,h in log["inputs"].items()))
    log["files"]=hashes([p for p in folder.iterdir() if p.is_file()])
    write(folder/"run.json",log)
    require(log["stable"],"本轮文件发生变化，须独立复跑")


def build(tag):
    out=init(tag)
    source=HERE/"GuestRun.swift"
    binary=WORK/tag
    binary.mkdir(mode=0o700)
    host=binary/"host"
    log=begin(out,[source,APP/"Platform/IdentityStore.swift",APP/"Workspace/WorkspaceStore.swift",
             APP/"Settings/ConfigRegistryStore.swift",APP/"Platform/CredentialAndCallbacks.swift",
             APP/"Extensions/InboundMCPHost.swift",SRC/"CDesktop/module.modulemap",*sorted((ROOT/"include/dunlin").rglob("*.h"))])
    try:
        with private("swift") as (wd,env):
            command=[str(SWIFT),"-swift-version","5","-DDEBUG","-target","arm64-apple-macosx26.0",
                     "-I",str(SRC/"CDesktop"),"-Xcc","-I"+str(ROOT/"include"),"-module-cache-path",str(WORK/"cache"),
                     "-parse-as-library","-Onone","-I",str(BUNDLE.parent),str(source),str(DEBUG),
                     "-Xlinker","-rpath","-Xlinker",str(BIN),"-o",str(host)]
            log["command"]=command
            with (out/"build.log").open("xb") as stream:
                code=subprocess.run(command,env=env,cwd=wd,stdout=stream,stderr=subprocess.STDOUT,timeout=130).returncode
                log["exit"]=code
                if not code:
                    log["host"]=fingerprint(host)
                    subprocess.run([str(TOOL/"otool"),"-L",str(host)],check=True,env=env,cwd=wd,stdout=stream,stderr=stream)
        print(log.get("host") or (out/"build.log").read_text()[:1350])
    finally:finish(out,log)
    require(code==0,"编译失败")


if __name__=="__main__":build(sys.argv[1])
