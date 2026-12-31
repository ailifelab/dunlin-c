"""使用同批包内命令和测试库，在独立数据根串行复验。"""
import json,sys,os,runpy,re,shutil
from pathlib import Path
import run
here=Path(__file__).resolve().parent
out=run.out=run.out/'mac3'
lib=run.lib=run.root/'build/q23-e/libdunlin-test.dylib'
work=out/'.work'
lead=out.parent.parent/'lead'
tag=sys.argv[2]
assert tag.isalnum()
pins={}
for name in ['mac3.ready','sdk5.ready']:
    assert (lead/name).read_bytes()==(out/name).read_bytes()
    for h,p in re.findall(r'^([a-f0-9]{64})  (.+)$',(out/name).read_text(),re.M):
        pins[str((run.root if p.startswith('build/') else run.app.parent)/p)]=h
assert len(pins)==5 and pins[str(lib)] and pins[str(run.cli)]
def check():
    assert all(run.digest(Path(p))==h for p,h in pins.items())
    before,after=[lead/('mac3-'+key+'.json') for key in ('before','after')]
    late=json.loads(after.read_text())
    assert late.pop('tests/q23-timeout/progress_audit.py')=='33ed1ae9ac47a8ccea4029e0f7e596c69dc4d73657b9ee8011c38ec7846a9a0b'
    assert late==json.loads(before.read_text())
    inputs=json.loads(before.read_text())
    sources=json.loads((out/('swift'+tag+'-swift.json')).read_text())
    for p,h in sources.items():
        assert inputs[p]==h==run.digest(Path(p)),p
    return dict(pins=pins,inputs=run.digest(before),after=run.digest(after),swift=sources)
def script(name,label):
    sys.argv=[str(here/name),label]
    try:runpy.run_path(sys.argv[0],run_name='__main__')
    except SystemExit as exc:
        if exc.code:raise
stage=sys.argv[1]
debug=stage.startswith('debug')
host=work/('debug' if debug else '.')/'team.dylib'
if debug:
    lib=run.app/'Dunlin Copilot.debug.dylib'
if stage=='debugBuild':
    start=check()
    host.parent.mkdir()
    meta=json.loads((out/('swift'+tag+'.json')).read_text())
    assert run.digest(work/'Host.swift')==meta['before'][str(work/'Host.swift')]
    cmd=meta['command'][:-3]+[lib,'-Xlinker','-rpath','-Xlinker',run.app,'-o',host]
    assert run.run(stage+tag,cmd)
    assert start==check()
elif stage=='build':
    assert all(run.digest(Path(p))==h for p,h in pins.items())
    script('compile.py','swift'+tag)
    shutil.copyfile(work/'Host.swift',out/('host'+tag+'.input.txt'))
    (work/tag).mkdir()
    script('button.py',tag)
    print('PASS ready',check()['inputs'])
else:
    start=check()
    os.environ['Q23_TEAM_SWIFT']=str(host)
    cases=dict(edgefinal='q23-team/mac2_edges',pinned='q23-team/mac2_edges',edges='q23-team/mac2_edges',cli='cli_desktop_collab',live='cli_desktop_collab_live',closed='q23-team/lineage_closed',bounds='q23-team/bounds',helper='cli_desktop_helpers',helperq='q22_helpers_queue',native='q23-team/native_policy',goals='cli_desktop_plans',recovery='cli_desktop_history_waiting',frozen='cli_desktop_history')
    failed=[]
    for name in sys.argv[3:]:
        os.environ['CASES']=name
        args=['permissions','review_override','permission_guards'] if name=='frozen' else []
        if name in ('edges','pinned','edgefinal'):args.append(host)
        scriptname=cases.get(name,'q23-team/roundtrip')
        if not run.run(("debug" if debug else "")+name+tag,[sys.executable,'-Bu','tests/'+scriptname+'.py',run.cli,lib,*args]):failed.append(name)
    assert check()==start
    with (out/(stage+tag+'.json')).open('x') as f:json.dump(dict(start,cases=sys.argv[3:],failed=failed),f,indent=2)
    if failed:sys.exit(str(failed))
