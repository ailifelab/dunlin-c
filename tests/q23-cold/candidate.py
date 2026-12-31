"""mac3 与 sdk5 冷库专项，独立宿主及竞争者只访问本批自建状态。"""
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import select
import shutil
import statistics
import subprocess
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
from red import HERE, Lab, MAIN, ROOT, TOOLS, WORK, save, sha, snapshot

SUCCESS={"ok":True,"data":[]}
NOT_BOUND={"ok":False,"error":"identity_not_bound"}
LEASE="desktop.lock"
SIDES=("-wal","-shm","-journal")


def prepare(kind):
    # 仅夹具准备期调用已有的独立 SQL 工作进程，先关闭它再允许读取。
    base=Path.cwd().resolve()
    assert base.is_relative_to(WORK) and base.name=="setup-"+kind
    sys.path.insert(0,str(ROOT/"tests"))
    import desktop_fixture_sqlite as fixture
    path=base/"state"/MAIN
    assert not path.is_symlink() and path.stat().st_nlink==1 and path.resolve()==path
    db=fixture.connect(path)
    try:
        with db:
            assert db.execute("PRAGMA journal_mode").fetchone()[0]=="wal"
            if kind=="history":
                state=dict(active=False,status=7,detail="timeout",_dunlin_run="fixture",
                           messages=[dict(role="user",content="synthetic")])
                assert db.execute("UPDATE chats SET state=? WHERE id='owned'",(json.dumps(state),)).rowcount==1
            elif kind=="padding":
                db.execute("CREATE TABLE q23_padding(payload BLOB)")
                db.execute("INSERT INTO q23_padding VALUES(zeroblob(16777216))")
            elif kind=="incomplete":
                db.execute("CREATE TABLE attachment_drafts(id INTEGER PRIMARY KEY)")
            else:
                raise AssertionError(kind)
            print(json.dumps({"kind":kind,"sqlite":db.execute("SELECT sqlite_version()").fetchone()[0]}))
    finally:
        db.close()
    assert not any((path.parent/(MAIN+s)).exists() for s in SIDES)


def parsed(text):
    return {name:json.loads(value) for name,value in (line.split("\t",1) for line in text.splitlines())}


