"""用隔离夹具改变已显示的成员，核验过期选择和分批领取。"""
from roundtrip import session,connect,Store,isolate
from contextlib import closing
from pathlib import Path
import tempfile

for removed,other in [('sender','receiver'),('receiver','sender')]:
    with session(9) as (s,db,ui):
        for agent in [removed,other]:
            ui('join',id=agent)
        ui('choices',ids='receiver,sender')
        with closing(connect(s.root/'conversations.sqlite')) as sql,sql:
            assert sql.execute("UPDATE agent_mailbox_members SET enabled=0 WHERE agent=? AND project='project' AND enabled=1",(removed,)).rowcount==1
        ui('send',text='must not restore member',target='next-step',reject='1')
        assert not s.call('team-messages','project')['messages']
        assert [item['id'] for item in s.call('team-members','project')['members']]==[other]
        ui('choices',ids=other)
        print('PASS stale',removed,'declined after selection, no join, no delivery')

with tempfile.TemporaryDirectory() as d:
    base=Path(d)
    isolate(base)
    s=Store(base,9)
    with s.writer() as db:
        s.request(db,'agents.create',project='project',id='parent',model='m',task='root',revision=1)
        for i in range(25):
            s.request(db,'agents.create',project='project',id='job'+str(i),model='m',task='child',revision=1,parent='parent')
        with closing(connect(s.root/'conversations.sqlite')) as sql,sql:
            for i in range(25):
                sql.execute("INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) VALUES(?,'parent',?,'agent-parent','project',?)",('job'+str(i),'agent-job'+str(i),'item'+str(i)))
    with s.writer() as db:
        for claim,count,total in [(False,8,16),(True,16,24),(True,1,25),(True,0,25)]:
            result=s.request(db,'agents.flushReports',includeOpening=claim)
            assert result['delivered']==count,result
            msgs=s.call('team-messages','project')['messages']
            assert len(msgs)==len({m['sender'] for m in msgs})==total
            print('PASS includeOpening',claim,'receipt',count,'distinct messages',total)
    assert s.tty('team-flush')['delivered']==0
    print('PASS reopen reported zero after 25 unique deliveries')
