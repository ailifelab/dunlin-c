"""同一隔离身份中，包内 Command 与 Swift 生产业务方法交叉操作并读回。"""
from pathlib import Path
import sys,os,ctypes as C,json,tempfile,threading
from contextlib import contextmanager,ExitStack,closing
tests=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(tests))
from cli_desktop_collab import Store,peer,isolate,sdk,encode,take,users
from cli_desktop_collab_live import owner,held
from desktop_fixture_sqlite import connect

swift=C.CDLL(os.environ.get('Q23_TEAM_SWIFT',str(Path.cwd()/'reports/q23/team/.work/team.dylib')))
S,P=C.c_char_p,C.c_void_p
swift.q23team.argtypes=[P,S,C.c_longlong,S]
swift.q23team.restype=C.c_int
sdk.dc_bind_identity.argtypes=[P,S]
def call(db,root,epoch,op,**args):
    print('Swift',op,{k:v for k,v in args.items() if k!='ids'},flush=True)
    assert swift.q23team(db,os.fsencode(root),epoch,encode(dict(op=op,**args)))==1,op

@contextmanager
def session(port):
    with tempfile.TemporaryDirectory() as path:
        base=Path(path)
        isolate(base)
        s=Store(base,port)
        with owner(s) as db:
            assert sdk.dc_bind_identity(db,b'local')
            def ui(op,**args):call(db,s.root,1,op,**args)
            yield s,db,ui
            ui("drain")

def pages(port):
    with session(port) as (s,db,ui):
        ids=['page%03d'%i for i in range(102)]
        for job in ids:
            s.request(db,'agents.create',project='project',id=job,model='m',revision=1,task='same-title')
        s.request(db,'agents.create',project='other',id='different',model='m',revision=1,task='same-title')
        ui('list',count='103')
        ui('tree',ids=','.join(ids[::-1]))
        ui('tree',project='other',ids='different')
        assert [r['id'] for r in s.call('agent-tree','other')['jobs']]==['different']
        assert s.call('agent-next','project')['jobs'][0]['id']==ids[0]
        first=s.call('team-progress','project')
        assert first.get('nextBefore')
        ui('progress',ids=','.join(r['chat'] for r in first['items']))
        s.request(db,'agents.create',project='project',id='fresh',model='m',revision=1,task='new',chat='agent-page000')
        through=first['snapshotThrough']
        rows=list(first['items'])
        page=first
        while 'nextBefore' in page:
            page=s.call('team-progress','project',str(page['nextBefore']),str(through))
            assert page['snapshotThrough']==through
            rows.extend(page['items'])
            assert len(rows)<=len(ids)
            ui('progress',more='1',ids=','.join(r['chat'] for r in rows))
        assert [r['job'] for r in rows]==ids[::-1]
        ui('cancel',id='fresh')
        print('PASS D01 D02 project isolation with identical tasks, 103 jobs, 30-row tree and progress snapshot across insert')
        for i in range(103):
            s.request(db,'agents.send',project='project',sender='sender',receiver='receiver',target='next-step',id='page'+str(i),text='mail'+str(i))
        ui('mail',count='100',text='mail102')
        page=s.call('team-messages','project')
        top=page['messages']
        s.call('--stdin','team-send','project','sender','receiver','newer','next-turn',body='newer')
        bottom=s.call('team-messages','project',str(page['nextBefore']))['messages']
        assert len(bottom)==3 and len({m['id'] for m in top+bottom})==103
        ui('older',ids=','.join(str(m['id']) for m in top+bottom))
        ui('mail',project='other',count='0')
        assert not s.call('team-messages','other')['messages']
        print('PASS D02 stable 100+3 mail while CLI appends, foreign project empty')

def scope(server):
    with session(server.server_port) as (s,db,ui):
        ui('join',id='foreign',reject='1')
        ui('choices',ids='')
        sdk.dc_agent_mail_request.argtypes=[P,S]
        sdk.dc_agent_mail_request.restype=P
        payload=dict(op='agents.sendParticipant',project='project',sender='sender',receiver='receiver',text='forbidden',target='next-step',id='control')
        assert not take(sdk.dc_agent_mail_request(db,encode(payload)))['ok']
        s.call('--stdin','team-send','project','sender','receiver','msg','next-step',body='forbidden',code=69)
        try:
            ui('send',text='forbidden',target='next-step',reject='1')
        finally:
            print('persisted after Swift',s.call('team-members','project'),s.call('team-messages','project'))
            print('strict service after Swift',take(sdk.dc_agent_mail_request(db,encode(payload))))
        assert not s.call('team-messages','project')['messages']

