"""独立进程串行，按十次一包落盘。异常保留原始证据，不做失败重试。"""
from pathlib import Path
import json,os,sys,subprocess as sp,shlex,zipfile,tempfile,time,resource,shutil,csv
root=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(root/'tests/q23-timeout'))
from trial import Trial
from original import environment,hashes,save,INPUTS
d=Path(os.environ['TMPDIR'])
t=Path(__file__).resolve().parent
out=root/'reports/q23/async/long'
r=out/sys.argv[1]
r.mkdir()
assert sys.platform=='darwin' and __debug__ and d==Path.home() and str(d).startswith('/private/tmp/qa.')
files=[d/'watch',d/'timed.dylib',d/'probe.dylib',t/'batch.py',t/'sample.py',out/'symbols.json',*INPUTS,*[Path(m.__file__) for m in list(sys.modules.values()) if getattr(m,'__file__',None) and Path(m.__file__).is_relative_to(root)]]
before=hashes(files)
save(r/'inputs.json',dict(files=before,argv=sys.argv,python=sys.version,nice=os.getpriority(os.PRIO_PROCESS,0)))
def run(i,z):
    mode='full' if i%50==25 else 'short'
    with tempfile.TemporaryDirectory(dir=d) as tmp:
        cwd=Path(tmp)
        e=cwd/'ev';e.mkdir()
        cmd=[sys.executable,'-B',str(t/'sample.py'),str(d),str(e),mode]
        with (e/'run.log').open('x') as log:
            print(shlex.join(cmd),file=log,flush=True)
            start=time.monotonic()
            try:rc=sp.run(cmd,cwd=cwd,env=environment(cwd),stdout=log,stderr=sp.STDOUT,timeout=30).returncode
            except sp.TimeoutExpired:rc=124
        rss=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
        ms=round(1000*(time.monotonic()-start))
        save(e/'exit.json',dict(index=i,mode=mode,rc=rc,ms=ms,peak_bytes=rss))
        for f in e.iterdir():z.write(f,f'{i:03}/{f.name}')
        assert (e/'spans.csv').exists() and (e/'timeline.csv').exists()
        rows=list(csv.DictReader((e/'spans.csv').open()))
        read=next((s for s in rows if s['op']=='dc_plan_read'),None)
        trace=next((s for s in rows if s['op']=='trace_model' and read and s['thread']==read['thread']),None)
        gap=int(trace['start_us'])-int(read['start_us'])-int(read['wall_us']) if trace else -1
        print(i,mode,rc,gap,ms,rss,flush=True)
        if gap>=20000 or gap<0 or rc:
            shutil.copytree(e,r/f'flag-{i:03}')
        assert rss<512*1024*1024
        return rc
failures=0
for base in range(0,300,10):
    assert shutil.disk_usage(d).free>512*1024*1024
    assert sum(f.stat().st_size for f in r.rglob('*') if f.is_file())<96*1024*1024
    with zipfile.ZipFile(r/f'{base:03}.zip','x',zipfile.ZIP_DEFLATED,compresslevel=3) as z:
        for i in range(base,base+10):
            failures+=int(bool(run(i,z)))
            assert failures<5
            time.sleep(.12)
    assert before==hashes(files)
print('complete',failures,flush=True)
