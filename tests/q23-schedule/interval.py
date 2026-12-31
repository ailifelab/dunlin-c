"""以实际系统时钟等待首次周期，关闭后核对同版本的下一时点及原回执。"""
from pathlib import Path
import sys
import tempfile
import time
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_schedules import setup,create,run,change,detail,confirm,model,store,sdk,running_owner,compare_receipts

with tempfile.TemporaryDirectory() as t,model() as (peer,url):
    root=Path(t)/'own'
    setup(root,['repeated'],url)
    row=create(root,'repeated','every',60,title='clock',prompt='Owned original chat')
    print('created',row)
    with running_owner(Path(t),root) as owner:
        deadline=time.monotonic()+80
        assert not run(root,'schedule-history','repeated')['receipts']
        time.sleep(max(0,row['targetMs']/1000-time.time()-.5))
        while True:
            assert time.monotonic()<deadline and owner.poll() is None
            receipts=run(root,'schedule-history','repeated')['receipts']
            if receipts and receipts[0]['state']=='completed':
                break
            time.sleep(.2)
        receipt,=receipts
        assert receipt['occurrenceMs']==row['targetMs'] and receipt['decisionMs']>=row['targetMs']
        assert receipt['revision']==1 and peer.calls==[('original','user')]
    assert owner.returncode==0
    current=detail(root,'repeated',row)
    assert current['targetMs']==row['targetMs']+60000 and current['revision']==1
    run(root,*change('pause','repeated',row),code=69)
    with running_owner(Path(t),root) as owner:
        time.sleep(1.5)
        assert peer.calls==[('original','user')] and run(root,'schedule-history','repeated')['receipts']==receipts
    assert owner.returncode==0
    confirm(root,'cancel','repeated',current,'y',0)
    compare_receipts(root,'repeated',receipts)
    with store(root) as db:
        messages=sdk.take(sdk.lib.dc_messages(db,b'repeated'))
        assert len(messages)==2 and messages[-1]['content']=='OWNED_SCHEDULE_RESULT'
        assert messages[0]['source']['occurrences']==[dict(id=row['id'],revision=1,scheduledAtMs=row['targetMs'])]
    print('PASS C11 Xcode owner real 60s interval, revision unchanged, stale target rejected, restart no replay and cancelled',current,receipt)
