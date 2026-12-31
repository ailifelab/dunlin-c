"""同一私有身份，原包 CLI 与生产 Swift 片段经正式 C 服务双向写读。"""
import ctypes as C
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path('tests').resolve()))
from cli_desktop_schedules import setup, sdk, store, run, change, detail, create, confirm, model, wire, compare_receipts
from desktop_goal_round import RoundPeer, ModelServer

driver = sys.argv[3]


def swift(chat, mode, op, error=None, **fields):
    raw = subprocess.check_output([driver,root,chat,mode,op],input=wire(fields),timeout=20)
    reply = json.loads(raw)
    if mode != 'list':
        print('Swift',chat,op,reply)
    if 'port' in fields:
        assert reply['status']=='completed'
        return reply
    if error:
        assert not reply['ok'] and reply['error']==error,reply
        return
    assert reply['ok'],reply
    return reply['data']


def goals():
    def goal(op, **fields):
        return swift('g','goal',op,**fields)
    def view():
        return run(root,'goal-detail','g')['goal']
    goal('create',objective='  目标 A  ',limit='0',error='no_submission')
    assert view() is None
    a=goal('create',objective='  目标 A  ',limit='6')
    assert view()['objective']=='目标 A' and a['maxGoalRounds']==6
    b=run(root,'--revision',1,'goal-pause','g',a['id'])['goal']
    assert b['phase']=='paused'
    goal('edit',objective='stale',limit='4',row=a,error='goal_stale_revision')
    c=goal('edit',objective='目标 B',limit='4',row=view())
    assert c['revision']==3 and view()['objective']=='目标 B'
    d=goal('resume',row=c)
    e=goal('pause',row=d)
    assert view()['phase']=='paused' and e['revision']==5
    run(root,'--revision',5,'goal-resume','g',a['id'])
    goal('block',row=view(),reason=' ',error='no_submission')
    blocked=goal('block',row=view(),reason='  等待输入  ')
    assert blocked['blockedReason']['message']=='等待输入' and view()['phase']=='blocked'
    done=goal('complete',row=blocked)
    assert view()['phase']=='complete'
    goal('clear',row=done)
    assert view() is None
    run(root,'--stdin','goal-create','g',2,body='第二个目标'.encode())
    goal('clear',row=a,error='goal_stale_revision')
    assert view()['id']!=a['id']
    print('PASS C07/C08 Swift create, CLI pause, stale edit, Swift shrink/resume/pause, CLI resume, Swift block/complete/clear, ABA')
    with ModelServer(('127.0.0.1',0),RoundPeer) as peer:
        peer.proposal,peer.fail,peer.calls=None,False,0
        thread=threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        try:
            goal('resume',row=view(),port=peer.server_port)
            state=view()
            assert state['roundsStarted']==1 and peer.calls==1
            run(root,'--revision',state['revision'],'goal-limit','g',state['id'],1)
            assert view()['maxGoalRounds']==1 and view()['roundsStarted']==1
            history=run(root,'goal-history','g')['rounds']
            assert len(history)==1 and history[0]['round']==1
            print('PASS C07/C08 worker round then CLI shrink to used count',history,view())
        finally:
            peer.shutdown()
            thread.join()


def schedules():
    def write(kind, **fields):
        return swift('sc','schedule',kind,title='日程',**fields)
    def read(section):
        return swift('sc','list',section)['items']
    write('at',date='2035-03-11',time='02:30',zone='America/New_York',error='schedule_invalid_timing')
    assert not read('已启用')
    dst=write('at',zone='America/New_York')
    assert detail(root,'sc',dst)['targetMs']==dst['targetMs']==int(__import__('datetime').datetime(2035,11,4,5,30,tzinfo=__import__('datetime').timezone.utc).timestamp()*1000)+125
    weekly=write('weekly',row=dst,time='03:15:06')
    assert detail(root,'sc',weekly)['timing']['weekdayMask']==65
    cron=write('cron',row=weekly)
    assert detail(root,'sc',cron)['timing']['expression']=='0 9 * * 1-5'
    write('pause',row=weekly,error='schedule_stale')
    run(root,*change('pause','sc',cron))
    paused,=read('已暂停')
    assert not read('已启用')
    active=write('enable',row=paused)
    assert detail(root,'sc',active)['state']=='active'
    write('delete',row=dict(active,targetMs=active['targetMs']+1),error='schedule_stale')
    write('delete',row=active)
    assert detail(root,'sc',active)['state']=='cancelled'
    late=create(root,'sc','after',1,prompt='Owned original chat',title='late')
    row,=read('已启用')
    paused=write('pause',row=row)
    time.sleep(max(0,late['targetMs']/1000-time.time()+.05))
    assert run(root,'schedule-paused','sc')['schedules'][0]['id']==row['id'] and not read('已到期')
    active=write('enable',row=paused)
    assert active['targetMs']==late['targetMs'] and read('已到期')==[active]
    assert confirm(root,'cancel','sc',active,'yes',0)['state']=='cancelled'
    assert not read('已到期') and not read('投递历史')
    print('PASS C10 DST, weekly 65, cron, CLI pause, Swift enable, stale target, overdue, cancellation')


