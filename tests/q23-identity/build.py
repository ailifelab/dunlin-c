"""直接链接 Xcode 的可测试模块，私有回调仅分离阻塞式模态输入。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from current import ready,DEBUG,MOD
from lab import (APP,BIN,BUNDLE,HERE,ROOT,WORK,SWIFT,SRC,TOOL,batch,private,record,
                 metadata,close,subprocess,require,fingerprint,hashes,relative)
from native import part,join_helpers,swift_flags


def build(tag):
    ready(False)
    out=batch(tag)
    work=WORK/tag
    work.mkdir()
    host=work/"host"
    tests=[HERE/name for name in ("native.py","current.py","build.py","Bridge.swift","Host.swift")]
    sources=[p for p in APP.rglob("*.swift") if p.name in (
        "WorkspaceStore.swift","ProjectStore.swift","IdentityStore.swift","DataSettingsView.swift",
        "ArchivedChatsView.swift","ProjectViews.swift","HistoryView.swift","WorkspaceModels.swift","CommandRequestRead.swift","ChatView.swift")]
    inputs=tests+sources+[ROOT/"desktop/permissions.c",SRC/"CDesktop/module.modulemap",
                          *sorted((ROOT/"include/dunlin").rglob("*.h"))]
    log=metadata(inputs)
    try:
        data,joined=join_helpers(work)
        original=data.read_text()
        # Xcode 的可测试模块暴露内部方法，两个文件内私有入口按原字节引入。
        # 不重编 SwiftUI 界面，直接在测试宿主中挂载 Xcode 编译好的视图。
        fragments=[
            part(original,"private struct TranscriptImportReview:","private struct DataMaintenanceView:"),
            part(original,"extension WorkspaceStore {","  func exportTranscript(")+"}\n",
            (HERE/"Bridge.swift").read_text().split("@MainActor func maintenance23")[0],
            joined.read_text().split("@MainActor func maintenance23")[1].split("\n}\n",1)[1]]
        body="import AppKit\nimport Foundation\nimport CDesktop\n@testable import Dunlin_Copilot\n"+"\n".join(fragments)
        require(all(x not in body for x in ("runModal","NSAlert","NSOpenPanel","NSSavePanel")),"不能显示模态框")
        adapter=out/"Callbacks.swift"
        record(adapter,body)
        record(out/"Host.swift",(HERE/"Host.swift").read_text())
        log.update(adapter=fingerprint(adapter),joined=fingerprint(joined))
        with private("link") as (wd,env):
            argv=swift_flags(work)+["-I",str(BUNDLE.parent),str(HERE/"Host.swift"),str(adapter),
                    str(DEBUG),"-Xlinker","-rpath","-Xlinker",str(BIN),"-o",str(host)]
            log.update(cmd=argv,compiler=subprocess.check_output([str(SWIFT),"--version"],env=env,cwd=wd,text=True))
            with (out/"compile.log").open("xb") as f:
                p=subprocess.run(argv,env=env,cwd=wd,stdout=f,stderr=subprocess.STDOUT,timeout=100)
                log.update(exit=p.returncode)
                if p.returncode==0:
                    log["host"]=fingerprint(host)
                    subprocess.run([str(TOOL/"otool"),"-L",str(host)],cwd=wd,env=env,stdout=f,stderr=f,check=True)
        print(log.get("host") or (out/"compile.log").read_text()[:2500])
    finally:
        close(out,log)
    require(log["exit"]==0,"测试宿主链接失败")


if __name__=="__main__":
    build(sys.argv[1])
