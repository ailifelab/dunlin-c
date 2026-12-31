"""在专属隔离根记录每次执行，拒绝覆盖旧证据。"""
import sys,os,subprocess,hashlib,json,platform,time
from pathlib import Path
root=Path.cwd()
out=root/'reports/q23/team'
from os import getuid
from pwd import getpwuid
app=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS")
cli=app/'dunlin'
lib=root/'build/q22-h/libdunlin-test.dylib'
def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def run(label,cmd):
    assert label.isalnum() and not (out/(label+'.log')).exists()
    workspace=out/'.work'
    env={k:os.environ[k] for k in ('PATH','LANG','DEVELOPER_DIR','CASES','Q23_TEAM_SWIFT') if k in os.environ}
    for key,folder in dict(HOME='home',CFFIXED_USER_HOME='home',XDG_CONFIG_HOME='home',XDG_DATA_HOME='home',XDG_CACHE_HOME='cache',TMPDIR='tmp',CLANG_MODULE_CACHE_PATH='cache').items():
        path=workspace/folder
        path.mkdir(mode=0o700,parents=True,exist_ok=True)
        assert path==path.resolve()
        env[key]=str(path)
    env.update(PYTHONDONTWRITEBYTECODE='1',NO_PROXY='127.0.0.1,localhost',no_proxy='127.0.0.1,localhost')
    cmd=list(map(str,cmd))
    paths=([] if 'Q23_TEAM_SWIFT' in env else [cli,lib,app/'Dunlin Copilot',app/'Dunlin Copilot.debug.dylib'])+[Path(f) for i,f in enumerate(cmd) if Path(f).is_file() and (not i or cmd[i-1]!='-o')]
    if any(f in cmd for f in ('tests/q23-team/roundtrip.py','tests/q23-team/bounds.py','tests/q23-team/lineage_closed.py')):
        paths.append(Path(env.get('Q23_TEAM_SWIFT',workspace/'team.dylib')))
    snapshot=lambda:{str(p):digest(p) for p in paths}
    meta=dict(cases=env.get("CASES"),command=cmd,platform=platform.platform(),python=sys.version,start=time.time(),before=snapshot())
    print(label,flush=True)
    with (out/(label+'.log')).open('xb') as log:
        try: rc=subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,env=env,timeout=210).returncode
        except subprocess.TimeoutExpired: rc=124
    meta.update(end=time.time(),rc=rc,after=snapshot())
    meta['stable']=meta['before']==meta['after']
    (out/(label+'.json')).write_text(json.dumps(meta,indent=2)+'\n')
    print('exit',rc,'stable',meta['stable'],flush=True)
    return rc==0 and meta['stable']
if __name__=='__main__':
    failed=[]
    for arg in sys.argv[1:]:
        label,test=arg.split('=')
        cmd=[sys.executable,'-Bu','tests/'+test+'.py',cli,lib]
        if test=='q22_approvals_native':cmd.pop(-2)
        if not run(label,cmd):failed.append(label)
    if failed:sys.exit(str(failed))
