"""核对重跑的身份、生成宿主链接、产品输入和关键结果，保留失败日志。"""
import subprocess,sys,shutil
from run import repo,out,sha,debug,cli,sdk,a
assert __debug__ and sys.platform=='darwin' and out.name.startswith("repeat.")
work=out/'.work'
def read(name):
    return (out/(name+'.log')).read_text()
assert read('start')==read('end')
for name in ["desktop/internal.h","desktop/remote_hosts.c","desktop/permissions.c","dunlin-command/src/desktop_remote_settings.inc","dunlin-command/src/desktop_providers.c"]:
    assert sha(repo/name)==a[name],name
    print('input',name,a[name])
for line in read('assemble').splitlines():
    if line.startswith("source "):
        _,digest,name=line.split(" ",2)
        assert a[name]==digest==sha(repo/name),name
        print('input',name,digest)
for name in ('Host','Readback','Boundary','History','projects'):
    binary=work/name
    links=subprocess.check_output(['otool','-L',binary],text=True)
    assert '@rpath/Dunlin Copilot.debug.dylib' in links
    print(name,sha(binary),links.splitlines()[1].strip())
for file in (work/'tmp').glob('use.*/Issue.swift'):
    assert sha(file) in read('jobs-mac3') and sha(file) in read('jobs-swift')
    if not (out/'Issue.swift').exists():shutil.copyfile(file,out/'Issue.swift')
assert (out/'Issue.swift').exists()
for key,count in [('original-',9),('expanded-cli',2),('views-cli',1)]:
    logs=list(out.glob(key+'*.log'))
    assert len(logs)==count,(key,logs)
    for log in logs:
        assert log.read_text().endswith('exit 0\n'),log
for name in ('owner','reference','scope','offline','fixture'):
    logs=list(out.glob('loop*-'+name+'.log'))
    assert any(log.read_text().endswith('exit 0\n') for log in logs),name
    print('PASS loopback',name)
assert read('readback').count("general Optional([]) context Optional([])")==6 and 'mismatch []' in read('readback')
assert read('legacy').count('显式单聊 agent 不变')==3
assert read('projects').count('PASS reopened')==7 and read('projects').count('PASS original CLI readback')==3
assert 'PASS CLI scoped SHA' in read('history') and 'PASS CLI and Swift unavailable' in read('history')
assert 'PASS swift stale' in read('boundary') and 'PASS rotation' in read('search')
assert 'PASS 4 次' in read('cross')
for name in ('jobs-mac3','jobs-swift'):
    assert 'PASS exclusive grant writer' in read(name) and 'PASS cancelling protected' in read(name)
print('PASS source hashes, links, 12 CLI/SDK runs, five loopback cases and high-risk assertions')
