"""按事故清单核对并直接加载归档夹具，只将库路径及输出目录注入独立 Trial。"""
from pathlib import Path
import sys,os,hashlib,json,subprocess as sp,tempfile,shlex
root=Path(__file__).resolve().parents[2]
timeout=root/'reports/q23/timeout'
old=timeout/'archive-sdk3'
dest=root/'reports/q23/async/historical'
sys.path[:0]=[str(old/'tests/q23-timeout'),str(root/'tests')]
from trial import Trial
from original import environment
lib=root/'build/q23-c/libdunlin-test.dylib'
assert sys.platform=='darwin' and __debug__
def sha(f):return hashlib.sha256(f.read_bytes()).hexdigest()
if len(sys.argv)>1:
    probe=Path(sys.argv[1])
    assert Path.cwd().is_relative_to(probe.parent)
    Trial(dest/sys.argv[2],str(probe),lib,'aux','control','limited').run()
else:
    dest.mkdir()
    d=Path(os.environ['TMPDIR'])
    assert d==Path.home() and str(d).startswith('/private/tmp/qa.')
    manifest=json.loads((timeout/'sdk3-matrix/inputs.json').read_text())
    files={}
    for name,h in manifest['inputs'].items():
        f=old/name if name.startswith('tests/') else root/name
        assert sha(f)==h,f
        files[str(f.relative_to(root))]=h
    probe=d/'historical.dylib'
    cmd=['/usr/bin/clang','-std=c11','-Wall','-Wextra','-Werror','-dynamiclib','-I',str(root/'include'),str(old/'tests/q23-timeout/probe.c'),'-lsqlite3','-o',str(probe)]
    print(shlex.join(cmd),flush=True)
    sp.run(cmd,check=True)
    files[str(probe)]=sha(probe)
    for mod in list(sys.modules.values()):
        if getattr(mod,'__file__',None) and Path(mod.__file__).is_relative_to(root):
            f=Path(mod.__file__);files[str(f.relative_to(root))]=sha(f)
    (dest/'inputs.json').write_text(json.dumps(files,indent=2))
    for n in range(8):
        name=f'{n:02}-sdk'
        case=dest/name;case.mkdir()
        with tempfile.TemporaryDirectory(dir=d) as scratch,(case/'process.log').open('x') as log:
            cmd=[sys.executable,'-B',str(Path(__file__).resolve()),str(probe),name]
            print(shlex.join(cmd),file=log,flush=True)
            rc=sp.run(cmd,env=environment(Path(scratch)),cwd=scratch,stdout=log,stderr=sp.STDOUT).returncode
            print(name,rc,flush=True)
            (case/'rc').write_text(str(rc)+'\n')
            if not (case/'timeline.csv').exists():break
    assert all(sha(root/f)==h for f,h in files.items())
    print('inputs unchanged')
