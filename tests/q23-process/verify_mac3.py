"""离线核对 mac3、sdk5 和历史摘要，不依赖仍可用的构建目录或运行中的应用。"""
from pathlib import Path
import hashlib
import json
import re

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT/"reports/q23/process"
DATA = OUT/"mac3"


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def load(name):
    return json.loads((DATA/name).read_text())


def check():
    assert __debug__
    old=OUT/"mac2/previous"
    assert (old/"SHA256SUMS").read_bytes()==(OUT/"SHA256SUMS").read_bytes()
    entries=(old/"SHA256SUMS").read_text().splitlines()
    assert len(entries)==104
    for line in entries:
        digest,name=line.split("  ",1)
        path=ROOT/name
        if path in (OUT/"rows.json",OUT/"REPORT.md"):
            path=old/path.name
        assert sha(path)==digest,name
    print("PASS 104 original hashes including archived report and rows")
    current=DATA/"previous"
    assert (current/"SHA256SUMS").read_bytes()==(OUT/"mac2/SHA256SUMS").read_bytes()
    entries=(current/"SHA256SUMS").read_text().splitlines()
    assert len(entries)==188
    for line in entries:
        digest,name=line.split("  ",1)
        path=ROOT/name
        if path in (OUT/"rows.json",OUT/"REPORT.md"):
            path=current/path.name
        assert sha(path)==digest,name
    print("PASS mac2 188 retained files")
    rows=load("rows.json")
    assert (DATA/"rows.json").read_bytes()==(OUT/"rows.json").read_bytes()
    assert [(r["id"],r["status"]) for r in rows]==[
        ("I01","pass"),("I02","pass"),("J01","not_applicable"),("J02","not_applicable")]
    for row in rows:
        assert set(row)=={"id","status","cli","gui","limits","evidence"} and all(row.values())
        for path in row["evidence"]:
            file=ROOT/path
            assert not Path(path).is_absolute() and file.resolve().is_relative_to(DATA)
            assert file.is_file() and file.stat().st_size>0
    for report in (DATA/"REPORT.md",OUT/"REPORT.md"):
        for dst in re.findall(r"\]\(([^)]+)\)",report.read_text()):
            assert (report.parent/dst).is_file(),dst
    print("PASS four rows, evidence paths and report links")
    receipt=load("receipt.json")
    first,last=[load(f"inputs/mac3-{name}.json") for name in ("before","after")]
    assert len(first)==3185 and len(last)==3186
    assert all(last[k]==v for k,v in first.items())
    assert set(last)-set(first)=={"tests/q23-timeout/progress_audit.py"}
    sdk=load("inputs/sdk5-inputs.json")
    same=[r for r in sdk["inputs"] if r["path"] in first]
    assert len(same)==554 and all(r["sha256"]==first[r["path"]] for r in same)
    assert len(sdk["inputs"])==734 and all(
        r["path"].startswith("build/") for r in sdk["inputs"] if r["path"] not in first)
    pins=load("link-debug/inputs.json")
    for path in (DATA/"inputs").iterdir():
        if path.name=="mac3_routing-v1.py.txt":
            assert sha(path)==load("routing-debug/inputs.json")["tests/q23-process/mac3_routing.py"]
            continue
        if path.name=="production.swift.txt":
            continue
        key="reports/q23/lead/"+path.name
        if path.name=="sdk5-inputs.json":
            key="build/q23-e/inputs.json"
        elif path.name.endswith(".swift.txt"):
            key="dunlin-copilot/macos/Sources/DunlinApp/Settings/"+path.stem
        assert sha(path)==pins[key],key
    # 两个命令文件同名，必须从原包根精确定位，不能仅匹配路径尾部。
    app=Path(receipt["debug"]["path"]).parents[2]
    assert app.name=="Dunlin Copilot.app"
    for name,count in (("mac3.ready",4),("sdk5.ready",1),("mac3-verify.log",9)):
        lines=(DATA/"inputs"/name).read_text()
        pairs=re.findall(r"^([a-f0-9]{64})  (.+)$",lines,re.M)
        assert len(pairs)==count
        for digest,path in pairs:
            key=path if name=="sdk5.ready" else str((app/"Contents" if name=="mac3.ready" else app)/path)
            assert pins[key]==digest,key
    assert sdk["artifact"]==load("link-sdk/link.json")
    print("PASS mac3 manifest delta, SDK inputs, main and nested entries, helpers and SDK")
    batches=receipt["batches"]
    assert len(batches)==14 and sum(b["passes"] for b in batches.values())==48
    logs={}
    for tag,stats in batches.items():
        raw=list(map(json.loads,(DATA/tag/"raw.jsonl").read_text().splitlines()))
        assert "python3.12 -IBu "+" ".join(raw[0]["argv"])==stats["command"]
        assert raw[-1]["event"]=="done" and raw[-1]["drift"]==[] and load(tag+"/drift.json")=={}
        assert len(raw)==stats["records"] and sum(r["event"]=="PASS" for r in raw)==stats["passes"]
        assert (DATA/(tag+".log")).read_text().endswith("exit_code=0\n")
        state=load(tag+"/inputs.json")
        assert pins.items()<=state.items()
        for path,expected in state.items():
            if path.startswith("tests/q23-process/"):
                assert sha(ROOT/path)==expected
        logs[tag]=raw
    print("PASS 14 batches, 48 checks, no input drift")
    assert set(receipt["failed"])=={"routing-debug"}
    assert (DATA/"routing-debug.log").read_text().endswith("exit_code=1\n")
    private=set()
    for source,other in (("debug","sdk"),("sdk","debug")):
        tag="link-"+source
        link=load(tag+"/link.json")
        assert link==receipt[source] and pins[link["path"]]==link["sha256"]
        loader=[x["stderr"] for x in logs[tag] if x["event"]=="exit" and "dyld[" in x["stderr"]]
        assert len(loader)==1 and link["path"] in loader[0] and receipt[other]["path"] not in loader[0]
        binary=load(tag+"/binaries.json")
        assert binary["production.swift"]==sha(DATA/"inputs/production.swift.txt")
        for path,digest in pins.items():
            if "/Helpers/Dunlin Project Command.app/" in path:
                assert binary["Probe.app/Contents/Helpers/"+path.split("/Helpers/")[1]]==digest
        private.update(binary.values())
        for name in ("ipc","env","cross","extra"):
            events=logs[name+"-"+source]
            bindings=[r for r in events if r["event"]=="binding"]
            assert len(bindings)==1 and bindings[0]["sha256"]==link["sha256"]
        images=[r for r in logs["env-"+source] if r["event"]=="offscreen"]
        assert len(images)==2
        for label,item in zip(("available","missing"),images):
            assert item["first"]==item["refresh"]==1 and item["visible"] is False
            assert sha(DATA/("env-"+source)/(label+".png"))==item["sha256"]
            assert sha(DATA/("env-"+other)/(label+".png"))==item["sha256"]
        cross=logs["cross-"+source]
        assert [x["forked"] for x in cross if x["event"]=="observed"]==[True,False,False]
        assert [x["prompts"] for x in cross if x["event"]=="loopback"]==[["in-flight"]]
        assert [x["before"]==x["after"] for x in cross if x["event"] in ("while-held","desktop-unchanged")]==[True,True]
        route=logs["routing2-"+source]
        assert [r["rc"] for r in route if r["event"]=="exit"].count(64)==14
        record,=[r for r in route if r["event"]=="PASS" and r.get("rejected")==14]
        assert record["before"]==record["after"]
        extra=logs["extra-"+source]
        assert [r["count"] for r in extra if r["event"]=="drain"]==[2]
        assert [r["rc"] for r in extra if r["event"]=="review_begin"]==[0]
        assert len([r for r in extra if r["event"]=="take" and r["work"]])==1
    for value in re.findall(r"\b[0-9a-f]{64}\b",(DATA/"REPORT.md").read_text()):
        assert value in private or value in pins.values()
    assert [x["line"] for x in logs["terminal"] if x["event"]=="pty"]==[
        None,"/permissions no\n","write\n","n\n","/permissions\n"]
    print("PASS two dyld bindings, four clicks, process controls, snapshots, drain and explicit denial")


if __name__=="__main__":
    check()
