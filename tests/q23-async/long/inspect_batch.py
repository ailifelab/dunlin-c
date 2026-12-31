"""从压缩证据重算首个计划读、请求轨迹、线程时间与响应到达，不合计嵌套耗时。"""
import csv,io,json,math,statistics,zipfile,sys
from pathlib import Path
r=Path('reports/q23/async/long/series')
def read(z,i,name):
    return z.read(f'{i:03}/{name}').decode()
def rows(z,i,name):
    return list(csv.DictReader(io.StringIO(read(z,i,name))))
def data(z,i,name):
    return json.loads(read(z,i,name))
def get(xs,name):
    return next(x for x in xs if x.get('op',x.get('operation'))==name)
def at(x):return int(x['start_us'])
def wall(x):return int(x['wall_us'])
def cpu(x):return int(x['cpu_us'])
def end(x):return at(x)+wall(x)
def measure(z,i):
    meta=data(z,i,'exit.json')
    o=data(z,i,'observation.json')
    s=rows(z,i,'spans.csv');v=rows(z,i,'timeline.csv');di=rows(z,i,'digests.csv')
    assert meta['index']==i and o['config']['task_timeout_ms']==1500 and o['config']['timeout_ms']==5000
    assert not o['injected'] and not any(x['op']=='injected.wait' for x in s)
    assert not any(x['operation']=='approval.denied' for x in v)
    if meta['rc']!=0:return dict(meta,reason=o.get('assertion','nonzero'))
    full=meta['mode']=='full'
    assert full==(i%50==25)
    assert o['filesUnchanged'] and not o['partial'] and o['snapshots'][0]==o['snapshots'][1] and not o['errors']
    assert o['result']['status']==('timeout' if full else 'completed')
    assert [x['phase'] for x in o['requests']]==(['read']*4+['overflow','summary-timeout'] if full else ['first-final'])
    assert o['requests'][0]['sent'] and o['requests'][0]['stream']
    if not full:assert not [x for x in v if x['operation'].startswith('tool.')]
    w=get([x for x in s if x['depth']=='0'],'run')
    tid=w['thread']
    x=[j for j in s if j['thread']==tid and at(w)<=at(j)<=end(w)]
    plan=get(x,'dc_plan_read');trace=get(x,'trace_model');proj=get(x,'context_assembly_project')
    req=get(v,'model.request');commit=get(v,'chat.commit')
    assert req['thread']==tid and at(commit)<=at(w)<=at(plan)<=end(plan)<=at(trace)<=at(req)<=end(trace)
    assert int(di[0]['bytes'])==o['requests'][0]['bytes'] and len(di)==(10 if full else 2)
    assert all(di[0][k]==di[1][k] for k in ['thread','bytes','lower','source','body','envelope'])
    assert di[0]['thread']==tid and di[0]['status']==di[1]['status']=='0'
    shm=[j for j in v if j['thread']==tid and j['operation']=='shm']
    scopes=[j for j in x if at(j)>=end(plan) and end(j)<=at(trace)]
    env=[j for j in scopes if j['op']=='dc_target_envelope_collect']
    assert len(env)==2
    fs=[j for j in scopes if j['op'] in 'lstat realpath mkdtemp mkdir open write close unlink rmdir'.split()]
    assert len(fs)==22
    worst=max(fs,key=wall)
    # 以叶子区间和父级自身区间区分等待位置，未采样的子调用留在父级中。
    costs=[]
    for j in scopes:
        children=[k for k in scopes if int(k['depth'])==int(j['depth'])+1 and at(j)<=at(k) and end(k)<=end(j)]
        costs.append((wall(j)-sum(map(wall,children)),j['op'],cpu(j)-sum(map(cpu,children))))
    own,op,used=max(costs)
    return dict(meta,thread=tid,bytes=di[0]['bytes'],commit=at(commit),worker=at(w),plan=at(plan),read_end=end(plan),
        fourth=at(shm[3]),fifth=at(shm[4]),trace=at(trace),request=at(req),handler=o['handlers'][0]['handlerUs']-o['originUs'],
        gap=at(trace)-end(plan),plan_wall=wall(plan),shm_gap=at(shm[4])-at(shm[3]),projection=wall(proj),
        proj_cpu=cpu(proj),proj_wall_minus_cpu=wall(proj)-cpu(proj),full_view=wall(env[0]),protected=wall(env[1]),
        fs=sum(map(wall,fs)),fs_cpu=sum(map(cpu,fs)),fs_max=wall(worst),fs_op=worst['op'],
        max_self=own,self_op=op,self_cpu=used,trace_wall=wall(trace),callback=wall(req),
        worker_wall=wall(w),worker_cpu=cpu(w),commit_request=at(req)-at(commit),commit_handler=o['handlers'][0]['handlerUs']-o['originUs']-at(commit),
        process_cpu=o['cpuNs']//1000,returned=o['pythonReturnUs']-o['originUs'])
n=int(sys.argv[1])
results=[]
for base in range(0,n,10):
    with zipfile.ZipFile(r/f'{base:03}.zip') as z:
        assert z.testzip() is None
        for i in range(base,base+10):
            try:results.append(measure(z,i))
            except Exception:
                print('check failed',i)
                raise
ok=[x for x in results if not x['rc']]
print('sample count',len(results),'errors',[x for x in results if x['rc']])
print('bytes',sorted(set(x['bytes'] for x in ok)))
if n==300:
    assert 'complete ' in (r.parent/'series.log').read_text()
    with (r.parent/'summary.csv').open('x') as stream:
        cols=list(dict.fromkeys(k for x in results for k in x))
        writer=csv.DictWriter(stream,fieldnames=cols);writer.writeheader();writer.writerows(results)
for mode in ['all','short','full']:
    group=[x for x in ok if mode=='all' or x['mode']==mode]
    if not group:continue
    print(mode,len(group),'min median p95 p99 max index_max')
    for k in 'gap plan_wall shm_gap projection proj_cpu proj_wall_minus_cpu full_view protected fs fs_max trace_wall callback commit_request commit_handler returned peak_bytes'.split():
        values=sorted(x[k] for x in group)
        print(k,values[0],statistics.median(values),values[math.ceil(len(values)*.95)-1],values[math.ceil(len(values)*.99)-1],values[-1],max(group,key=lambda x:x[k])['index'])
for x in sorted(ok,key=lambda x:-x['gap'])[:5]:
    print('slowest',x['index'],x['gap'],x['projection'],x['proj_cpu'],x['max_self'],x['self_op'],x['self_cpu'])
