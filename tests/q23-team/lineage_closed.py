"""先用真实回环建立已结算来源，再用另一任务做错误父任务对照。"""
from roundtrip import Store,peer,isolate,sdk,owner,call,Path,tempfile,users

with peer() as server,tempfile.TemporaryDirectory() as folder:
    base=Path(folder)
    isolate(base)
    s=Store(base,server.server_port)
    for job in ('A','B'):
        s.enqueue('agent-create',job,'project','m',body='task-'+job)
        assert s.tty('--revision','1','agent-run',job)['jobs'][0]['state']=='succeeded'
    assert [users(body)[-1] for body in server.calls]==['task-A','task-B']
    s.enqueue('agent-fork','bad','agent-A','m','project','B',body='no',code=1)
    assert len(s.call('agent-list')['jobs'])==2
    with owner(s) as db:
        assert sdk.dc_bind_identity(db,b'local')
        call(db,s.root,1,'create',task='bad-parent',fork='agent-A',parent='B',reject='1')
        assert len(s.call('agent-list')['jobs'])==2
        call(db,s.root,1,'create',task='valid-parent',fork='agent-A',parent='A')
        call(db,s.root,1,'drain')
    rows=s.call('agent-list')['jobs']
    assert len(rows)==3 and rows[0]['parent']=='A' and rows[0]['forkSource']=='agent-A'
    assert len(server.calls)==2
    print('PASS D03 both sources succeeded, CLI and Swift refused parent B for A, true parent accepted, no model replay')
