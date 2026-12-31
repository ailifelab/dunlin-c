"""只读核验 mac3 输入、同一批次的回执和旧版失败原件。无需启动应用或访问测试根。"""
import json
from pathlib import Path
from lab import BUNDLE,CLI,HERE,ROOT,OUT,WORK,fingerprint,relative,require
from rows_mac3 import rows


def events(path,kind):
    rows=[]
    for line in (OUT/path).read_text().splitlines():
        if line.startswith("{"):
            item=json.loads(line)
            if item.get("event")==kind:rows.append(item)
    return rows


def verify(files):
    def read(path):
        files.add(path)
        return json.loads(path.read_text())
    old=read(OUT/"verify2.json")["evidence"]
    for name,digest in old.items():
        path=ROOT/name
        if path in (OUT/"rows.json",OUT/"REPORT.md"):
            path=path.with_name(path.stem+"-sdk4"+path.suffix)
        require(fingerprint(path)==digest,"旧原件已变化 "+name)
        files.add(path)

    lead=OUT.parent/"lead"
    before,after=[read(lead/("mac3-"+part+".json")) for part in ("before","after")]
    diff=sorted(k for k in before.keys()|after.keys() if before.get(k)!=after.get(k))
    require(diff==["tests/q23-timeout/progress_audit.py"],"产品或其他输入有差异")
    for p in (OUT/"stopped3/desktop_features.inc",OUT/"stopped3/desktop_workspace.inc",
              OUT/"inputs-mac3/desktop_settings.inc",OUT/"inputs-mac3/chat_cleanup_macos.inc"):
        repo=("desktop/" if p.name=="chat_cleanup_macos.inc" else "dunlin-command/src/")+p.name
        require(before[repo]==fingerprint(p),repo)
        files.add(p)
    def artifacts(tag):
        path=lead/(tag+".ready")
        files.add(path)
        return {name:sha for line in path.read_text().splitlines() if len(line)>66 and line[64:66]=="  "
                for sha,name in [line.split("  ",1)]}
    mac=artifacts("mac3")
    sdk=artifacts("sdk5")
    require(len(mac)==4 and set(sdk)=={"build/q23-e/libdunlin-test.dylib"},"原包标记")
    bound={str(BUNDLE/"Contents"/name):sha for name,sha in mac.items()}
    frames=0
    for name in ("mac3high","macsuites3","mac3ui","mac3cross","sdk5a","link10","link11"):
        folder=OUT/name
        info=read(folder/"run.json")
        require(info["stable"],name)
        inputs=info["inputs"]
        if name!="sdk5a":
            for path,sha in bound.items():
                if name!="mac3high" or path==str(CLI):
                    require(inputs[path]==sha,"原包混用 "+path)
        if not name.startswith("link"):
            require(inputs.get(next(iter(sdk)))==next(iter(sdk.values())),"不同 SDK "+name)
        for key,sha in inputs.items():
            if key.startswith("tests/"):
                options=(folder,OUT/info.get("link","none"),OUT/"inputs-mac3")
                stored=next((p/Path(key).name for p in options if (p/Path(key).name).is_file() and
                             fingerprint(p/Path(key).name)==sha),None)
                require(stored is not None,"缺少测试原件 "+key)
                files.add(stored)
            if key.startswith("reports/"):
                path=ROOT/key
                require(fingerprint(path)==sha,key)
                files.add(path)
            if key in before and not key.startswith("tests/q23-identity/"):
                require(before[key]==sha,"所用源文件与构建清单不一致 "+key)
        if "host" in info:
            require(fingerprint(folder/"Callbacks.swift")==info["adapter"],name)
            require(fingerprint(WORK/name/"host")==info["host"],name)
            files.update([folder/"Callbacks.swift",WORK/name/"host",folder/"compile.log"])
        if "link" in info:
            build=read(OUT/info["link"]/"run.json")
            require(info["render"]=="offscreen" and not info["buildSourceDrift"] and
                    inputs[relative(WORK/info["link"]/"host")]==build["host"],"宿主错配")
            for t in info["tests"]:
                for row in events((ROOT/t["log"]).relative_to(OUT),"offscreen"):
                    require(not row["active"] and not row["visible"] and not row["pressed"],"超出离屏观察边界")
                    frames+=1
    require(frames==24,"离屏渲染计数有变")
    require(read(OUT/"rows-mac3.json")==read(OUT/"rows.json")==rows(),"总表未同步")
    for key in ("mac3ui","mac3cross","mac3high"):
        probe,=events(key+"/pendingarchive.log","archiveGrant")
        require((probe["grant"],probe["saved"],probe["exit"])==("awaiting",0,1),key)
    held=events("mac3cross/livearchive.log","retainedState")
    require(len(held)==4 and held[0]==held[1] and held[2]==held[3] and
            held[0]["flags"]==dict.fromkeys(["grant","issued","lease","revoking","free"],0) and
            held[2]["flags"]==dict(held[0]["flags"],free=1) and
            all(held[0][k]==held[2][k] for k in ("leases","grants")),"跨聊天保留有误")
    changes=events("mac3cross/crossstop.log","pty")
    require([c["exit"] for c in changes]==[69,0] and changes[0]["argv"][-1]!=changes[1]["argv"][-1] and
            all(c["display"].count("[y/N]")==2 for c in changes) and json.loads(changes[1]["out"])["deleted"],
            "第二次确认与旧摘要")
    require([r["count"] for r in events("mac3ui/stopped.log","stoppedCommit")]==[0,0,1],"单聊边界")
    require([r["count"] for r in events("mac3ui/batchreview.log","batchCommit")]==[1],"归档子集")
    files.update((OUT/"before-mac3").glob("*"))
    files.update(HERE/n for n in ("check.py","check_mac3.py","rows_mac3.py"))
    return dict(previousFiles=len(old),mac3ManifestDifferences=diff,offscreenFrames=frames,
                mac3=mac,sdk5=sdk,cliCases=53)
