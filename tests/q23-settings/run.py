"""在私有目录中调用包内命令和现有 macOS 回归，原始输出分开保存。"""
import os, sys, subprocess, hashlib, shlex, tempfile
from pathlib import Path

repo = Path(__file__).resolve().parents[2]
lead=repo/'reports/q23/lead'
out = repo/'reports/q23/settings/mac1'
from os import getuid
from pwd import getpwuid
bundle = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS")
cli = bundle/'dunlin'
sdk = repo/'build/q23-a/libdunlin-test.dylib'
if not (lead/'sdk1.ready').is_file() or (Path(sys.argv[0]).name!='assemble.py' and not (lead/'mac1.ready').is_file()):
    raise SystemExit('等待主线 mac1.ready 和 sdk1.ready')

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def launch(name, label, args):
    log = out/(label+'-'+name.replace('/','-')+'.log')
    with tempfile.TemporaryDirectory(dir=out/'.work') as tmp, log.open('x') as stream:
        env = {k:os.environ[k] for k in ['PATH','SDKROOT','DEVELOPER_DIR','CLANG_MODULE_CACHE_PATH','SWIFT_MODULECACHE_PATH'] if k in os.environ}
        for key in ['HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','XDG_CACHE_HOME','TMPDIR']:
            env[key] = tmp
        env.update(NO_PROXY='127.0.0.1,localhost',PYTHONUNBUFFERED='1')
        file = repo/'tests'/(name+'.py')
        cmd = [sys.executable,'-B',str(file),*[str(x).replace('@tmp',tmp) for x in args]]
        print(shlex.join(cmd),file=stream)
        for path in (cli,sdk,file):
            print(sha(path),path,file=stream)
        stream.flush()
        result = subprocess.run(cmd,env=env,cwd=repo,stdout=stream,stderr=subprocess.STDOUT,timeout=240)
        for path in (cli,sdk):
            print('end',sha(path),path,file=stream)
        print('exit',result.returncode,file=stream)
        print(label,name,result.returncode,flush=True)
        return result.returncode

cases = {'q23-lead/legacy':[cli,sdk],'cli_desktop_prefs_owner':[cli,sdk],'desktop_project_identity':[sdk], 'desktop_chat_workspace':[sdk],
    'cli_desktop_workspace':[cli,sdk,'projects','directories','leases','retained','create','invalid','identities'],
    'cli_desktop_workspace_plus':[cli,sdk,'ws_views','ws_properties','ws_files','ws_bindings','ws_project_removal','ws_invalid','ws_concurrency','ws_pending','ws_stdin','ws_identities'],
    'macos_project_remove':[sdk,'@tmp/owned'],
    'cli_desktop_remote_settings':[cli,sdk],
    'macos_remote_hosts_settings':[sdk,'@tmp/hosts'],
    'cli_desktop_prefs':[cli,sdk],
    'cli_desktop_prefs_gui':[cli,sdk],
    'cli_desktop_search':[cli,sdk,'offline'],
    'desktop_web_search_settings':[sdk],
    'desktop_web_search':[sdk],
    'macos_settings_feedback':['@tmp/feedback'],
}
if __name__=='__main__':
    assert sys.platform=='darwin'
    os.umask(0o077)
    (out/'.work').mkdir(parents=True,exist_ok=True)
    codes = [launch(n,sys.argv[1],cases[n]) for n in (sys.argv[2:] or cases)]
    sys.exit(int(any(codes)))
