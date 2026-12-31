"""在签名的 macOS Worker Guest 内执行原版 Workflow，回环模型用屏障核查真实文件回执。"""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from collections import Counter

from desktop_skill_draft_management import SDK, wire

if not __debug__ or sys.platform != 'darwin':
    raise SystemExit('需要 macOS 且必须启用断言')

sdk = SDK(sys.argv[1])
assets, node = [Path(x).resolve(strict=True) for x in sys.argv[2:4]]
P, S = C.c_void_p, C.c_char_p
Event = C.CFUNCTYPE(None, P, S, S)
Approval = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approval), ('cancelled', Cancel)]


sdk.lib.dc_agent_execute.argtypes = [P, S, S, S, C.POINTER(Hooks)]
sdk.lib.dc_agent_execute.restype = P
sdk.lib.dc_open_agent_worker.argtypes = [P]
sdk.lib.dc_open_agent_worker.restype = P


def call(name, **arguments):
    return dict(role='assistant', content=None, tool_calls=[dict(id='owned-'+name, type='function',
        function=dict(name=name, arguments=json.dumps(arguments)))])


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def helpers():
    result = subprocess.run(['pgrep', '-P', str(os.getpid()), '-x', 'dunlin-worker-guest-helper'],
                            stdout=subprocess.PIPE, text=True)
    assert result.returncode in (0, 1)
    return set(result.stdout.split())


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == '/v1/chat/completions' and 'Authorization' not in self.headers
            proposal = self.server.respond(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
            if proposal is None:
                self.send_error(400, 'owned rejection')
                return
            reason = 'tool_calls' if 'tool_calls' in proposal else 'stop'
            data = wire(dict(choices=[dict(index=0, message=proposal, finish_reason=reason)]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except Exception:
            self.server.errors.append(traceback.format_exc())
            self.send_error(400)


def exercise(scenario, capacity, count):
    jobs = [scenario+'-'+str(i) for i in range(count)]
    serial = scenario.startswith('serial-')
    typed = scenario.startswith('typed-')
    repair = scenario.endswith('repair')
    collision = scenario.endswith('conflict') or repair
    paths = {job: (scenario if collision else job)+'.txt' for job in jobs}
    for name in paths.values():
        (work/name).write_text('初始 '+name)
    plan = dict(meta=dict(name='flow', description='owned'), tools='project', args={'jobs': jobs},
                script="return await parallel(args.jobs.map(job => () => agent(job)))")
    if serial:
        assert count == capacity == 1
        plan.pop('tools')
    if typed:
        plan['script'] = 'return await parallel(args.jobs.map(job => () => agent(job,{schema:args.schema})))'
    if scenario == 'pipeline':
        plan['script'] = """return await pipeline([...args.jobs,'drop'],
            (value,item) => { if(item==='drop') throw Error('one failed'); return item },
            value => agent(value,{schema:args.schema}), value => value.id)"""
    if scenario == 'pipeline' or typed:
        plan['args']['schema'] = dict(type='object', properties=dict(id=dict(type='string')),
                                      required=['id'], additionalProperties=False)
    if scenario == 'invalid':
        plan['tools'] = 'shell'
    observations, approvals, origins, snapshots = [], [], [], []
    barriers = [threading.Barrier(min(capacity, count-i), timeout=6) for i in range(0, count, capacity)]
    replies, failures = {}, []
    conflicts, renewed = [], {}
    landed = threading.Event()
    get = lambda op, **fields: sdk.get(db, op, **fields)
    saved = get('agents.setLimits', concurrency=capacity, maxChildren=8, timeoutSeconds=90)
    assert saved['concurrency'] == capacity
    assert not helpers()

    def respond(request):
        messages = request['messages']
        task = next(m['content'] for m in reversed(messages) if m['role']=='user')
        current = messages[-1]
        catalog = {item['function']['name']: item['function'] for item in request.get('tools', [])}
        if task == scenario:
            if current['role']=='user':
                options = catalog['workflow']['parameters']['properties']
                assert options.get('tools',{}).get('enum')==['project'],options
                return call('workflow', **plan)
            assert current['tool_call_id']=='owned-workflow',current
            observations.append(current['content'])
            return dict(role='assistant', content='owner received result')
        assert task in jobs,task
        allowed = {'read','read_file','list_files','glob','grep','write','write_file','edit','patch_file'}
        if scenario == 'pipeline' or typed:
            assert catalog['structured_output']['parameters']==plan['args']['schema']
            allowed.add('structured_output')
        assert 'read_file' in catalog, sorted(catalog)
        if not serial:
            assert not set(catalog)-allowed,sorted(catalog)
        if scenario == 'readonly':
            assert not {'write','edit','write_file','patch_file'}.intersection(catalog)
        name = paths[task]
        if current['role']=='user':
            return call('read_file',path=name)
        assert current['role']=='tool',current
        if current['tool_call_id']=='owned-read_file':
            record = json.loads(current['content'])
            assert record['path']==name and record['text']=='初始 '+name
            assert record['sha256']==digest('初始 '+name)
            # 同一组中所有读回执都必须到达后才放行，防止串行请求看上去像并行。
            assert len(helpers())==1,helpers()
            barriers[jobs.index(task)//capacity].wait()
            if scenario=='pipeline':
                return call('structured_output',id=task)
            if scenario=='readonly':
                return dict(role='assistant',content='read '+task)
            if scenario=='partial' and task==jobs[0]:
                return None
            if serial:
                # 在读取和提议之间模拟隔离工作区的外部编辑，用旧摘要写入必须被拒绝。
                (work/name).write_text('external')
                landed.set()
            return call('write_file',path=name,text=task,expected_sha256=record['sha256'])
        if current['tool_call_id']=='renew-read':
            record = json.loads(current['content'])
            previous = 'external' if serial else next(j for j in jobs if j!=task)
            assert repair and conflicts==[task] and record['path']==name and record['text']==previous
            assert record['sha256']==digest(previous)==digest((work/name).read_text())
            renewed[task]=record['sha256']
            action=call('write_file',path=name,text=task,expected_sha256=renewed[task])
            action['tool_calls'][0]['id']='renew-write'
            return action
        expected_id='renew-write' if task in renewed else 'owned-write_file'
        assert current['tool_call_id']==expected_id and task not in replies,current
        if scenario=='deny' and task==jobs[0]:
            assert (work/name).read_text()=='初始 '+name,current
            replies[task]='denied'
        else:
            record = json.loads(current['content'])
            if record.get('error'):
                assert collision and record['error']=='file_version_conflict',record
                assert record['reason']=='digest_mismatch' and record['effectApplied'] is False
                assert not conflicts
                conflicts.append(task)
                if repair:
                    # 先见到原写入者的磁盘和工具回执，再触发重读。第二次写入仍须单独授权。
                    assert landed.wait(6)
                    action=call('read_file',path=name)
                    action['tool_calls'][0]['id']='renew-read'
                    return action
                replies[task]='conflict'
            else:
                assert record['status']=='written' and record['sha256']==digest(task),record
                assert (work/name).read_text()==task
                replies[task]='written'
                landed.set()
        if typed:
            return call('structured_output',id=task)
        return dict(role='assistant',content=task+' '+replies[task])

    server.respond = respond

    @Event
    def event(_, name, data):
        if name==b'agent.approval':
            origins.append(json.loads(data))
        if name==b'agent.children':
            snapshots.append(json.loads(data))

    @Approval
    def approve(_, name, data):
        try:
            tool,args = name.decode(),json.loads(data)
            source = origins[-1]
            approvals.append((tool,args,source['job']))
            if tool=='workflow':
                assert source['job']==scenario and scenario!='invalid' and args==plan
                return 1
            if tool=='delegate_agent':
                assert source['job']==scenario and args['task'] in jobs and args['context']=='fresh'
                assert args.get('tools')==plan.get('tools'),args
                assert args.get('schema')==plan['args'].get('schema'),args
                return 1
            task = source['task']
            assert tool=='write_file' and task in jobs and source['job'].startswith('child-')
            approved_digest=renewed.get(task,digest('初始 '+paths[task]))
            assert args==dict(path=paths[task],text=task,expected_sha256=approved_digest)
            return int(scenario!='deny' or task!=jobs[0])
        except Exception:
            failures.append(traceback.format_exc())
            return 0

    hooks = Hooks(None,event,approve,Cancel(lambda _: 0))
    get('agents.create',id=scenario,project='owned',model='local',task=scenario,revision=revision)
    config = get('config.model',id='local',revision=revision)
    config.update(stream=False,desktop_tools='readOnly' if scenario=='readonly' else 'ask',tool_timeout_ms=20000)
    if serial:
        config['desktop_file_profile']='dsh-rc3'
    outcome = sdk.take(sdk.lib.dc_agent_execute(db,scenario.encode(),wire(config),b'',C.byref(hooks)))
    children = [j for j in get('agents.list') if j['parent']==scenario]
    assert not server.errors and not failures,(server.errors,failures)
    assert not helpers() and not list((state/'Compatibility'/'dsh').glob('workflow.*'))
    if scenario=='invalid':
        assert not approvals and not children and not replies
        assert len(observations)==1 and 'Invalid arguments' in observations[0],observations
        print('PASS invalid scope rejected before admission',flush=True)
        return
    assert outcome['status']=='completed' and len(observations)==1,(outcome,observations,approvals)
    result = json.loads(observations[0])
    assert result['stopReason']=='completed' and result['agentsStarted']==count,result
    assert len(children)==count and {j['id'] for j in children}==set(result['children']),children
    assert [a[1]['task'] for a in approvals if a[0]=='delegate_agent']==jobs,approvals
    assert max(item['running'] for item in snapshots)==min(count,capacity),snapshots
    assert all(not barrier.broken and not barrier.n_waiting for barrier in barriers)
    if scenario=='pipeline':
        assert result['value']==jobs+[None],result
        assert all(j['state']=='succeeded' for j in children)
    elif scenario=='readonly':
        assert result['value']==['read '+j for j in jobs],result
        assert not replies
    else:
        expected = [j+' '+replies[j] if j in replies else None for j in jobs]
        if serial:
            # 普通子任务有独立的收尾摘要。应逐字保留已落盘的最终回复，不用原模型草稿冒充它。
            saved=sdk.take(sdk.lib.dc_messages(db,children[0]['chat'].encode()))
            assert saved[-1]['role']=='assistant' and result['value']==[saved[-1]['content']],(saved[-1],result)
            if not repair:
                assert '文件版本冲突' in result['value'][0] and '未完成' in result['value'][0],result
        else:
            assert result['value']==([dict(id=j) for j in jobs] if typed else expected),result
        if scenario=='partial':
            failure, = result['childFailures']
            assert failure['status']=='failed' and failure['child']==result['children'][0],result
            assert jobs[0] not in replies and replies[jobs[1]]=='written'
        elif collision:
            affected,=conflicts
            child,=[j for j in children if j['task']==affected]
            assert all(j['state']=='succeeded' and j['outcome']=='completed' for j in children),children
            records=get('tools.list',chat=child['chat'],query='write_file')['items']
            results=[get('tools.detail',chat=child['chat'],id=r['id']) for r in sorted(records,key=lambda r:r['id'])]
            assert len(results)==1+int(repair)
            assert all(r['stage']=='committed' and r['grantID']>0 and not r['unknownEffect'] for r in results),results
            assert len({r['grantID'] for r in results})==len(results)
            assert json.loads(results[0]['result'])['error']=='file_version_conflict'
            reviews=[args['expected_sha256'] for name,args,job in approvals if name=='write_file' and job==child['id']]
            before=digest('初始 '+paths[affected])
            if repair:
                assert reviews==[before,renewed[affected]] and before!=renewed[affected]
                assert sorted(replies.values())==['written']*count
                assert (work/paths[affected]).read_text()==affected
                assert json.loads(results[-1]['result'])['sha256']==digest(affected)
                assert not result.get('childFailures') and not any(j.get('effectFailure') for j in children)
                assert '文件版本冲突' not in outcome['text'] and '任务未完成' not in outcome['text'],outcome
            else:
                assert reviews==[before] and not renewed
                if serial:
                    assert replies=={affected:'conflict'} and (work/paths[affected]).read_text()=='external'
                else:
                    assert sorted(replies.values())==['conflict','written'],replies
                    assert (work/paths[jobs[0]]).read_text()==next(j for j in jobs if replies[j]=='written')
                assert child.get('effectFailure')=='file_version_conflict',child
                assert result.get('childFailures')==[dict(child=child['id'],status='completed',
                                                         effectFailure='file_version_conflict')],result
                assert '文件版本冲突' in outcome['text'] and '任务未完成' in outcome['text'],outcome
                assert 'owner received result' not in outcome['text'] and f'{count-1}/{count}' in outcome['text']
            print('effects',scenario,'reviews',reviews,'childFailures',result.get('childFailures',[]),flush=True)
        elif scenario=='deny':
            # 显式拒绝会直接终止该子回合，只有父级回执能确认其结果。
            failure, = result['childFailures']
            assert failure['status']=='denied' and failure['child']==result['children'][0],result
            assert (work/paths[jobs[0]]).read_text()=='初始 '+paths[jobs[0]]
            assert jobs[0] not in replies and result['value'][0] is None
            replies[jobs[0]]=failure['status']
            assert replies=={jobs[0]:'denied',jobs[1]:'written'},replies
        else:
            assert replies=={j:'written' for j in jobs},replies
    print('PASS',scenario,'slots',capacity,'count',count,'receipts',result['value'],
          'states',sorted(j['state'] for j in children),'reviews',len(approvals),flush=True)


def exercise_lease(mode):
    # 三个独立项目公用同一身份。第一个根任务占用一个槽，第二个在子任务结算后抢先取得最后一个槽。
    get = lambda op, **fields: sdk.get(db, op, **fields)
    root_id = 'flow-'+mode
    serial = mode.startswith('serial')
    tasks = [root_id+'-'+str(i) for i in range(1 if serial else 2)]
    blockers = [root_id+'-a',root_id+'-b']
    if mode=='cancel-child':
        blockers.pop()
    for task in tasks:
        (work/(task+'.txt')).write_text('before '+task)
    plan = dict(meta=dict(name='lease',description='owned'), tools='project', args={'jobs':tasks},
                script='return await parallel(args.jobs.map(job => () => agent(job)))')
    if serial:
        plan.pop('tools')
        plan['script']='return [await agent(args.jobs[0])]'
    saved = get('agents.setLimits', concurrency=2, maxChildren=8, timeoutSeconds=45)
    assert saved['concurrency']==2 and not helpers()
    get('agents.create', id=root_id, project='owned', task=root_id, model='local', revision=revision)
    for name in blockers:
        path=work.parent/name
        path.mkdir(mode=0o700)
        get('projects.create',id=name,name=name,path=str(path),instructions='',model='local',policy='ask',context=[])
        get('agents.create', id=name, project=name, task=name, model='local', revision=revision)
    workers = {name:sdk.lib.dc_open_agent_worker(db) for name in [root_id]+blockers}
    assert all(workers.values())
    config = get('config.model',id='local',revision=revision)
    config.update(stream=False,desktop_tools='ask',tool_timeout_ms=4000 if mode=='timeout' else 18000)
    if serial:
        config['desktop_file_profile']='dsh-rc3'
    entered = {name:threading.Event() for name in blockers}
    release = {name:threading.Event() for name in blockers}
    child_active, child_go, pinned, cancel = (threading.Event() for _ in range(4))
    answers, observations, reads, writes, failures = {}, [], [], [], []
    snapshots, details, origins, grants = [], [], [], []
    settled = threading.Event()

    def states():
        return {j['task']:j['state'] for j in get('agents.list')
                if j['id'] in workers or j['parent']==root_id}

    def respond(request):
        current = request['messages'][-1]
        task = next(m['content'] for m in reversed(request['messages']) if m['role']=='user')
        if task in blockers:
            assert not entered[task].is_set() and current['role']=='user'
            entered[task].set()
            assert release[task].wait(24),task
            return dict(role='assistant',content='released '+task)
        if task==root_id:
            if current['role']=='user':
                return call('workflow',**plan)
            assert current['tool_call_id']=='owned-workflow',current
            if len(blockers)>1:
                assert release[blockers[1]].is_set(),'父任务在执行槽释放前已继续推理'
            observations.append(current['content'])
            return dict(role='assistant',content='parent resumed')
        assert task in tasks,task
        path = task+'.txt'
        if current['role']=='user':
            return call('read_file',path=path)
        record = json.loads(current['content'])
        if current['tool_call_id']=='owned-read_file':
            assert record['path']==path and record['text']=='before '+task and record['sha256']==digest('before '+task)
            assert len(helpers())==1
            reads.append(task)
            child_active.set()
            assert child_go.wait(8)
            return call('write_file',path=path,text='after '+task,expected_sha256=record['sha256'])
        assert current['tool_call_id']=='owned-write_file' and record['status']=='written'
        assert record['sha256']==digest('after '+task) and (work/path).read_text()=='after '+task
        writes.append(task)
        return dict(role='assistant',content=task)
    server.respond=respond

    @Event
    def event(_, name, payload):
        try:
            if name==b'agent.approval':
                origins.append(json.loads(payload))
            if name==b'agent.children':
                summary=json.loads(payload)
                snapshots.append(summary)
                if summary['succeeded']==len(tasks) and len(blockers)==2 and not pinned.is_set():
                    # 进度查询已释放 SQLite 快照。只有另一个根任务的真实模型请求抵达才返回。
                    threads[blockers[1]].start()
                    assert entered[blockers[1]].wait(6)
                    pinned.set()
            if name==b'agent.children.states':
                details.append(json.loads(payload))
        except BaseException:
            failures.append(traceback.format_exc())

    @Approval
    def approve(_, name, payload):
        try:
            args = json.loads(payload)
            source = origins[-1]
            grants.append((name.decode(),source['job']))
            if name==b'workflow':
                return int(source['job']==root_id and args==plan)
            if name==b'delegate_agent':
                assert source['job']==root_id and args['task'] in tasks
                expected=dict(task=args['task'],context='fresh')
                if not serial:
                    expected['tools']='project'
                return int(args==expected)
            task=source['task']
            assert source['job'].startswith('child-') and task in tasks
            return int(name==b'write_file' and args==dict(path=task+'.txt',text='after '+task,
                        expected_sha256=digest('before '+task)))
        except BaseException:
            failures.append(traceback.format_exc())
            return 0

    hooks = Hooks(None,event,approve,Cancel(lambda _: int(cancel.is_set())))

    def execute(name):
        try:
            answers[name]=sdk.take(sdk.lib.dc_agent_execute(workers[name],name.encode(),wire(config),b'',
                                   C.byref(hooks) if name==root_id else None))
        except BaseException:
            failures.append(traceback.format_exc())
        finally:
            if name==root_id:
                settled.set()

    threads={name:threading.Thread(target=execute,args=(name,)) for name in workers}
    try:
        threads[blockers[0]].start()
        assert entered[blockers[0]].wait(6),(answers,failures)
        start = time.monotonic()
        threads[root_id].start()
        assert child_active.wait(9),(answers,states(),failures,server.errors)
        occupied=states()
        print('hold',mode,occupied,flush=True)
        assert occupied[root_id]=='waiting' and occupied[blockers[0]]=='running'
        assert sorted(occupied[t] for t in tasks)==(['running'] if serial else ['queued','running'])
        if mode=='cancel-child':
            target, = [j for j in get('agents.list') if j['parent']==root_id and j['state']=='queued']
            get('agents.cancel',id=target['id'])
            assert states()[target['task']]=='cancelled'
        child_go.set()
        if mode!='cancel-child':
            assert pinned.wait(7),(answers,states(),failures,server.errors)
            before_release = settled.wait(.35)
            during = states()
            print('pinned',mode,during,'returned',before_release,'result',answers.get(root_id),
                  'receipts',reads,writes,flush=True)
            assert all(during[b]=='running' for b in blockers)
            assert all(during[t]=='succeeded' for t in tasks)
            assert not before_release and during[root_id]=='waiting', (answers,during)
            if mode in ('resume','serial','cancel-holder'):
                if mode=='cancel-holder':
                    get('agents.cancel',id=blockers[1])
                release[blockers[1]].set()
            elif mode in ('interrupt','serial-interrupt'):
                job,=[j for j in get('agents.list') if j['id']==root_id]
                assert get('agents.interruptRun',project='owned',id=root_id,generation=job['generation'])['accepted']
            elif mode=='cancel-parent':
                get('agents.cancel',id=root_id)
            elif mode=='cancel-hook':
                cancel.set()
        assert settled.wait(6), (mode,states(),answers)
        elapsed=time.monotonic()-start
        current=states()
        saved,=[j for j in get('agents.list') if j['id']==root_id]
        print('lease',mode,round(elapsed,3),current,'status',saved['outcome'],'result',answers.get(root_id),
              'observed',observations,'snapshots',details,flush=True)
        assert not server.errors and not failures,(server.errors,failures)
        assert current[blockers[0]]=='running' and not helpers()
        assert all(status not in ('queued','running','waiting','cancel_requested') for task,status in current.items()
                   if task not in blockers),current
        assert len(snapshots)==len(details) and snapshots
        for summary, values in zip(snapshots,details):
            assert summary['running']<=1 and len(values)<=2
            counted=Counter('running' if v=='cancel_requested' else v for v in values)
            assert set(counted).issubset(summary)
            assert {k:counted[k] for k in summary}==summary,(values,summary)
        assert sorted(reads)==sorted(writes) and len(set(writes))==len(writes)
        assert [name for name,_ in grants]==['workflow']+['delegate_agent']*len(tasks)+['write_file']*len(writes)
        assert len({j for n,j in grants if n=='write_file'})==len(writes)
        assert details[-1].count('succeeded')==len(writes),details
        assert saved['outcome']==answers[root_id]['status'],(saved,answers)
        committed=[j for j in get('agents.list') if j['parent']==root_id and j['task'] in writes]
        assert len(committed)==len(writes)
        for row in committed:
            receipt,=get('tools.list',chat=row['chat'],query='write_file')['items']
            saved_write=get('tools.detail',chat=row['chat'],id=receipt['id'])
            assert saved_write['stage']=='committed' and saved_write['grantID']>0 and not saved_write['unknownEffect']
            assert json.loads(saved_write['result'])['sha256']==digest('after '+row['task'])
        assert not list((state/'Compatibility'/'dsh').glob('workflow.*'))
        if mode in ('resume','serial','cancel-child','cancel-holder'):
            assert current[root_id]=='succeeded' and answers[root_id]['status']=='completed'
            receipt,=map(json.loads,observations)
            assert receipt['agentsStarted']==len(tasks) and receipt['value']==[t if t in writes else None for t in tasks]
            if mode=='cancel-child':
                failure,=receipt['childFailures']
                assert failure['child']==target['id'] and failure['status']=='cancelled'
                assert len(writes)==1 and target['task'] not in reads
                assert (work/(target['task']+'.txt')).read_text()=='before '+target['task']
        else:
            assert not observations and answers[root_id]['status'] in ('cancelled','unknown','timeout')
            assert current[blockers[1]]=='running' and len(writes)==len(tasks)
            if mode=='timeout':
                assert 3.9<=elapsed<7,elapsed
    finally:
        if not settled.is_set():
            cancel.set()
        child_go.set()
        for flag in release.values():
            flag.set()
        for thread in threads.values():
            if thread.ident is not None:
                thread.join(26)
                assert not thread.is_alive(),thread.name
        for worker in workers.values():
            sdk.lib.dc_close(worker)
    assert answers[blockers[0]]['status']=='completed'
    if len(blockers)==2:
        assert answers[blockers[1]]['status']==('cancelled' if mode=='cancel-holder' else 'completed')
    assert not server.errors and not failures,(server.errors,failures)
    print('PASS',mode,'approved writes',len(writes),'capacity 2',flush=True)


with tempfile.TemporaryDirectory(prefix='native-workflow-',dir=os.environ['TMPDIR']) as root, \
        http.server.ThreadingHTTPServer(('127.0.0.1',0),Model) as server:
    state,work = Path(root)/'data',Path(root)/'project'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    server.errors=[]
    thread = threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        model = dict(id='local',name='local',model='fixture',protocolName='chat',
                     endpoint='http://127.0.0.1:%d/v1'%server.server_port,authentication='none',maxOutput=512)
        revision = sdk.get(db,'config.save',revision=0,providers=[],models=[model])['revision']
        sdk.get(db,'projects.create',id='owned',name='Owned',path=str(work),instructions='',model='local',
                policy='ask',context=[])
        sdk.get(db,'extensions.assets',path=str(assets))
        assert sdk.get(db,'compat.enable',node=str(node))['state']=='ready'
        for args in [('separate',3,3),('conflict',2,2),('partial',2,2),('deny',2,2),
                     ('pipeline',2,2),('readonly',2,2),('waves',2,4),('single',1,2),('invalid',2,2),
                     ('repair',2,2),('serial-conflict',1,1),('serial-repair',1,1),
                     ('typed-conflict',2,2),('typed-repair',2,2)]:
            exercise(*args)
        for mode in ('resume','serial','cancel-holder','cancel-child','cancel-parent',
                     'cancel-hook','interrupt','serial-interrupt','timeout'):
            exercise_lease(mode)
    finally:
        sdk.lib.dc_close(db)
        server.shutdown()
        thread.join()
