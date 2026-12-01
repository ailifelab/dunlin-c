"""Exercise model schedule operations through the committed Desktop turn."""
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_goal_tools import Peer
from desktop_plan_review import ModelServer
from desktop_skill_draft_management import SDK, wire


def observation(case, value):
    result = dict(id=case, accepted=not isinstance(value, dict) or 'code' not in value)
    if isinstance(value, list):
        result['kinds'] = sorted(row['kind'] for row in value)
    elif 'code' in value:
        result['code'] = value['code']
    else:
        for key in ('kind','title','prompt','state','deliveryMode','afterSeconds',
                    'everySeconds','timeZone','time','weekdays','expression','deleted'):
            if key in value:
                result[key] = value[key]
        if case in ('absolute', 'local-at'):
            result['scheduledAt'] = value['scheduledAt']
    return result


def exercise(sdk, peer, root):
    state, work = root/'state', root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    cfg = dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port), model='owned',
               protocol='chat', stream=False, desktop_tools='ask')

    def call(chat, tool, args, **settings):
        peer.proposal=('schedule_'+tool,args)
        peer.result=None
        result=sdk.take(sdk.lib.dc_run(db,chat.encode(),wire(dict(cfg,**settings)),b'Owned tool fixture',None))
        return result,peer.result

    try:
        for chat in ('root','other','child','parent','bounded'):
            key=chat.encode()
            assert sdk.lib.dc_add_chat(db,key,key,os.fsencode(work))
        sdk.get(db,'projects.create',id='owned',name='Owned',path=str(work),instructions='',
                model='owned',policy='ask',context=[])
        cfg_model=dict(id='owned',name='Owned',model='owned',protocolName='chat',
                       endpoint=cfg['base_url'],maxOutput=512,authentication='none')
        revision=sdk.get(db,'config.save',revision=0,models=[cfg_model],providers=[])['revision']
        for chat in ('parent','child'):
            sdk.get(db,'chats.update',id=chat,field='project',value='owned')
        sdk.get(db,'agents.create',id='job-parent',project='owned',model='owned',
                task='Owned parent',revision=revision,chat='parent',parent='')
        sdk.get(db,'agents.create',id='job-child',project='owned',model='owned',
                task='Owned child',revision=revision,chat='child',parent='job-parent')
        cases=json.loads((Path(__file__).parent/'fixtures/schedule-tools.json').read_text())
        created={}
        for case in cases:
            args=dict(case['args'])
            if 'ref' in case:
                args['id']=created[case['ref']]['id']
            chat='child' if case.get('child') else 'other' if case.get('other') else 'root'
            status,value=call(chat,case['tool'],args)
            assert status['status']=='completed' and value is not None,(case,status,value)
            assert {'schedule_create','schedule_list','schedule_update','schedule_delete'}<=peer.schema
            if case.get('child'):
                assert value['code']=='subagent_session',value
            elif case['tool']=='create' and 'code' not in value:
                created[case['id']]=value
            elif case['id']=='change-content':
                original=created['after']
                assert value['id']==original['id'] and value['scheduledAt']==original['scheduledAt']
                assert sdk.get(db,'schedule.get',chat='root',id=original['id'])['revision']==2
                _,again=call('root','update',dict(id=original['id'],title='Renamed after'))
                assert again==value and sdk.get(db,'schedule.get',chat='root',id=original['id'])['revision']==2
            print(json.dumps(observation(case['id'],value),sort_keys=True),flush=True)
        assert len(sdk.get(db,'schedule.list',chat='root'))==6
        assert not sdk.get(db,'schedule.list',chat='other')
        denied=sdk.request(db,'schedule.list',chat='child')
        assert denied['error']=='schedule_root_chat_required'
        status,_=call('bounded','create',dict(title='Owned',prompt='x'*1000,after_seconds=60),
                      max_output_bytes=512)
        assert not sdk.get(db,'schedule.list',chat='bounded')
        assert status['status']!='unknown',status
        print('PASS bounded model result rolls back the reminder and leaves the list empty')
    finally:
        sdk.lib.dc_close(db)


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-schedule-tools-') as root, ModelServer(('127.0.0.1',0),Peer) as peer:
        thread=threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        try:
            exercise(SDK(sys.argv[1]),peer,Path(root))
        finally:
            peer.shutdown()
            thread.join()
