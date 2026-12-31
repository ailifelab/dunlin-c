"""限定回环，目录回归仅在合成目录读文件，不提供批准回调。网页搜索仅检查明确拒绝，禁用真实凭据。"""
from run import cli,sdk,out,launch,debug,repo,sha
import os,sys,subprocess,tempfile,shlex
assert __debug__ and sys.platform=='darwin' and out.name.startswith('repeat.')
label=sys.argv[1]
assert label.isalnum()
work=out/'.work'
envkeys=['PATH','SDKROOT','DEVELOPER_DIR','CLANG_MODULE_CACHE_PATH','SWIFT_MODULECACHE_PATH','Q23_SETTINGS_OUTPUT']
assert (work/'Host').is_file()
rc=0
for name,script,params in [
    ('owner',repo/'tests/cli_desktop_prefs_owner.py',[cli,sdk]),
    ('reference',repo/'tests/q23-settings/mac3/effect.py',[]),
    ('scope',repo/'tests/desktop_chat_workspace.py',[sdk]),
    ('offline',repo/'tests/cli_desktop_search.py',[cli,sdk,'offline']),
    ('fixture',repo/'tests/cli_desktop_search.py',[work/'dunlin-search-fixture',sdk,'fixture'])]:
    if sys.argv[2:] and name not in sys.argv[2:]:continue
    with tempfile.TemporaryDirectory(dir=work) as tmp,(out/(label+'-'+name+'.log')).open('x') as stream:
        env={k:os.environ[k] for k in envkeys if k in os.environ}
        for k in ['HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','XDG_CACHE_HOME','TMPDIR']:
            env[k]=tmp
        env.update(NO_PROXY='127.0.0.1,localhost',no_proxy='127.0.0.1,localhost',PYTHONUNBUFFERED='1')
        cmd=[sys.executable,'-uB',str(script),*map(str,params)]
        print(shlex.join(cmd),file=stream)
        for path in [script,cli,sdk,debug,*params]:
            if not isinstance(path,str):print(sha(path),path,file=stream)
        stream.flush()
        p=subprocess.run(cmd,env=env,cwd=repo,stdout=stream,stderr=subprocess.STDOUT,timeout=180)
        print(name,p.returncode,flush=True)
        print('exit',p.returncode,file=stream)
        rc|=int(p.returncode!=0)
sys.exit(rc)
