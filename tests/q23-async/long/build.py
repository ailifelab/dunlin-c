"""复用 sdk5 已有链接清单与静态依赖，单独编译计时对象。"""
import os,sys,json,subprocess as sp,hashlib,shlex,re
from pathlib import Path
root=Path.cwd()
t=Path('tests/q23-async/v3')
r=Path('reports/q23/async/long')
d=Path(os.environ['TMPDIR'])
assert sys.platform=='darwin' and d==Path.home() and str(d).startswith('/private/tmp/qa.')
m=Path('build/q23-e/inputs.json')
meta=json.loads(m.read_text())
def sha(f):return hashlib.sha256(Path(f).read_bytes()).hexdigest()
def run(a):
    a=list(map(str,a))
    print(shlex.join(a),flush=True)
    sp.run(a,check=True)
run(['shasum','-c','reports/q23/lead/sdk5.ready'])
run(['clang','--version'])
run(['clang','-std=c11','-Wall','-Wextra','-Werror','-dynamiclib','-Iinclude','tests/q23-timeout/probe.c','-lsqlite3','-o',d/'probe.dylib'])
cmd=meta['command'][:]
sources={x['path']:sha(x['path']) for x in meta['inputs']}
extra=[str(m),str(t.parent/'fs.h'),*map(str,t.glob('*.*')),*[f for f in cmd if f.endswith(('.o','.a'))]]
print('SDK_DIFF',[x['path'] for x in meta['inputs'] if x['sha256']!=sources[x['path']]])
sources.update({f:sha(f) for f in extra})
(r/'sources.json').write_text(json.dumps(sources,indent=1))
flags=cmd[2:next(i for i,x in enumerate(cmd) if x.endswith('.c'))]
units=['desktop/target_envelope.c','desktop/desktop.c','desktop/context_assembly.c','desktop/attachment_projection.c','desktop/macos_discovery.c','modules/context/compaction.c','modules/knowledge/projection.c','dunlin-compact/plugins/agent/async_model.c','dunlin-compact/runtime/runtime.c','dunlin-compact/runtime/config.c','dunlin-compact/plugins/model/model.c']
objects=[]
for i,f in enumerate(units):
    obj=d/f'{i}.o'
    if f in cmd:cmd.remove(f)
    opt=['-include',t.parent/'fs.h'] if i==0 else (['-Ddc_target_envelope_collect=qa_collect'] if i==2 else [])
    run(['cc',*flags,*opt,'-finstrument-functions','-c',f,'-o',obj])
    objects.append(obj)
cmd[-1]=str(d/'timed.dylib')
run([*cmd[:2],*objects,'-I.',t/'digest.c',t/'clock.c',*cmd[2:]])
names={}
for line in sp.check_output(['nm','-n',cmd[-1]],text=True).splitlines():
    row=line.split()
    if len(row)==3 and row[1] in ('t','T'):names[format(int(row[0],16),'x')]=row[2][1:]
(r/'symbols.json').write_text(json.dumps(names))
(d/'watch').write_text(''.join(k+'\n' for k,v in names.items() if re.fullmatch(r'run|async_model_(start|complete|free)|prompted_completion.*|checked_proposal|context_assembly_project|dc_plan_.*|dc_web_project|project.*|dc_compactor_request_views|dc_route_model_view|dc_context_assembly_.*|dc_target_envelope_collect|dunlin_open_with_transports|dunlin_config_read|dunlin_close|source_identity|collect[12]|send_proposal|trace_model|limited_post|complete|ahp_proposal|dc_context_.*tokens|dc_run_with_secret|bounded_tree_top|notify|event|dunlin_request_tools',v)))
assert all(sha(f)==h for f,h in sources.items())