def mail(server):
    with session(server.server_port) as (s,db,ui):
        assert not s.call('team-messages','project')['messages']
        ui('join',id='sender')
        ui('join',id='receiver')
        ui('members',ids='receiver,sender')
        assert sorted(m['id'] for m in s.call('team-members','project')['members'])==['receiver','sender']
        assert sdk.dc_add_chat(db,b'observer',b'observer',os.fsencode(s.work))
        ui('choices',ids='receiver,sender')
        ui('send',sender='foreign',text='not-joined',target='next-step',reject='1')
        assert not s.call('team-messages','project')['messages']
        ui('send',text='one',target='next-step')
        ui('mail',count='1',text='one',state='pending')
        first=s.call('team-messages','project')['messages'][0]
        ui('edit',text='two')
        ui('edit',text='stale',old='1',reject='1')
        key=str(first['id'])
        assert s.call('team-message','project',key)['message']['text']=='two'
        ui('edit')
        assert s.call('team-message','project',key)['message']['state']=='discarded'
        s.call('--stdin','team-send','project','sender','receiver','retry','next-turn',body='turn-note')
        ui('mail',count='2',text='turn-note',state='pending')
        s.request(db,'chats.update',id='observer',field='model',value='m')
        obs=take(sdk.dc_run_with_secret(db,b'observer',encode(s.settings),b'only-observer',None,b''))
        assert obs['status']=='completed' and 'turn-note' not in str(server.calls[-1])
        assert s.call('team-messages','project')['messages'][0]['state']=='pending'
        print('PASS D02 observer absent from choices and saw no receiver mail on a real turn')
        ui('create',task='read-turn',chat='receiver')
        job=s.call('agent-next','project')['jobs'][0]
        assert job['chat']=='receiver'
        count=len(server.calls)
        ui('run',id=job['id'])
        assert len(server.calls)==count+1 and 'turn-note' in users(server.calls[-1])[-1] and 'two' not in users(server.calls[-1])[-1]
        ui('mail',count='2',state='consumed')
        ui('edit',text='too late',reject='1')
        assert s.call('team-messages','project')['messages'][0]['state']=='consumed'
        ui('run',id=job['id'],reject='1')
        assert len(server.calls)==count+1
        print('PASS D02 D03 D04 D05 sender receiver, foreign project refusal, digest conflict, withdrawal, consumption and no re-execution')

def work(server):
    with session(server.server_port) as (s,db,ui):
        ui('create',task='old',revision='2',reject='1')
        ui('create',task='bad',parent='missing',reject='1')
        assert not s.call('agent-list')['jobs']
        ui('create',task='plan-items')
        first=s.call('agent-next','project')['jobs'][0]['id']
        ui('continue',id=first,task='not-ready',reject='1')
        ui('create',task='branch',parent=first)
        child=s.call('agent-tree','project',first)['jobs'][0]['id']
        ui('tree',parent=first,ids=child)
        ui('cancel',id=child)
        assert s.call('agent-show',child)['job']['state']=='cancelled'
        ui('run',id=first)
        src=s.call('agent-show',first)['job']
        print('worker',src['state'],src['outcome'])
        assert src['state']=='succeeded'
        ui('history',id=src['chat'],kinds='update')
        assert s.call('agent-history',src['chat'])['items'][0]['snapshot']['counts']['pending']==1
        ui('continue',id=first,task='next-turn')
        follow=s.call('agent-next','project')['jobs'][0]
        assert follow['chat']==src['chat']
        ui('run',id=follow['id'])
        ui('history',id=src['chat'],kinds='turnStart,update')
        ui('create',task='fork',fork=src['chat'],parent=first)
        fork=s.call('agent-next','project')['jobs'][0]
        assert fork['parent']==first and fork['forkSource']==src['chat']
        ui('create',task='fifo')
        count=len(server.calls)
        ui('queue')
        assert [users(r)[-1] for r in server.calls[count:]]==['fork','fifo']
        assert 'next-turn' in users(server.calls[count])
        ui('dispatch')
        assert len(server.calls)==count+2 and not s.call('agent-pending')['jobs']
        print('PASS D01 D03 D04 revision, foreign parent, child, Todo update/reset, continuation, closed fork, FIFO and no replay')
        ui('create',task='pause-at-model')
        active=s.call('agent-next','project')['jobs'][0]['id']
        server.entered.clear();server.release.clear()
        try:
            ui('run',id=active,hold='1')
            assert server.entered.wait(3)
            generation=s.call('agent-show',active)['job']['generation']
            s.tty('agent-interrupt',active,str(generation+1),'project',code=69)
            ui('interrupt',id=active)
        finally:server.release.set()
        assert s.call('agent-show',active)['job']['state']=='cancelled'
        print('PASS D04 stale CLI generation refused, Swift interrupted only live generation')
        ui('create',task='deny-write')
        job=s.call('agent-next','project')['jobs'][0]['id']
        ui('run',id=job)
        assert s.call('agent-show',job)['job']['outcome']=='denied' and not (s.work/'blocked.txt').exists()
        print('PASS D06 explicit Swift worker refused write, no file')
