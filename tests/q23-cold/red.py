"""同一新建空聊天的有辅助文件与无辅助文件对照。只操作本次创建的临时库。"""
from pathlib import Path
from contextlib import ExitStack
import hashlib
import json
import os
import re
import resource
import select
import shutil
import subprocess
import sys

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
OUT=ROOT/"reports/q23/cold"
WORK=ROOT/".tmp/q23-cold"
from os import getuid
from pwd import getpwuid
APP=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app")
LIBS={"debug":APP/"Contents/MacOS/Dunlin Copilot.debug.dylib","sdk":ROOT/"build/q23-e/libdunlin-test.dylib"}
TOOLS=Path("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin")
MAIN="conversations.sqlite"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path,obj):
    with path.open("x") as out:
        json.dump(obj,out,ensure_ascii=False,indent=2)
        out.write("\n")


def snapshot(root):
    return {str(p.relative_to(root)):dict(sha256=sha(p),size=p.stat().st_size,mode=oct(p.stat().st_mode&0o777),
                                          inode=p.stat().st_ino,mtime=p.stat().st_mtime_ns)
            for p in sorted(root.rglob("*")) if p.is_file()}


class Lab:
    def __init__(self,tag,lib):
        assert __debug__ and sys.platform=="darwin" and re.fullmatch("[a-z0-9-]+",tag)
        os.umask(0o077)
        resource.setrlimit(resource.RLIMIT_CORE,(0,0))
        self.lib=LIBS[lib]
        self.tag=tag
        self.work=WORK/tag
        self.out=OUT/tag
        assert self.work.resolve()==self.work and self.out.resolve()==self.out
        self.work.mkdir(parents=True)
        self.out.mkdir(parents=True)
        home=self.work/"home"
        home.mkdir()
        self.env={k:str(home) for k in ("HOME","CFFIXED_USER_HOME","TMPDIR","XDG_STATE_HOME",
                                       "XDG_CACHE_HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","CLANG_MODULE_CACHE_PATH")}
        self.env.update(PATH="/usr/bin:/bin",LC_ALL="C",
                        SDKROOT="/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")
        self.initial=self.inputs()
        save(self.out/"inputs.json",self.initial)
        save(self.out/"invocation.json",dict(args=sys.argv,env=self.env,lib=str(self.lib)))

    def inputs(self):
        lead=ROOT/"reports/q23/lead"
        ready=lead/("mac3.ready" if self.lib==LIBS["debug"] else "sdk5.ready")
        assert sha(self.lib) in ready.read_text().split()
        files=[ready,self.lib,Path(self.env["SDKROOT"])/"usr/include/sqlite3.h"]
        files.extend(p for p in HERE.glob("*") if p.is_file())
        files.extend(ROOT/p for p in ("desktop/attachments.c","desktop/internal.h","desktop/identity_access.inc",
                     "desktop/desktop.c","desktop/reader.c","include/dunlin/desktop.h","tests/q23-timeout/cold.py"))
        return {str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p):sha(p) for p in files}

    def call(self,label,cwd,args,code=0):
        cmd=list(map(str,args))
        save(self.out/(label+".cmd.json"),dict(argv=cmd,cwd=str(cwd)))
        r=subprocess.run(cmd,env=self.env,cwd=cwd,stdin=subprocess.DEVNULL,capture_output=True,timeout=40)
        for suffix,data in (("stdout",r.stdout),("stderr",r.stderr)):
            with (self.out/(label+"."+suffix)).open("xb") as f:
                f.write(data)
        assert r.returncode==code,(label,r.returncode,r.stderr[-600:])
        return r.stdout.decode()

    def build(self):
        self.exe=self.work/"probe"
        self.call("compile",ROOT,[TOOLS/"clang","-std=c11","-Wall","-Wextra","-Werror","-I.","-Iinclude",
                  "-Ibuild/native-deps/macos26/include",HERE/"probe.c","-lsqlite3","-o",self.exe])
        save(self.out/"probe.json",{"sha256":sha(self.exe)})

    def folder(self,name):
        path=self.work/name
        (path/"work").mkdir(parents=True)
        (path/"state").mkdir()
        return path

    def seed(self,name,bound=True):
        base=self.folder(name)
        self.call(name,base,[self.exe,self.lib,"create","bound" if bound else "unbound"])
        files=snapshot(base/"state")
        save(self.out/(name+".seed.json"),files)
        assert files[MAIN]["size"]>0 and files[MAIN+"-wal"]["size"]==0 and MAIN+"-shm" in files
        with (base/"state"/MAIN).open("rb") as f:
            assert f.read(20)[18:]==b"\x02\x02"
        # 物理只读对照。Apple SQLite 即使使用只读连接也可能重建可写的 SHM。
        for item in (base/"state").glob(MAIN+"*"):
            item.chmod(0o400)
        (base/"state").chmod(0o500)
        return base

    def cold(self,name,seed,locked=True):
        dest=self.folder(name)
        for f in (MAIN,"desktop.lock"):
            target=dest/"state"/f
            shutil.copyfile(seed/"state"/f,target)
            if locked:
                target.chmod(0o400)
        if locked:
            (dest/"state").chmod(0o500)
        assert sha(dest/"state"/MAIN)==sha(seed/"state"/MAIN)
        return dest

    def observe(self,label,base,args=None):
        path=base/"state"
        before=snapshot(path)
        with ExitStack() as stack:
            queue=select.kqueue()
            stack.callback(queue.close)
            watches=[]
            mask=(select.KQ_NOTE_WRITE|select.KQ_NOTE_EXTEND|select.KQ_NOTE_ATTRIB|
                  select.KQ_NOTE_DELETE|select.KQ_NOTE_RENAME)
            for item in (path,path/MAIN):
                fd=os.open(item,os.O_RDONLY)
                stack.callback(os.close,fd)
                watches.append(select.kevent(fd,filter=select.KQ_FILTER_VNODE,
                               flags=select.KQ_EV_ADD|select.KQ_EV_CLEAR,fflags=mask))
            queue.control(watches,0,0)
            text=self.call(label,base,args or [self.exe,self.lib,"read","full"])
            changes=[r.fflags for r in queue.control(None,4,0)]
        result={key:json.loads(raw) for key,raw in (s.split("\t",1) for s in text.splitlines())}
        after=snapshot(path)
        save(self.out/(label+".json"),dict(before=before,after=after,events=changes,result=result))
        assert before==after and not changes,(label,changes,[x for x in before if before[x]!=after.get(x)])
        return result

    def finish(self):
        latest=self.inputs()
        diff={k:latest.get(k) for k in self.initial.keys()|latest.keys() if latest.get(k)!=self.initial.get(k)}
        save(self.out/"drift.json",diff)
        assert not diff,diff


