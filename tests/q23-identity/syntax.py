"""仅检查当前源文件，不链接任何旧库。"""
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab
from lab import ROOT,APP,TOOL,private,metadata,close,batch,subprocess,json,require,HERE
lab.TARGETS=[]
folder=batch(sys.argv[1])
settings=ROOT/"build/q23-a/inputs.json"
files=[ROOT/f for f in ["desktop/desktop.c","desktop/workspace.c","desktop/chat_cleanup_macos.inc","desktop/chat_cleanup_macos.h","desktop/internal.h","include/dunlin/desktop.h","dunlin-command/src/desktop_workspace.inc"]]
swift=[APP/f for f in ["Workspace/WorkspaceStore.swift","Workspace/ProjectViews.swift","Workspace/ArchivedChatsView.swift","Platform/IdentityStore.swift","Settings/DataSettingsView.swift"]]
provider=ROOT/"dunlin-command/src/desktop_providers.c"
log=metadata([settings,HERE/"syntax.py",provider]+files+swift)
flags=json.loads(settings.read_text())["project_files_command"]
flags=flags[1:flags.index("-c")]
require(all(f.startswith(("-I","-D","-O","-W","-std=","-mmacosx-")) or f in ["-g","-include","modules/config_yaml/build_config.h"] for f in flags),"编译配置变化")
with private("parse") as (wd,env):
    log["runs"]=[]
    for name,args in [("c",[str(TOOL/"clang"),*flags,"-fsyntax-only",*map(str,files[:2])]),
                      ("cli",[str(TOOL/"clang"),*flags,"-DDUNLIN_CLI_DESKTOP_SDK","-fsyntax-only",str(provider)]),
                      ("swift",[str(lab.SWIFT),"-frontend","-parse",*map(str,swift)])]:
        with (folder/(name+".log")).open("xb") as f:
            p=subprocess.run(args,cwd=ROOT,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=45)
        log["runs"].append(dict(cmd=args,exit=p.returncode))
        print(name,p.returncode,(folder/(name+".log")).read_text()[:600])
close(folder,log)
require(all(r["exit"]==0 for r in log["runs"]),"检查未通过")