def outsider(server):
    with session(server.server_port) as (s,db,ui):
        ui('join',id='receiver')
        ui('send',sender='sender',text='not-joined',target='next-step',reject='1')
        assert not s.call('team-messages','project')['messages']

def livefork(server):
    with session(server.server_port) as (s,db,ui):
        d=s.base/'ordinary'
        d.mkdir()
        assert sdk.dc_add_chat(db,b'source',b'Source',os.fsencode(d))
        s.request(db,'chats.update',id='source',field='model',value='m')
        def turn(msg):return sdk.dc_run_with_secret(db,b'source',encode(s.settings),msg,None,b'')
        assert take(turn(b'committed-before-fork'))['status']=='completed'
        ui('create',project='',fork='source',task='idle',live='1',reject='1')
        with held(server,lambda:turn(b'pause-at-model')) as results:
            ui('create',project='',fork='source',task='swift-live',live='1')
            row=s.call('agent-list')['jobs'][0]
            assert row['ordinary'] and row['forkSource']=='source' and row['state']=='queued'
        assert results[0]['status']=='completed'
        copied=take(sdk.dc_messages(db,row['chat'].encode()))
        assert [x['content'] for x in copied]==['committed-before-fork','PRIVATE_REPLY']
        assert len(server.calls)==2
        print('PASS D03 Swift idle refusal, active ordinary fork copies committed prefix only, no redispatch')

def dispatch(server):
    with session(server.server_port) as (s,db,ui):
        for job in ['up','down']:
            s.request(db,'agents.create',id=job,project='project',model='m',revision=1,task=job,parent='' if job=='up' else 'up')
        with closing(connect(s.root/'conversations.sqlite')) as db2,db2:
            db2.execute("INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) VALUES('down','up','agent-down','agent-up','project','settled')")
        assert s.call('agent-show','down')['job']['reportPending']
        ui('dispatch')
        ui('dispatch')
        messages=s.call('team-messages','project')['messages']
        print('reports',messages)
        assert len(messages)==1 and messages[0]['receiver']=='agent-up' and messages[0]['sender']=='agent-down'
        assert not s.call('agent-show','down')['job']['reportPending']
        assert messages[0]['state']=='consumed' and len(server.calls)==1
        assert 'settled' in users(server.calls[0])[-1]
        print('PASS D04 two dispatchPending calls, one settlement mail and one automatic wake only')

