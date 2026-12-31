"""核对原始记录与批次声明，包括失败项目；一致性并不替代行为判定。"""
from pathlib import Path
import collections,json,re,sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import ROOT,OUT,record,fingerprint,relative,require,hashes


def run():
    files=set()
    checks={}
    groups={}
    for name in ("rows-mac1","rows-mac2","rows-sdk4","rows-mac3","rows"):
        path=OUT/(name+".json")
        files.add(path)
        data=json.loads(path.read_text())
        require([r["id"] for r in data]==["A%02d"%n for n in range(1,12)],name)
        groups[name]=dict(collections.Counter(r["status"] for r in data))
        for row in data:
            require(set(row)=={"id","cli","gui","evidence","limits","status"} and all(row.values()),row["id"])
            for f in row["evidence"]:
                p=ROOT/f
                require(p.is_file() and p.resolve()==p and p.is_relative_to(OUT) and p.stat().st_size>0,f)
                files.add(p)
    for d in ("macsuites2","mac2a","mac2b","mac2c","sdk3a","red2","originalred","stopfinal","a06sdk3","a06sdk4","a09sdk4","a09edges4",
              "macsuites3","mac3ui","mac3cross","mac3high","sdk5a"):
        folder=OUT/d
        path=folder/"run.json"
        files.add(path)
        data=json.loads(path.read_text())
        require(data["stable"],d+" 输入漂移")
        tests=data.get("tests",data.get("scenarios",[]))
        actual=[]
        for test in tests:
            ref=test.get("log") or test.get("path") or test.get("stdout")
            p=ROOT/ref if ref else folder/(test["name"]+".log")
            require(p.is_file() and p.parent==folder,str(p))
            files.add(p)
            if "sha256" in test:require(fingerprint(p)==test["sha256"],str(p))
            if "passes" in test:require(p.read_bytes().count(b"PASS")==test["passes"],str(p))
            for image in test.get("images",[]):
                content=ROOT/image["path"]
                require(content.parent==folder and fingerprint(content)==image["sha256"],str(content))
                files.add(content)
            if "passed" in test:require(test["passed"]==(test["exit"]==0),str(p))
            if test["exit"]!=0:actual.append(p.stem)
        checks[d]=dict(items=len(tests),failures=actual)
    for tag in ("link7","link8","link9","link10","link11","beforecli2","stopped2","stopped3"):
        path=OUT/tag/"run.json"
        data=json.loads(path.read_text())
        require(data["stable"] and data["exit"]==0,tag)
        files.add(path)
        if "cli" in data:
            for key in ("desktop_features.inc","desktop_workspace.inc"):
                file=path.parent/key
                require(data["inputs"]["dunlin-command/src/"+key]==fingerprint(file),str(file))
                files.add(file)
        if "host" in data:
            file=path.parent/"Host.swift"
            require(data["inputs"]["tests/q23-identity/Host.swift"]==fingerprint(file),str(file))
            files.add(file)
    for name in ("A05","GAP","READY3","FIX_READY","REPORT-mac2","REPORT-sdk4","REPORT"):
        doc=OUT/(name+".md")
        files.add(doc)
        for link in re.findall(r'\]\(([^)]+)\)',doc.read_text()):
            p=doc.parent/link
            require(p.is_file(),str(p))
    lead=OUT.parent/"lead"
    before,after=[json.loads((lead/("mac2-"+x+".json")).read_text()) for x in ("before","after")]
    drift=sorted(k for k in before.keys()|after.keys() if before.get(k)!=after.get(k))
    require(drift==["tests/q23-timeout/compat.py"],"原包输入账单变化")
    for name in ["desktop_features.inc","desktop_workspace.inc"]:
        key="dunlin-command/src/"+name
        require(fingerprint(OUT/"mac2source"/name)==before[key],key)
        require(fingerprint(OUT/"stopped3"/name)==fingerprint(ROOT/key),key+" 私有重链后发生变化")
    from check_mac3 import verify
    current=verify(files)
    result=dict(groups=groups,observations=checks,mac3=current,mac2ManifestDifferences=drift,evidence=hashes(files))
    pin=OUT/"verify3.json"
    if pin.exists():
        require(json.loads(pin.read_text())==result,"与验收后封存的哈希不符")
    print(json.dumps(dict(groups=groups,observations=checks,files=len(files)),ensure_ascii=False))
    if len(sys.argv)>1:
        require(re.fullmatch(r"verify[0-9]+",sys.argv[1]) is not None,"不安全输出")
        record(OUT/(sys.argv[1]+".json"),result)


if __name__=="__main__":run()