def catalog(chat,section,command):
    history=section=='投递历史'
    rows=[]
    cursor=None
    while True:
        page=swift(chat,'list',section,**({'next':cursor} if cursor else {}))
        args=[] if not cursor else ([cursor['id'],cursor['revision'],cursor['occurrenceMs']] if history else [cursor['targetMs'],cursor['id']])
        cli=run(root,command,chat,*args)
        expected=cli['receipts' if history else 'schedules']
        assert page.get('next')==cli.get('next')
        if history:
            assert page['items']==expected
        else:
            assert [{k:r[k] for k in ('id','revision','targetMs','state')} for r in page['items']]==[{k:r[k] for k in ('id','revision','targetMs','state')} for r in expected]
        rows.extend(page['items'])
        print('C09',chat,section,len(expected),'next',page.get('next'))
        cursor=page.get('next')
        if not cursor:
            return rows
        assert len(expected)==64 and len(rows)<=65


def delivery():
    with model() as (peer,endpoint):
        work=setup(root,['batch','held','denied','recur','gone'],endpoint)
        target=int(time.time()*1000)+3500
        cfg=wire(dict(base_url=endpoint,model='owned-schedule-model',protocol='chat',stream=False,
                      desktop_profile_id='owner-profile',desktop_auth='none',desktop_tools='ask'))
        fn=sdk.lib.dc_schedule_tick_with_knowledge
        P,S=C.c_void_p,C.c_char_p
        fn.argtypes,fn.restype=[P,S,S,C.c_int64,P,S,P],P
        def tick(chat,when):
            with store(root) as db:
                result=sdk.take(fn(db,chat.encode(),cfg,when,None,b'',None))
                print('C11',chat,when,result.get('status'),result.get('error'))
                return result
        with store(root) as db:
            bind=sdk.lib.dc_bind_identity
            bind.argtypes=[P,S]
            assert bind(db,b'local')
            for chat in ['batch','held']:
                for _ in range(65):
                    row=sdk.get(db,'schedule.create',chat=chat,title='batch',prompt='Owned original chat',timing=dict(kind='at',utcMs=target))
                    if chat=='held':
                        sdk.get(db,'schedule.pause',chat=chat,id=row['id'],targetMs=target,revision=1)
        active=catalog('batch','已启用','schedules')
        assert len(set(r['id'] for r in active))==65
        assert len(catalog('held','已暂停','schedule-paused'))==65
        time.sleep(max(0,target/1000-time.time()+.05))
        assert catalog('batch','已到期','schedule-due')==active
        assert not catalog('held','已到期','schedule-due')
        assert not peer.calls and not catalog('batch','投递历史','schedule-history')
        assert tick('held',target)['error']=='schedule_not_due'
        for _ in range(2):
            assert tick('batch',target)['status']=='completed'
        assert tick('batch',target)['error']=='schedule_not_due'
        hist=catalog('batch','投递历史','schedule-history')
        assert len({r['run'] for r in hist})==2 and [r['id'] for r in hist]==[r['id'] for r in reversed(active)]
        compare_receipts(root,'batch',hist)
        print('PASS C09 65 tied active/paused/due/history across both implementations, SQL receipts, no read effect')
        repeat=create(root,'recur','every',60,title='interval',prompt='Owned original chat')
        decision=repeat['targetMs']+125000
        assert tick('recur',decision)['status']=='completed'
        assert tick('recur',decision)['error']=='schedule_not_due'
        updated=detail(root,'recur',repeat)
        assert updated['targetMs']==repeat['targetMs']+180000
        swift('recur','schedule','pause',row=dict(updated,targetMs=repeat['targetMs']),error='schedule_stale')
        swift('recur','schedule','delete',row=updated)
        assert tick('recur',decision+180000)['error']=='schedule_not_due'
        receipt,=catalog('recur','投递历史','schedule-history')
        assert receipt['revision']==1 and receipt['occurrenceMs']==repeat['targetMs']+120000
        denied=create(root,'denied','after',1,title='denied',prompt='Owned original chat')
        assert tick('denied',denied['targetMs'])['status']=='denied'
        refused,=catalog('denied','投递历史','schedule-history')
        assert refused['state']=='failed' and not (work/'scheduled-write.txt').exists()
        assert peer.calls==[('original','user')]*3+[('denied','user')]
        print('PASS C11 direct tick_with_knowledge restart, cancellation, denied write, old receipt',receipt,refused)


with tempfile.TemporaryDirectory() as temp:
    root=Path(temp)/'own'
    setup(root,['g','sc'])
    goals()
    schedules()
    root=Path(temp)/'delivery'
    delivery()