def helpers(server):
    # 复用原套件的合成数据和真实终端控制通道，接收端换为本轮 Swift 宿主。
    path=tests/'cli_desktop_helpers.py'
    prefix=path.read_text().split('    def cancel(job):')[0]
    assert 'def control(' in prefix and 'assert take(msg) ==' in prefix
    prefix=prefix.replace('assert take(msg) ==','envelope=take(msg)\n                                incoming.append(envelope)\n                                assert envelope ==')
    actions="""
    def send(job,action,**flags):
        msg=dict(identity="local",epoch=epoch,revision=1,action=action,id=job)
        for k in ("identity","revision","epoch"):
            if k in flags:msg[k]=flags.pop(k)
        if incoming:
            wire=incoming.pop(0)
            assert wire==msg and not flags.get("reject")
            msg=wire
        else:assert flags.get("reject") or flags.get("deny")
        call(owner,root,epoch,"helper",json=json.dumps(msg),**flags)
    for kw in [dict(epoch=epoch+1),dict(identity="other"),dict(revision=2)]:
        send(first,"run",reject="1",**kw)
        send(first,"cancel",reject="1",**kw)
    send(first,"run",deny="1")
    with sql:
        sql.execute("UPDATE model_helper_jobs SET state='running'")
    other=enqueue(9)
    send(other,"run",reject="1")
    assert not read("helper-list")["helpers"] and show(other)=="queued" and not server.events
    assert control(other,"cancel",lambda j:send(j,"cancel"))["helper"]["state"]=="cancelled"
    with sql:
        sql.execute("UPDATE model_helper_jobs SET state='queued' WHERE state='running'")
    print('PASS D07 synthetic saturated slots, Swift run blocked and targeted cancellation remains available')
    assert show(first)=="queued" and not server.events
    control(first,"run",code=1,decline=True)
    control(first,"run",code=1,revision=2,prompt=False)
    assert control(second,"cancel",lambda j:send(j,"cancel"))["helper"]["state"]=="cancelled"
    assert control(first,"run",lambda j:send(j,"run"))["helper"]["state"]=="reported"
    assert len(server.events)==1
    control(first,"run",code=1,prompt=False)
    send(first,"run",reject="1")
    third=enqueue(3)
    server.waiting.clear()
    server.release.clear()
    try:
        assert control(third,"run",lambda j:send(j,"run",hold="1"))["helper"]["state"]=="running"
        assert server.waiting.wait(2)
        assert control(third,"cancel",lambda j:send(j,"cancel",hold="1"))["helper"]["state"] in ("cancel_requested","cancelled")
    finally:server.release.set()
    call(owner,root,epoch,"drain")
    assert show(third)=="cancelled" and len(server.events)==2
    assert sql.execute("SELECT length(text) FROM model_helper_jobs WHERE id=?",(third,)).fetchone()==(0,)
    for url,header,body in server.events:
        assert url=="/v1/chat/completions" and header=="Bearer private-synthetic"
        assert not body.get("tools") and not body.get("tool_choice") and len(body["messages"])==2
        assert "private-history" not in str(body) and "private-task" in body["messages"][1]["content"]
    print("PASS D07 real CLI PTY -> owner queue -> Swift handleHelperControl, wrong identity/epoch/revision refused, queued cancel, settled run, in-flight cancel, two requests, no tools or replay")
"""
    env={"call":call,"incoming":[]}
    exec(compile(prefix+actions,str(path),'exec'),env)
    with tempfile.TemporaryDirectory() as d,ExitStack() as stack:env['main'](Path(d),stack)

def flush(server,total=9):
    with tempfile.TemporaryDirectory() as d:
        base=Path(d)
        isolate(base)
        s=Store(base,server.server_port)
        with s.writer() as db:
            s.request(db,'agents.create',project='project',id='up',model='m',task='primary',revision=1)
            for n in range(total):
                s.request(db,'agents.create',project='project',id='down'+str(n),model='m',task='child',revision=1,parent='up')
            with closing(connect(s.root/'conversations.sqlite')) as db,db:
                for n in range(total):
                    job='down'+str(n)
                    db.execute("INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) VALUES(?,'up',?,'agent-up','project',?)",(job,'agent-'+job,'settled-'+job))
        assert s.call('team-messages','project')['messages']==[]
        s.tty('team-flush',answer=b'n\n',code=1)
        assert s.call('team-messages','project')['messages']==[]
        result=s.tty('team-flush')
        rows=s.call('team-messages','project')['messages']
        print('flush returned',result,'actual rows',len(rows))
        assert len(rows)==total and len({r['sender'] for r in rows})==total and all(r['receiver']=='agent-up' for r in rows)
        assert s.tty('team-flush')['delivered']==0
        assert s.call('team-messages','project')['messages']==rows and not server.calls
        assert result['delivered']==total, result
        print('PASS D04 settlement reports, decline unchanged, one flush, no duplicate')

def timing(server):
    from cli_desktop_collab import Model
    class Pause(Model):
        def do_POST(self):
            if not self.server.calls:
                self.server.entered.set()
                assert self.server.release.wait(12)
            super().do_POST()
    server.RequestHandlerClass=Pause
    with session(server.server_port) as (s,db,ui):
        ui("join",id="sender")
        ui("join",id="receiver")
        ui("create",task="plan-items",chat="receiver")
        job=s.call('agent-next','project')['jobs'][0]['id']
        try:
            ui("run",id=job,hold="1")
            assert server.entered.wait(3)
            s.call('--stdin','team-send','project','sender','receiver','step','next-step',body='step-marker')
            ui("send",text="turn-marker",target="next-turn")
        finally:server.release.set()
        ui("drain")
        mails=s.call('team-messages','project')['messages']
        print('after step',[(m['target'],m['state']) for m in mails])
        assert len(server.calls)==2 and 'step-marker' in str(server.calls[1]) and 'turn-marker' not in str(server.calls[1])
        assert [m['state'] for m in mails]==['pending','consumed']
        ui('continue',id=job,task='later')
        follow=s.call('agent-next','project')['jobs'][0]['id']
        ui('run',id=follow)
        assert 'turn-marker' in users(server.calls[-1])[-1] and len(server.calls)==3
        assert [m['state'] for m in s.call('team-messages','project')['messages']]==['consumed','consumed']
        print('PASS D05 next-step included in second HTTP request, next-turn only after continuation, two consumed')

