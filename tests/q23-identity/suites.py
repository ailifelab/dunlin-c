"""只运行既有本地合成数据套件，不调用总调度、管理员访客流程或远程服务。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import (ROOT,CLI,LIB,HERE,batch,private,metadata,stamp,record,require,close,relative,subprocess)

SUITES={
    "identities":[],
    "workspace":["views","edits","retained","create","unbound","invalid","leases","identities","atomic"],
    "workspace_plus":["ws_views","ws_properties","ws_edit","ws_session_removal","ws_delete_batch",
                      "ws_invalid","ws_concurrency","ws_pending","ws_identities"],
    "draft":[],
    "transcript":[]
}


def test(tag):
    folder=batch(tag)
    files={name:ROOT/"tests"/("cli_desktop_"+name+".py") for name in SUITES}
    log=metadata([HERE/"suites.py",ROOT/"tests/cli_desktop_controls.py",ROOT/"tests/desktop_fixture_sqlite.py",
                  *files.values()])
    log["tests"]=[]
    try:
        for name,args in SUITES.items():
            with private(name) as (wd,env):
                argv=[sys.executable,"-B","-u",str(files[name]),str(CLI),str(LIB),*args]
                result=dict(argv=argv,start=stamp(),cwd=relative(wd))
                p=subprocess.run(argv,env=env,cwd=wd,capture_output=True,timeout=270)
                for channel,body in (("stdout",p.stdout),("stderr",p.stderr)):
                    if body:
                        path=folder/(name+"."+channel+".log")
                        with path.open("xb") as stream:
                            stream.write(body)
                        result[channel]=relative(path)
                result.update(end=stamp(),exit=p.returncode,passes=p.stdout.count(b"PASS"))
                log["tests"].append(result)
                print(name,result["exit"],result["passes"],p.stderr[-340:].decode(errors="replace"),flush=True)
    finally:
        close(folder,log)
    require(len(log["tests"])==len(SUITES) and all(t["exit"]==0 and t["passes"]>0 for t in log["tests"]),"有失败")
if __name__=="__main__":
    test(sys.argv[1])
