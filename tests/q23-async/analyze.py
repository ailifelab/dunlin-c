"""按进程单调时钟对齐，不合计嵌套区间，不把无请求场次填成零延迟。"""
from pathlib import Path
import csv,json,statistics,hashlib
r=Path('reports/q23/async')
def read(f):
    with f.open() as stream:
        return [{k:int(v) if k not in ('op','operation','body','envelope','source') else v for k,v in row.items()} for row in csv.DictReader(stream)]
def save(file,rows):
    with file.open('w') as f:
        w=csv.DictWriter(f,fieldnames=list(rows[0]))
        w.writeheader();w.writerows(rows)
def first(rows,name):
    return next((x for x in rows if x.get('op',x.get('operation'))==name),{})
def at(rows,name):return first(rows,name).get('start_us')
def wall(rows,name):return first(rows,name).get('wall_us')
def delta(a,b):return a-b if a is not None and b is not None else None
def one(d):
    o=json.loads((d/'observation.json').read_text())
    v=read(d/'timeline.csv')
    s=read(d/'spans.csv') if (d/'spans.csv').exists() else []
    run=first([x for x in s if x['depth']==0],'run')
    a=run.get('start_us')
    tid=run.get('thread',first(v,'model.request').get('thread'))
    w=[x for x in s if x['thread']==tid and a<=x['start_us']<=a+run['wall_us']]
    env=[x for x in w if x['op']=='dc_target_envelope_collect']
    req=at(v,'model.request')
    commit=at(v,'chat.commit')
    http=o['handlers'][0]['handlerUs']-o['originUs'] if o['handlers'] else None
    transport=at([x for x in w if req and x['start_us']>req],'limited_post')
    cleanup=[x for x in s if x['op']=='async_model_free']
    ops='lstat realpath mkdtemp mkdir open write close unlink rmdir'.split()
    fs=[x for x in w if x['op'] in ops]
    pre=[x for x in v if x['thread']==tid and x['operation']=='shm' and x['start_us']>=commit]
    di=read(d/'digests.csv') if (d/'digests.csv').exists() else []
    pairs=[(x,y) for x,y in zip(di[::2],di[1::2]) if x['thread']==y['thread'] and x['status']==y['status']==0]
    def same(x,y):return all(x[k]==y[k] for k in ('bytes','source','body','envelope','lower'))
    return dict(case=d.name,rc=int((d/'rc').read_text()),http=len(o['requests']),status=o['result']['status'],
        turn=at(v,'turn.start'),commit=commit,launch=at(s,'async_model_start'),worker=a,thread=tid,
        launch_worker=delta(a,at(s,'async_model_start')),plan=wall(w,'dc_plan_project'),read=wall(w,'dc_plan_read'),
        fourth_shm=pre[3]['start_us'] if len(pre)>=4 else None,fifth_shm=pre[4]['start_us'] if len(pre)>=5 else None,
        view=wall(w,'dc_compactor_request_views'),observe=wall(w,'dc_context_assembly_observe'),
        projection=wall(w,'context_assembly_project'),projection_cpu=first(w,'context_assembly_project').get('cpu_us'),
        full=env[0]['wall_us'] if env else None,protected=env[1]['wall_us'] if len(env)>1 else None,
        fs_calls=len(fs) if s else None,fs_total=sum(x['wall_us'] for x in fs) if s else None,
        fs_max=max((x['wall_us'] for x in fs),default=None),config=sum(x['wall_us'] for x in w if x['op']=='dunlin_config_read') if s else None,
        injected=wall(w,'injected.wait'),trace=at(w,'trace_model'),request=req,callback=wall(v,'model.request'),transport=transport,
        handler=http,worker_request=delta(req,a),commit_request=delta(req,commit),commit_handler=delta(http,commit),
        first_worker_wall=run.get('wall_us'),first_worker_cpu=run.get('cpu_us'),polls=sum(x['operation']=='cancel.poll' for x in v),
        last_free=cleanup[-1]['start_us'] if cleanup else None,join=cleanup[-1]['wall_us'] if cleanup else None,
        end=at(v,'turn.end'),returned=o['pythonReturnUs']-o['originUs'],cpu=o['cpuNs']//1000,
        pairs=len(pairs) if di else None,identical=sum(same(x,y) for x,y in pairs) if di else None,
        first_identical=same(*pairs[0]) if pairs else None,unchanged=o['filesUnchanged'],partial=o['partial'])
for folder in ('natural','v3/paired','replay','historical'):
    if not (r/folder).exists():continue
    rows=[one(d) for d in sorted((r/folder).glob('*-*')) if (d/'rc').exists()]
    if not rows:continue
    save(r/folder/'summary.csv',rows)
    for mode in ('sdk','timed'):
        batch=[x for x in rows if x['case'].endswith('-'+mode)]
        if not batch:continue
        print(folder,mode,len(batch),'rc', [x['rc'] for x in batch])
        for k in rows[0]:
            values=[x[k] for x in batch if type(x[k]) is int]
            if values and k!='thread':print(k,min(values),statistics.median(values),max(values))
    for x in rows:
        if x['rc']:print(x)
