"""只确认本测试的本地目标元数据。目标启动前必须拒绝，绝不回应任何工具审批。"""
import os
from pathlib import Path
import sys
import tempfile
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_plans import Suite,YES,rev,data,encode
from cli_desktop_schedules import model, sdk

with tempfile.TemporaryDirectory() as temp,model() as (peer,endpoint):
    s=Suite(Path(temp))
    with s.owner() as db:
        profile=dict(id='model',name='Fixture',model='owned-schedule-model',endpoint=endpoint,
                     authentication='none',protocolName='chat',maxOutput=256)
        s.ask(db,'config.save',chat=None,revision=0,providers=[],models=[profile])
        assert sdk.lib.dc_add_chat(db,b'qa',b'qa',os.fsencode(s.work))
        s.ask(db,'chats.update',chat=None,id='qa',field='model',value='model')
    s.cmd('--stdin','goal-create','qa','3',stdin=b'Original')
    for case in ('identity','version','replacement'):
        before=s.read('goal.get')
        ref={k:before[k] for k in ['id','revision']}
        def switch(_,prompt):
            assert prompt==b'[y/N]'
            if case=='identity':
                cat=sdk.lib.dc_identity_open(os.fsencode(s.root))
                assert cat
                try:
                    rows=data(sdk.lib.dc_identity_request(cat,encode(dict(op='create',id='alternate',name='Alternate',kind='person',members=[]))))
                    for who in ('alternate','local'):
                        epoch=next(r['epoch'] for r in rows if r['id']==who)
                        rows=data(sdk.lib.dc_identity_request(cat,encode(dict(op='select',id=who,epoch=epoch))))
                finally:
                    sdk.lib.dc_identity_close(cat)
            else:
                with s.owner() as db:
                    if case=='version':
                        s.ask(db,'goal.edit',objective='Edited',**ref)
                    else:
                        s.ask(db,'goal.clear',**ref)
                        s.ask(db,'goal.create',objective='Replacement',maxGoalRounds=3)
        result=s.cmd(*rev(ref['revision']),'goal-run','qa',ref['id'],tty=YES,check=switch,code=69)
        after=s.read('goal.get')
        assert not s.read('goal.rounds') and after['roundsStarted']==0 and not peer.calls
        if case=='identity': assert after==before
        if case=='version': assert after['revision']==ref['revision']+1 and after['objective']=='Edited'
        if case=='replacement': assert after['id']!=ref['id'] and after['objective']=='Replacement'
        print('PASS C08',case,'exit=69 calls=0 rounds=0',ref,after['id'],after['revision'],result)