class Trial(Lab):
    def inputs(self):
        inputs=super().inputs()
        for key in ("tests/desktop_fixture_sqlite.py","desktop/turn_feedback.c",
                    "reports/q23/lead/mac3-before.json","reports/q23/lead/mac3-after.json"):
            inputs[key]=sha(ROOT/key)
        before,after=(json.loads((ROOT/f"reports/q23/lead/mac3-{which}.json").read_text())
                      for which in ("before","after"))
        for name,digest in inputs.items():
            if name.startswith(("desktop/","include/")):
                assert digest==before[name]==after[name],name
        return inputs

    def build(self):
        super().build()
        self.reader=self.work/"locked"
        self.writer=self.work/"contender"
        flags=[TOOLS/"clang","-O2","-std=c11","-Wall","-Wextra","-Werror"]
        link=[self.lib]
        if self.lib.name.endswith(".debug.dylib"):
            link+=["-Xlinker","-rpath","-Xlinker",self.lib.parent]
        self.call("compile-locked",ROOT,flags+["-I.","-Iinclude","-Ibuild/native-deps/macos26/include",
                  "-MMD","-MF",self.out/"dependencies.d",HERE/"locked.c",*link,"-lsqlite3","-o",self.reader])
        self.call("compile-contender",ROOT,flags+[HERE/"contender.c","-lsqlite3","-o",self.writer])
        listing=self.call("link",ROOT,[TOOLS/"otool","-L",self.reader,self.writer])
        assert self.lib.name in listing and listing.count("/usr/lib/libsqlite3.dylib")==2
        save(self.out/"tools.json",{x.name:sha(x) for x in (self.reader,self.writer,self.lib)})
        self.results={}

    def test(self,label,base,want,principal="local",index=0,repeat=1):
        args=[self.reader,principal,index,0]
        if repeat>1:
            args.append(repeat)
        r=self.observe(label,base,args)
        g,t=r["gate"],r["trace"]
        assert r["vfs"]=="unix" and t["dirty"]==0 and r["view"]==want,(label,r,want)
        if want is not None and principal!="@null":
            assert g["held"]==g["readonly"]==1 and g["reads"]>0 and not g["blocked"]
        if want and want["ok"] and index==0:
            assert t["begin"]==t["commit"]==1 and t["rollback"]==0 and t["active"]>0
        self.results[label]=r
        return r

    def setup(self,kind,seed):
        base=self.cold("setup-"+kind,seed,False)
        self.call("fixture-"+kind,base,[sys.executable,"-IB",HERE/"candidate.py","--fixture",kind])
        assert set(snapshot(base/"state"))=={MAIN,LEASE}
        return base

    def basic(self,seed,unbound):
        for label,source in (("bound",seed),("unbound",unbound)):
            warm=self.observe("warm-"+label,source)
            assert warm["plain"]==SUCCESS and warm["absent"]==NOT_BOUND
            if label=="bound":
                assert warm["bound"]==SUCCESS and warm["mismatch"]=={"ok":False,"error":"identity_access_denied"}
                assert warm["write"]=={"ok":False,"error":"unsupported_read_view"}
            else:
                assert warm["bound"]==warm["mismatch"]==NOT_BOUND
            self.test("warm-skip-"+label,source,None)
            base=self.cold("sealed-"+label,source)
            for key,identity,idx in (("plain","-",0),("bound","local",0),("mismatch","other",0),
                                     ("absent","@null",0),("page","local",1),("plain_page","-",1),
                                     ("write","local",3)):
                self.test(label+"-"+key,base,warm[key],identity,idx)
            for i,principal in enumerate(("","a/b","a"*65)):
                self.test(f"{label}-invalid-{i}",base,NOT_BOUND,principal)
            self.test(label+"-messages",base,SUCCESS if label=="bound" else NOT_BOUND,"local",2)
            self.test(label+"-private",self.cold("private-"+label,source,False),warm["bound"])
        # 和超时组相同的未绑定历史快照，证明结果不是用空数组代替错误。
        history=self.setup("history",unbound)
        baseline=self.observe("history-original",history)
        assert baseline["plain"] is None and baseline["schema.prepare"]["primary"]==14
        candidate=self.observe("history-legacy",history,[self.reader,"-",0,0])
        self.results["history-legacy"]=candidate
        value=candidate["view"]
        assert value["ok"] and len(value["data"])==1 and "timeout" in json.dumps(value),value
        assert candidate["trace"]["commit"]==1 and candidate["trace"]["dirty"]==0
        self.test("history-principal",history,NOT_BOUND)
        broken=self.setup("incomplete",seed)
        denied=self.test("partial-attachments",broken,None)
        assert denied["gate"]["readonly"]==1 and denied["trace"]["statements"]>=2
        print("原版对照、绑定、历史和附件拒绝已核对",len(self.results),flush=True)

    def static(self,seed):
        base=self.cold("sides",seed,False)
        state=base/"state"
        for side in SIDES:
            for kind in ("empty","stale","link"):
                path=state/(MAIN+side)
                if kind=="link":
                    path.symlink_to("nowhere")
                else:
                    path.write_bytes(b"" if kind=="empty" else b"q23-stale")
                result=self.test(kind+side,base,None)
                assert result["gate"]["held"]==result["gate"]["reads"]==0
                path.rename(base/(kind+side))
        for field in (MAIN,LEASE):
            for kind in ("missing","symlink","hardlink","permissions"):
                label=("main" if field==MAIN else "lease")+"-"+kind
                target=state/field
                alt=base/label
                if kind in ("missing","symlink"):
                    target.rename(alt)
                    if kind=="symlink":
                        target.symlink_to(alt)
                elif kind=="hardlink":
                    os.link(target,alt)
                else:
                    target.chmod(0o640)
                if kind=="missing" and field==MAIN:
                    before=snapshot(state)
                    r=parsed(self.call(label,base,[self.reader,"local",0,0]))
                    assert before==snapshot(state) and r["view"] is None
                    self.results[label]=r
                else:
                    r=self.test(label,base,None)
                assert r["gate"]["reads"]==0
                if kind in ("missing","symlink"):
                    if kind=="symlink":
                        target.rename(base/(label+"-link"))
                    alt.rename(target)
                elif kind=="hardlink":
                    alt.unlink()
                else:
                    target.chmod(0o600)
        state.chmod(0o750)
        self.test("open-directory",base,None)
        state.chmod(0o700)
        state.rename(base/"real")
        state.symlink_to("real",target_is_directory=True)
        self.test("symlink-directory",base,None)
        state.rename(base/"directory-link")
        (base/"real").rename(state)
        (state/"guest.locked").touch()
        self.test("guest-marker",base,None)
        self.test("guest-marker-legacy",base,None,"-")
        nested=self.cold("Identities",seed)
        self.test("nested",nested,None)
        self.test("nested-legacy",nested,None,"-")
        print("路径、租约、副文件和访客门禁已核对",len(self.results),flush=True)

    def bench(self,small,large):
        summary={}
        for name,base in (("small",small),("large",large)):
            label="bench-"+name
            r=self.test(label,base,SUCCESS,repeat=50)
            lines=(self.out/(label+".stdout")).read_text().splitlines()
            times=[int(line.split("\t")[1]) for line in lines if line.startswith("ns\t")]
            assert len(times)==50 and len({s for s in lines if s.startswith("gate\t")})==1
            assert len([s for s in lines if s.startswith("trace\t")])==50
            summary[name]=dict(size=(base/"state"/MAIN).stat().st_size,iterations=len(times),
                               median_ms=statistics.median(times)/1e6,p95_ms=sorted(times)[47]/1e6,
                               first_ms=times[0]/1e6,read_bytes=r["gate"]["bytes"],
                               rss_highwater_bytes=r["rss"],growth=r["rss"][1]-r["rss"][0])
        save(self.out/"bench.json",summary)
        assert summary["large"]["size"]>16777216 and summary["large"]["read_bytes"]<1024*1024
        print("50 次重复投影",json.dumps(summary),flush=True)


if __name__=="__main__":
    assert sys.platform=="darwin" and __debug__ and len(sys.argv)==3
    if sys.argv[1]=="--fixture":
        prepare(sys.argv[2])
    else:
        lab=Trial(*sys.argv[1:])
        lab.build()
        bound=lab.seed("seed")
        without=lab.seed("unbound",False)
        lab.basic(bound,without)
        lab.static(bound)
        lab.bench(lab.cold("bench",bound,False),lab.setup("padding",bound))
        lab.finish()
        save(lab.out/"summary.json",lab.results)
        print("通过",len(lab.results))
