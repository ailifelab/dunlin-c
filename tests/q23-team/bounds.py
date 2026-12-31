"""验证连接级恢复计数、原有双批次上限和发件人、收件人双向成员条件。"""
import tempfile
from contextlib import closing,contextmanager
from pathlib import Path
from roundtrip import Store,session,connect,isolate

@contextmanager
def seeded(total,missing=False,fail_open=False):
    with tempfile.TemporaryDirectory() as d:
        base=Path(d)
        isolate(base)
        s=Store(base,9)
        with s.writer() as db:
            s.request(db,'agents.create',project='project',id='parent',model='m',task='root',revision=1)
            for n in range(total):
                s.request(db,'agents.create',project='project',id='job'+str(n),model='m',task='child',revision=1,parent='parent')
            with closing(connect(s.root/'conversations.sqlite')) as sql,sql:
                for n in range(total):
                    job='job'+str(n)
                    parent='unavailable' if missing and n==0 else 'parent'
                    sql.execute("INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) "
                                "VALUES(?,?,?,'agent-parent','project',?)",(job,parent,'agent-'+job,'body-'+job))
                if fail_open:
                    stop_batch(sql,'job1')
        yield s

def stop_batch(sql,job):
    assert job in ('job1','job9')
    sql.execute("CREATE TRIGGER fail_batch BEFORE UPDATE ON agent_settlement_reports "
                "WHEN OLD.job='"+job+"' BEGIN SELECT RAISE(ABORT,'owned rollback'); END")

def rows(s):
    return s.call('team-messages','project')['messages']

with seeded(17) as s:
    assert not rows(s)
    for number,expected in [(16,16),(1,17),(0,17)]:
        receipt=s.tty('team-flush')
        current=rows(s)
        assert receipt['delivered']==number,receipt
        assert len(current)==len({r['sender'] for r in current})==expected
        assert all(r['state']=='pending' and r['receiver']=='agent-parent' for r in current)
        print('PASS team-flush',number,'new,',expected,'unique pending')
with seeded(9) as s:
    with s.writer() as db:
        assert len(rows(s))==8
        assert s.request(db,'agents.flushReports',includeOpening=True)['delivered']==9
        assert s.request(db,'agents.flushReports',includeOpening=True)['delivered']==0
    assert len(rows(s))==9 and s.tty('team-flush')['delivered']==0
    print('PASS recovery sends 8 before explicit operation, one-shot same connection, reopen zero')
with seeded(9) as s:
    with s.writer() as db:
        assert len(rows(s))==8
        assert s.request(db,'agents.flushReports')['delivered']==1
    assert len(rows(s))==9
    print('PASS original direct API keeps manual-only count')
with seeded(3,True) as s:
    assert s.tty('team-flush')['delivered']==2
    assert s.tty('team-flush')['delivered']==0
    assert len(rows(s))==2 and s.call('agent-show','job0')['job']['reportPending']
    print('PASS unavailable parent excluded, pending retained without duplicate delivery')

for joined in [[],['sender'],['receiver']]:
    with session(9) as (s,db,ui):
        for item in joined:ui('join',id=item)
        ui('choices',ids=','.join(joined))
        ui('send',text='must reject',target='next-turn',reject='1')
        assert not rows(s) and [r['id'] for r in s.call('team-members','project')['members']]==joined
        print('PASS Swift unjoined sender or receiver, exact preserved membership',joined)
with session(9) as (s,db,ui):
    ui('join',id='receiver')
    ui('send',sender='receiver',text='self',target='next-step',reject='1')
    assert not rows(s)
    ui('create',task='participant',chat='sender')
    ui('choices',ids='receiver,sender')
    ui('send',text='valid task participant',target='next-step')
    message,=rows(s)
    assert message['sender']=='sender' and message['receiver']=='receiver' and message['state']=='pending'
    print('PASS same chat refused, task participant still allowed, one pending receipt')

# 只在隔离测试库阻止第二条更新，验证整个批次以及唤醒任务都随事务回滚。
from roundtrip import sdk,encode,take,P
sdk.dc_open_agent_worker.argtypes=[P]
sdk.dc_open_agent_worker.restype=P
query=encode(dict(op="agents.flushReports",includeOpening=True))
def refused(db):
    reply=take(sdk.dc_workspace_request(db,query))
    assert reply==dict(ok=False,error="agent_report_storage_error"),reply
def counters(sql):
    return (sql.execute("SELECT COUNT(*),SUM(attempts) FROM agent_settlement_reports WHERE sequence IS NOT NULL").fetchone(),
            sql.execute("SELECT COUNT(*) FROM agent_mail_wakes").fetchone()[0],
            sql.execute("SELECT COUNT(*) FROM agent_mailbox_messages").fetchone()[0])

with seeded(10) as s,s.writer() as db,closing(connect(s.root/'conversations.sqlite')) as sql:
    assert counters(sql)==((8,8),8,8)
    worker=sdk.dc_open_agent_worker(db)
    assert worker
    try:refused(worker)
    finally:sdk.dc_close(worker)
    assert counters(sql)==((8,8),8,8)
    print('PASS uninitialized worker refused before dispatch, owner receipt unaffected')
    with sql:stop_batch(sql,'job9')
    refused(db)
    assert counters(sql)==((8,8),8,8)
    assert sql.execute('SELECT attempts FROM agent_settlement_reports WHERE sequence IS NULL').fetchall()==[(0,),(0,)]
    with sql:sql.execute("DROP TRIGGER fail_batch")
    assert s.request(db,'agents.flushReports',includeOpening=True)['delivered']==10
    assert counters(sql)==((10,10),10,10)
    assert s.request(db,'agents.flushReports',includeOpening=True)['delivered']==0
    assert counters(sql)==((10,10),10,10)
    print('PASS manual batch aborted at second update, 8+0 persisted, retry reported 8+2 once, then zero')

with seeded(3,fail_open=True) as s:
    with s.writer() as db,closing(connect(s.root/'conversations.sqlite')) as sql:
        assert counters(sql)==((0,None),0,0)
        with sql:sql.execute("DROP TRIGGER fail_batch")
        refused(db)
        assert counters(sql)==((0,None),0,0)
    assert s.tty('team-flush')['delivered']==3 and len(rows(s))==3
    assert s.tty('team-flush')['delivered']==0 and len(rows(s))==3
    print('PASS recovery failure rolled back all, no false zero on same connection, reopen delivered exactly three')
