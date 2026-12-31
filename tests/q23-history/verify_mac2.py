"""逐批校验 mac2 原件和历史交接单。只读检查，不回写输入或哈希。"""
import hashlib
import json
from pathlib import Path
import sys

root=Path(__file__).resolve().parents[2]
assert __debug__ and sys.platform=="darwin" and root==Path.cwd()
out=Path("reports/q23/history")
lead=Path("reports/q23/lead")
accepted={"m2search":3,"m2dual":13,"m2timeout":1,"m2core":8,"m2quote2":2,"m2pages2":1,"m2sdk":3}
failed={"m2quote1":"G03cli","m2pages":"G04pages"}

def read(p):
    return json.loads(p.read_text())

def sha(p):
    with p.open("rb") as stream:
        return hashlib.file_digest(stream,"sha256").hexdigest()

old=(out/"handoff1/SHA256SUMS").read_text().splitlines()
for line in old:
    expected,path=line.split("  ",1)
    assert sha(Path(path))==expected,path

rows=read(out/"rows.json")
assert [r["id"] for r in rows]==["G0"+str(i) for i in range(1,8)]
linked=set()
for r in rows:
    assert set(r)=={"id","cli","gui","status","evidence","limits"} and r["status"]=="pass"
    assert r["limits"] and r["cli"] and r["gui"] and r["evidence"]
    for p in r["evidence"]:
        assert Path(p).is_relative_to(out) and Path(p).is_file(),p
        linked.add(p)

early,late=(read(lead/("mac2-"+suffix+".json")) for suffix in ("before","after"))
host=read(out/"m2b1/result.json")
assert not host["drift"] and not host["exit_code"]
assert host["host"]==sha(Path(".tmp/q23-history/mac2/m2b1/host"))
snapshots={}
files={}
jobs=[]
for tag in ("m2b1",*accepted,*failed):
    folder=out/tag
    inputs=read(folder/"inputs.json")["inputs"]
    for marker in ("mac2.ready","sdk3.ready","mac2-before.json","mac2-after.json"):
        assert str(lead/marker) in inputs
    for name,expected in inputs.items():
        p=Path(name)
        if name.startswith("tests/q23-history/") and (folder/p.name).is_file():
            p=folder/p.name
        if p not in files:files[p]=sha(p) if p.is_file() else None
        if files[p]!=expected:
            # 并行编辑过的原生源码须在主线构建前后和内容寻址存档三者中逐一匹配。
            assert early[name]==late[name]==expected,name
            source=lead/"sources"/expected
            assert sha(source)==expected,name
            snapshots[name]=str(source)
    if tag=="m2b1":continue
    batch=read(folder/"observations.json")
    assert batch["unchanged"] and not batch.get("drift"),tag
    if tag in accepted:assert len(batch["jobs"])==accepted[tag]
    errors=[]
    for j in batch["jobs"]:
        name=j["log"]
        assert Path(name).parent==folder and sha(Path(name))==j["sha256"],name
        if j["exit_code"] or not j.get("passed",True):
            errors.append(j.get("id",Path(name).stem))
        if tag in accepted:
            assert name in linked,name
            jobs.append(name)
    assert errors==([failed[tag]] if tag in failed else []),tag

assert len(set(jobs))==sum(accepted.values())
print(json.dumps(dict(groups=[r["id"] for r in rows],accepted=accepted,
                      jobs=len(jobs),retained_failures=failed,files=len(files),
                      old_hashes=len(old),archived_sources=snapshots,host=host["host"]),
                 ensure_ascii=False,indent=2))
