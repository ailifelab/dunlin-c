"""Goal owner APIs over the real Desktop writer and its independent WAL reader."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite
from desktop_plan_review import Model, ModelServer
from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p


def apis(sdk):
    for name, args, result in (
        ('dc_chat_fork',[P,S,S,S,C.c_int64,C.c_int,P,P],P),
        ('dc_read_view',[S,S],P),
        ('json_object_to_json_string_ext',[P,C.c_int],S),
        ('json_object_put',[P],C.c_int),
    ):
        fn = getattr(sdk.lib, name)
        fn.argtypes,fn.restype = args,result


def ref(goal):
    return {name:goal[name] for name in ('id','revision')}


def report(case, goal):
    fields={'revision','objective','phase','maxGoalRounds','roundsStarted','activation','blockedReason'}
    view={k:v for k,v in goal.items() if k in fields} if goal else None
    print(json.dumps(dict(id=case,accepted=True,view=view),ensure_ascii=False))


def fork(sdk, db, parent, child, through=-2, mode=0):
    row=sdk.lib.dc_chat_fork(db,parent.encode(),child.encode(),None,through,mode,None,None)
    assert row
    try:
        return json.loads(sdk.lib.json_object_to_json_string_ext(row,0))
    finally:
        sdk.lib.json_object_put(row)


def cold_rearm(sdk, path):
    db=sdk.lib.dc_open(os.fsencode(path))
    assert db
    goal=sdk.get(db,'goal.get',chat='owned')
    assert goal['phase']=='active' and goal['activation']=='disarmed'
    goal=sdk.get(db,'goal.resume',chat='owned',**ref(goal))
    assert goal['activation']=='armed'
    os._exit(73)


def exercise(sdk, root, config):
    apis(sdk)
    state,work=root/'state',root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    def get(action='get',chat='owned',**kwargs):
        return sdk.get(db,'goal.'+action,chat=chat,**kwargs)
    def reject(action,error,chat='owned',**kwargs):
        actual=sdk.request(db,'goal.'+action,chat=chat,**kwargs)
        assert actual==dict(ok=False,error=error),actual
    def read(action='get',chat='owned',**kwargs):
        request=wire(dict(op='goal.'+action,chat=chat,**kwargs))
        return sdk.take(sdk.lib.dc_read_view(os.fsencode(state),request))
    def say():
        result=sdk.take(sdk.lib.dc_run(db,b'owned',config,b'noop',None))
        assert result['status']=='completed',result
    try:
        for chat in (b'owned',b'other',b'empty'):
            assert sdk.lib.dc_add_chat(db,chat,chat,os.fsencode(work))
        assert get() is None and read()['data'] is None
        reject('create','goal_chat_unavailable',chat='missing',objective='fixture')
        reject('create','goal_invalid_objective',objective=' \t\u00a0\u3000 ')
        reject('create','goal_invalid_objective',objective='中'*6000)
        reject('create','goal_invalid_request',objective='fixture',maxGoalRounds=True)
        reject('create','goal_invalid_request',objective='fixture',maxGoalRounds=None)
        reject('create','goal_invalid_request',objective='fixture',maxGoalRounds=9007199254740992)
        goal=get('create',objective='\u3000\n 核对目标 A \u00a0')
        assert goal['objective']=='核对目标 A' and goal['phase']=='active' and goal['activation']=='armed'
        assert goal['revision']==1 and goal['maxGoalRounds']==256 and goal['roundsStarted']==0
        report('create',goal)
        assert 'activation' not in read()['data'] and read()['data']['id']==goal['id']
        assert read('pause',**ref(goal))['error']=='unsupported_read_view'
        for name in ('edit','pause','resume','complete','blocked','clear'):
            reject(name,'goal_not_found',chat='other',**ref(goal))
        reject('create','goal_exists',objective='replacement')
        reject('resume','goal_invalid_transition',**ref(goal))
        reject('edit','goal_invalid_request',**ref(goal))
        reject('edit','goal_stale_revision',id='goal-'+'0'*32,revision=1,objective='wrong')
        assert get(chat='other') is None
        assert fork(sdk,db,'empty','empty-fork')['ok'] and get(chat='empty-fork') is None
        say()
        first=get('edit',**ref(goal),objective='Retained historical objective',maxGoalRounds=12)
        report('edit',first)
        reject('pause','goal_stale_revision',**ref(goal))
        say()
        latest=get('edit',**ref(first),objective='Later source objective')
        assert fork(sdk,db,'owned','history',through=1)['ok']
        copy=get(chat='history')
        assert ref(copy)==ref(first) and copy['objective']==first['objective'] and copy['activation']=='disarmed',copy
        report('fork',copy)
        assert fork(sdk,db,'owned','latest')['ok']
        assert ref(get(chat='latest'))==ref(latest) and get(chat='latest')['activation']=='disarmed'
        assert get()==latest
        print('PASS durable current record, exact CAS, read-only WAL, scoped revisions and disarmed historical/latest forks')

        paused=get('pause',**ref(latest))
        assert paused['phase']=='paused' and paused['activation']=='disarmed'
        report('pause',paused)
        sdk.lib.dc_close(db)
        db=sdk.lib.dc_open(os.fsencode(state))
        assert db and get()==paused
        reject('pause','goal_invalid_transition',**ref(paused))
        active=get('resume',**ref(paused))
        report('resume',active)
        reject('blocked','goal_invalid_blocker',**ref(active),blockedReason={'code':'Bad_code','message':'Error'})
        blocked=get('blocked',**ref(active),blockedReason={'code':'fixture-required','message':'  待测试输入  '})
        assert blocked['phase']=='blocked' and blocked['activation']=='disarmed'
        assert blocked['blockedReason']==dict(code='fixture-required',message='待测试输入')
        report('block',blocked)
        done=get('complete',**ref(blocked))
        assert done['phase']=='complete' and 'blockedReason' not in done
        report('complete',done)
        reject('resume','goal_invalid_transition',**ref(done))
        tombstone=get('clear',**ref(done))
        assert tombstone==dict(id=done['id'],revision=done['revision']+1) and get() is None
        report('clear',None)
        assert fork(sdk,db,'owned','cleared')['ok'] and get(chat='cleared') is None
        again=get('create',objective='Current goal for cold restart',maxGoalRounds=8)
        assert again['id']!=done['id'] and again['revision']==1 and again['activation']=='armed'
        reject('edit','goal_stale_revision',id=done['id'],revision=1,objective='ABA attempt')
        dbfile=state/'conversations.sqlite'
        with isolated_sqlite.connect(dbfile) as fixture:
            fixture.execute("CREATE TRIGGER owned_goal_write_error BEFORE INSERT ON chat_goal_changes"
                            " WHEN NEW.chat='owned' BEGIN SELECT RAISE(ABORT,'owned write failure'); END")
        reject('pause','goal_storage_error',**ref(again))
        assert get()==again
        with isolated_sqlite.connect(dbfile) as fixture:
            fixture.execute('DROP TRIGGER owned_goal_write_error')
        sdk.lib.dc_close(db)
        db=None
        killed=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],'--cold-rearm',str(state)],timeout=20)
        assert killed.returncode==73,killed
        db=sdk.lib.dc_open(os.fsencode(state))
        current=get()
        assert current['phase']=='active' and current['activation']=='disarmed' and current['revision']==2
        assert current['id']==again['id'] and current['objective']==again['objective'] and current['maxGoalRounds']==8
        assert sdk.lib.dc_delete_chat(db,b'owned')
        assert not read()['ok'] and get(chat='history')['objective']==first['objective']
        with isolated_sqlite.connect(dbfile) as fixture:
            assert fixture.execute("SELECT count(*) FROM chat_goal_changes WHERE chat='owned'").fetchone()==(0,)
        print('PASS durable pause/block/complete/clear, rollback, new-goal ABA refusal, hard-exit disarm and chat cleanup')
    finally:
        if db:sdk.lib.dc_close(db)


def main():
    sdk=SDK(sys.argv[1])
    if len(sys.argv)>2:
        assert sys.argv[2]=='--cold-rearm'
        cold_rearm(sdk,sys.argv[3])
        return
    with tempfile.TemporaryDirectory(prefix='dunlin-goal-') as tmp, ModelServer(('127.0.0.1',0),Model) as peer:
        peer.observed={}
        thread=threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        config=wire(dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                         model='owned',protocol='chat',stream=False,desktop_tools='ask'))
        try:
            exercise(sdk,Path(tmp),config)
        finally:
            peer.shutdown()
            thread.join()


if __name__=='__main__':
    main()