def policy(server):
    for entry in ('agent-run','team-run','swift'):
        for saved in (False,True):
            with tempfile.TemporaryDirectory() as path:
                base=Path(path)
                isolate(base)
                s=Store(base,server.server_port)
                row=s.enqueue('agent-create','check','project','m',body='deny-write')['job']
                with s.writer() as db:
                    mode='agent' if entry!='swift' or saved else 'request'
                    s.request(db,'permissions.set',chat=row['chat'],mode=mode)
                print('mode',entry,mode,'saved',saved,flush=True)
                if entry=='swift':
                    with owner(s) as db:
                        assert sdk.dc_bind_identity(db,b'local')
                        call(db,s.root,1,'run',id='check')
                        call(db,s.root,1,'drain')
                else:
                    args=['--revision','1',entry]+(['check'] if entry=='agent-run' else ['project','1'])
                    if saved:args.insert(0,'--chat-permissions')
                    s.tty(*args,deny=None if saved else b'write_file',code=0 if saved else 1)
                job=s.call('agent-show','check')['job']
                grants=s.call('grants',row['chat'])['grants']
                print('effect',entry,job['state'],job['outcome'],[(x['status'],x['allowed']) for x in grants],flush=True)
                assert len(grants)==1 and grants[0]['allowed']==saved
                assert job['outcome']==('completed' if saved else 'denied')
                effect=s.work/'blocked.txt'
                assert (effect.read_bytes()==b'blocked' if saved else not effect.exists())
                assert s.call('permissions',row['chat'])['mode']==mode
                print('PASS D06',entry,'saved' if saved else 'review','actual bytes and persisted mode checked')

def single(server):flush(server,1)

def pending(server):
    with session(server.server_port) as (s,db,ui):
        for job in ['up','down']:
            s.request(db,'agents.create',id=job,project='project',model='m',revision=1,task=job,parent='' if job=='up' else 'up')
        with closing(connect(s.root/'conversations.sqlite')) as db2,db2:
            db2.execute("INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) VALUES('down','up','agent-down','agent-up','project','settled')")
        assert s.request(db,'agents.flushReports')['delivered']==1
        native=s.call('agent-native','project')['jobs']
        fifo=s.call('agent-pending','project')['jobs']
        print('native',[r['id'] for r in native],'manual',[r['id'] for r in fifo])
        assert len(native)==1 and native[0]['id'].startswith('mail-wake-')
        assert s.call('agent-next','project')['jobs'][0]['id']=='up'
        ui('dispatch')
        assert len(server.calls)==1 and 'settled' in users(server.calls[0])[-1]
        assert not s.call('agent-native','project')['jobs']
        assert s.call('agent-show','up')['job']['state']=='queued'
        ui('cancel',id='down')
        ui('cancel',id='up')
        assert s.call('agent-next','project')['jobs']==[]
        print('PASS D01 positive native wake, dispatch picked one, manual FIFO untouched, cancel to empty')

def lineage(server):
    with tempfile.TemporaryDirectory() as path:
        base=Path(path)
        isolate(base)
        s=Store(base,server.server_port)
        s.enqueue('agent-create','old','project','m',revision=2,code=69)
        a=s.enqueue('agent-create','A','project','m',body='source')['job']
        s.enqueue('agent-create','B','project','m',body='other-job')
        s.enqueue('agent-continue','notYet','A','project',code=1)
        s.enqueue('agent-fork','notMine',a['chat'],'m','project','B',code=1)
        assert {r['id'] for r in s.call('agent-list')['jobs']}=={'A','B'}
        assert not server.calls
        with owner(s) as db:
            assert sdk.dc_bind_identity(db,b'local')
            call(db,s.root,1,'create',task='unrelated',fork=a['chat'],parent='B',reject='1')
            call(db,s.root,1,'drain')
        assert len(s.call('agent-list')['jobs'])==2 and not server.calls
        print('PASS D03 stale CLI model revision, uncompleted source and unrelated existing parent refused by both fork paths')

if __name__=='__main__':
    tests_by_name={f.__name__:f for f in (pages,scope,mail,work,outsider,livefork,dispatch,helpers,flush,single,pending,timing,policy,lineage)}
    for test in os.getenv('CASES','pages mail work').split():
        with peer() as server:
            tests_by_name[test](server.server_port if test=='pages' else server)
