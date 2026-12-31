"""原验收脚本原断言，独立子进程串行运行并保留失败。"""
from pathlib import Path
import ctypes as C,json,sys,os,subprocess as sp,tempfile,csv,shlex,resource
root=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(root/'tests/q23-timeout'))
from original import environment,hashes,LIBS,INPUTS,save
from trial import Trial
t=Path(__file__).resolve().parent
r=root/'reports/q23/async/v3'
assert sys.platform=='darwin' and __debug__
if sys.argv[1]=='child':
    _,_,buf,out,mode=sys.argv
    d=Path(buf)
    dest=Path(out)
    assert Path.cwd().is_relative_to(d) and dest.is_relative_to(r)
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    lib=LIBS['sdk5'] if mode=='sdk' else d/'timed.dylib'
    test=Trial(dest,str(d/'probe.dylib'),lib,'aux','wire' if mode=='wire' else 'control','limited')
    if mode!='sdk':
        dll=test.sdk.lib
        dll.qa_start(os.fsencode(d/'watch'),int(mode[4:]) if mode.startswith('wait') else 0)
    try:
        test.run()
    finally:
        if mode!='sdk':
            dll.qa_save(os.fsencode(dest/'digests.csv'))
            dll.qa_end(os.fsencode(dest/'raw.csv'))
            symbols=json.loads((r/'symbols.json').read_text())
            zero=test.dll.q23_origin()
            with (dest/'raw.csv').open() as f,(dest/'spans.csv').open('x') as g:
                data=list(csv.reader(f))
                w=csv.writer(g);w.writerow(['start_us','wall_us','cpu_us','thread','depth','op'])
                for at,wall,cpu,tid,depth,op in sorted(data[1:],key=lambda x:int(x[0])):
                    w.writerow([int(at)-zero,wall,cpu,tid,depth,symbols.get(op,op)])
else:
    d=Path(os.environ['TMPDIR'])
    assert d==Path.home() and str(d).startswith('/private/tmp/qa.')
    dest=r/sys.argv[1];dest.mkdir()
    files=[LIBS['sdk5'],d/'probe.dylib',d/'timed.dylib',d/'watch',*INPUTS,*t.glob('*.*'),root/"tests/q23-timeout/trial.py",root/"tests/q23-timeout/original.py",*[Path(m.__file__) for m in list(sys.modules.values()) if getattr(m,"__file__",None) and Path(m.__file__).is_relative_to(root)],root/'tests/q23-timeout/probe.c',root/'tests/q22-timeout/storage_probe.c',root/'tests/q22-deadline/drive.py']
    before=hashes(files)
    save(dest/'manifest.json',dict(files=before,argv=sys.argv,python=sys.version))
    sp.run(['shasum','-c','reports/q23/lead/sdk5.ready'],check=True)
    for i,mode in enumerate(sys.argv[2:]):
        case=dest/f'{i:02}-{mode}';case.mkdir()
        with tempfile.TemporaryDirectory(dir=d) as tmp,(case/'process.log').open('x') as log:
            cmd=[sys.executable,'-B',str(Path(__file__).resolve()),'child',str(d),str(case),mode]
            print(shlex.join(cmd),file=log,flush=True)
            code=sp.run(cmd,env=environment(Path(tmp)),cwd=tmp,stdout=log,stderr=sp.STDOUT).returncode
            (case/'rc').write_text(str(code)+'\n')
            print(case.name,code,flush=True)
            if not (case/'timeline.csv').exists():break
    assert before==hashes(files)
    print('inputs unchanged')