def run(lab):
    lab.build()
    base=lab.seed("seed")
    normal=lab.cold("ordinary",base,False)
    strict=lab.cold("sealed",base)
    unbound=lab.seed("unbound",False)
    answers={}
    for tag,cwd in (("readonly",strict),("cold",normal),("warm",base),("unbound-warm",unbound),
                    ("unbound-cold",lab.cold("unbound-copy",unbound))):
        answer=lab.observe(tag,cwd)
        row={key:answer[key] for key in ("plain","bound","mismatch","schema.open","schema.prepare",
                                         "attachment.initialize","identity.error")}
        print(tag,json.dumps(row),flush=True)
        answers[tag]=answer
    save(lab.out/"summary.json",answers)
    lab.finish()
    want={"ok":True,"data":[]}
    assert answers["warm"]["plain"]==answers["warm"]["bound"]==want
    assert answers["warm"]["mismatch"]["error"]=="identity_access_denied"
    assert answers["unbound-warm"]["bound"]["error"]=="identity_not_bound"
    for result in answers.values():
        assert result["absent"]["ok"] is False and result["mismatch"]["ok"] is False
        assert not result["write"]["ok"]
    # 保留目标断言，故障未修复前应当红。只检查经过认证的有效用户应看到的空聊天。
    bad=[(k,op) for k in ("cold","readonly") for op in ("plain","bound") if answers[k][op]!=want]
    assert not bad,("cold read failed",bad)


if __name__=="__main__":
    run(Lab(*sys.argv[1:]))
