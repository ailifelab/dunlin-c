"""离线复核 Q23 四行、候选、源输入与原始记录，不启动应用或重建产物。"""
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "reports/q23/process"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def data(name):
    return json.loads((OUT/name).read_text())


def check():
    assert __debug__
    rows=data("rows.json")
    assert [x["id"] for x in rows] == ["I01","I02","J01","J02"]
    assert [x["status"] for x in rows] == ["pass","pass","not_applicable","not_applicable"]
    for row in rows:
        assert set(row)=={"id","status","cli","gui","limits","evidence"} and all(row.values())
        for name in row["evidence"]:
            file=ROOT/name
            assert not Path(name).is_absolute() and file.resolve().is_relative_to(OUT)
            assert file.is_file() and file.stat().st_size
    report=(OUT/"REPORT.md").read_text()
    for name in re.findall(r"\]\(([^)]+)\)", report):
        assert (OUT/name).is_file(), name
    print("PASS rows, schemas, all linked files")
    checks={}
    candidate={}
    for tag in ("build5","env4","ipc2","compact4","refresh1","env5","cross2"):
        raw=list(map(json.loads,(OUT/tag/"raw.jsonl").read_text().splitlines()))
        assert raw[0]["event"]=="start" and raw[0]["argv"][1]==tag
        assert raw[-1]["event"]=="done" and raw[-1]["drift"]==[] and data(tag+"/drift.json")=={}
        assert (OUT/(tag+".log")).read_text().endswith("exit_code=0\n")
        inputs=data(tag+"/inputs.json")
        for name,sha in inputs.items():
            if name.startswith("tests/q23-process/") and digest(ROOT/name)!=sha:
                assert digest(OUT/"inputs"/(sha+"-"+Path(name).name+".txt"))==sha
        candidate[tag]={k:v for k,v in inputs.items() if "/MacOS/" in k or k.endswith(("libdunlin-test.dylib","xcode-Debug/dunlin"))}
        checks[tag]=raw
        print("PASS",tag,len(raw),"records",len(inputs),"inputs")
    assert candidate["ipc2"]==candidate["env4"]==candidate["build5"]
    assert candidate["env5"]==candidate["cross2"]==candidate["compact4"]==candidate["refresh1"]
    first=data("build5/binaries.json")
    fresh=data("refresh1/binaries.json")
    for key in ("production.swift","dunlin-mcp"):
        assert fresh[key]==first[key]
    assert digest(OUT/"inputs"/(first["production.swift"]+"-production.swift.txt"))==first["production.swift"]
    for tag,binaries in (("build5",first),("refresh1",fresh)):
        for name,sha in candidate[tag].items():
            if "/Helpers/Dunlin Project Command.app/" in name:
                assert binaries["Probe.app/Contents/Helpers/"+name.split("/Helpers/")[1]]==sha
    for sha in re.findall(r"\b[0-9a-f]{64}\b",report):
        assert sha in candidate["cross2"].values() or sha in fresh.values()
    print("PASS candidate separation and matching Swift, bridge, helper bytes")
    for tag in ("env4","env5"):
        panels=[r for r in checks[tag] if r["event"]=="offscreen"]
        assert len(panels)==2
        for label,row in zip(("available","missing"),panels):
            assert row["refresh"]==row["first"]==1 and row["visible"] is False
            assert row["sha256"]==digest(OUT/tag/(label+".png"))
    observed=[r for r in checks["cross2"] if r["event"]=="observed"]
    assert [x["forked"] for x in observed]==[True,False,False]
    assert all(x["rc"]==0 and x["executed"] for x in observed)
    hold,=[r for r in checks["cross2"] if r["event"]=="while-held"]
    assert hold["before"]==hold["after"] and hold["committed"]["active"]
    assert [r["prompts"] for r in checks["cross2"] if r["event"]=="loopback"]==[["in-flight"]]
    print("PASS panel digests, real clicks, fork control, single-writer snapshot")


if __name__ == "__main__":
    check()
