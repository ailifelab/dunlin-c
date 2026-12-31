"""Runs real Desktop goal turns through an isolated chat, model and filesystem."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal import ref
from desktop_goal_tools import Peer
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer
from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p


class RoundPeer(Peer):
    def do_POST(self):
        self.server.calls += 1
        if self.server.fail:
            self.rfile.read(int(self.headers['Content-Length']))
            self.send_error(400)
            return
        super().do_POST()


def drive(sdk, db, chat, cfg, goal, hooks=None):
    fn=sdk.lib.dc_goal_continue_with_secret
    fn.argtypes,fn.restype=[P,S,S,S,C.c_int64,P,S],P
    return sdk.take(fn(db,chat.encode(),wire(cfg),goal['id'].encode(),goal['revision'],
                       C.byref(hooks) if hooks else None,b''))


def crash(sdk, directory, cfg):
    db=sdk.lib.dc_open(os.fsencode(directory))
    goal=sdk.get(db,'goal.get',chat='crash')
    goal=sdk.get(db,'goal.resume',chat='crash',**ref(goal))
    if sys.platform=='darwin':
        # macOS 默认只暴露命令工具。强退点必须在真实的文件写入之后。
        cfg=dict(cfg,desktop_file_profile='dsh-rc3')
        sdk.get(db,'permissions.set',chat='crash',mode='request')

    @APPROVE
    def approve(_, name, args):
        return int(name==b'write_file' and json.loads(args)==dict(
            path='crash-proof.txt',text='Committed fixture effect',expected_sha256='new'))

    @EVENT
    def event(_, topic, payload):
        if topic==b'tool.post_execute':
            os._exit(73)

    drive(sdk,db,'crash',cfg,goal,Hooks(None,event,approve,CANCEL()))
    raise AssertionError('fixture did not reach crash point')


def exercise(sdk, directory, peer):
    work,state=directory/'work',directory/'state'
    work.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    cfg=dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),model='owned',
             protocol='chat',stream=False,desktop_tools='ask')
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    def get(chat):
        return sdk.get(db,'goal.get',chat=chat)
    def rounds(chat):
        return sdk.get(db,'goal.rounds',chat=chat)
    def start(chat, budget):
        assert sdk.lib.dc_add_chat(db,chat.encode(),chat.encode(),os.fsencode(work))
        return sdk.get(db,'goal.create',chat=chat,objective='Owned '+chat,maxGoalRounds=budget)
    def run(chat,g,proposal=None,hooks=None):
        peer.result=None
        peer.proposal=proposal
        return drive(sdk,db,chat,cfg,g,hooks)
    def update(g,action,**fields):
        return 'update_goal',dict(action=action,goal_id=g['id'],revision=g['revision'],**fields)
    try:
        g=start('normal',4)
        sdk.get(db,'chats.update',id='normal',field='draft',value='User has priority')
        assert run('normal',g)['error']=='goal_yield_to_input' and not rounds('normal')
        sdk.get(db,'chats.update',id='normal',field='draft',value='')
        stale=dict(g,revision=g['revision']+1)
        assert run('normal',stale)['error']=='goal_stale_revision'
        assert run('normal',g,('create_goal',{'objective':'spoof'}))['status']=='completed'
        assert peer.result['error']=='goal_direct_user_required'
        assert run('normal',g,update(dict(g,revision=3),'complete'))['status']=='completed'
        assert peer.result['error']=='goal_stale_revision'
        assert run('normal',g,update(g,'complete'))['status']=='completed'
        assert get('normal')['phase']=='complete' and not get('normal')['activation']=='armed'
        history=rounds('normal')
        assert [r['round'] for r in history]==[3,2,1] and history[0]['reason']=='goal_complete'
        read=sdk.lib.dc_read_view
        read.argtypes,read.restype=[S,S],P
        assert sdk.take(read(os.fsencode(state),wire(dict(op='goal.rounds',chat='normal'))))['data']==history
        print('PASS host drives separate turns, stale and spoofed authority rejected, completion and WAL history retained')

        g=start('blocked',5)
        for expected in ('goal_blocker_needs_confirmation','goal_blocker_needs_confirmation',None):
            assert run('blocked',g,update(g,'blocked',blocked_reason='Owned missing input'))['status']=='completed'
            assert peer.result.get('error')==expected,peer.result
        assert get('blocked')['phase']=='blocked'
        assert rounds('blocked')[0]['reason']=='goal_blocked'
        assert all(row['blocker']=='Owned missing input' for row in rounds('blocked'))

        g=start('budget',1)
        assert run('budget',g)['status']=='completed'
        assert get('budget')['roundsStarted']==1 and get('budget')['activation']=='disarmed'
        assert get('budget')['phase']=='blocked' and get('budget')['blockedReason']['code']=='round-limit'
        capped=get('budget')
        print(json.dumps(dict(id='round-cap',accepted=True,roundsStarted=capped['roundsStarted'],
                              phase=capped['phase'],activation=capped['activation'],code=capped['blockedReason']['code'])))
        assert rounds('budget')[0]['reason']=='round_budget'
        assert run('budget',g)['status']=='busy'
        assert sdk.request(db,'goal.resume',chat='budget',**ref(get('budget')))['error']=='goal_round_budget'
        print('PASS three-round repeated blocker, per-revision gate and exhausted budget stop')

        g=start('failure',4)
        peer.fail=True
        failed=run('failure',g)
        peer.fail=False
        assert failed['status']=='failed' and 'retryRun' not in failed,failed
        assert rounds('failure')[0]['status']=='failed' and get('failure')['activation']=='disarmed'
        g=start('rollback',4)
        calls=peer.calls
        with isolated_sqlite.connect(state/'conversations.sqlite') as fixture:
            fixture.execute("CREATE TRIGGER owned_round_write_error BEFORE INSERT ON chat_goal_rounds"
                            " WHEN NEW.chat='rollback' BEGIN SELECT RAISE(ABORT,'owned test'); END")
        assert run('rollback',g)['status']=='failed' and peer.calls==calls
        assert not rounds('rollback') and get('rollback')['roundsStarted']==0
        print('PASS failure is distinct and rejected checkpoint admission makes no remote request')

        g=start('revised',4)
        new_revision=[]
        @EVENT
        def replace_after_commit(_,topic,payload):
            if topic==b'chat.commit' and not new_revision:
                paused=sdk.get(db,'goal.pause',chat='revised',**ref(g))
                new_revision.append(sdk.get(db,'goal.resume',chat='revised',**ref(paused)))
        hooks=Hooks(None,replace_after_commit,APPROVE(),CANCEL())
        assert run('revised',g,update(g,'complete'),hooks=hooks)['status']=='completed'
        assert peer.result['error']=='goal_round_authority_required'
        assert get('revised')==new_revision[0] and get('revised')['activation']=='armed'
        assert rounds('revised')[0]['reason']=='goal_changed'
        print('PASS stale admitted round cannot mutate or disarm the reactivated revision')

        g=start('cancel',4)
        stopped=False
        @EVENT
        def stop_after_commit(_,topic,payload):
            nonlocal stopped
            if topic==b'chat.commit':stopped=True
        @CANCEL
        def cancelled(_):
            return int(stopped)
        hooks=Hooks(None,stop_after_commit,APPROVE(),cancelled)
        cancelled_result=run('cancel',g,hooks=hooks)
        assert cancelled_result['status']=='cancelled',cancelled_result
        assert rounds('cancel')[0]['status']=='cancelled' and get('cancel')['phase']=='paused'
        assert get('cancel')['activation']=='disarmed'

        g=start('crash',4)
        sdk.lib.dc_close(db)
        db=None
        peer.proposal=('write_file',dict(path='crash-proof.txt',text='Committed fixture effect',expected_sha256='new'))
        child=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],'--crash',str(state),json.dumps(cfg)],timeout=20)
        assert child.returncode==73,child
        assert (work/'crash-proof.txt').read_text()=='Committed fixture effect'
        db=sdk.lib.dc_open(os.fsencode(state))
        assert get('crash')['activation']=='disarmed' and get('crash')['roundsStarted']==1
        rows=rounds('crash')
        assert rows[0]['status']=='interrupted' and rows[0]['reason']=='owner_recovered'
        resumed=sdk.take(sdk.lib.dc_run(db,b'crash',wire(cfg),None,None))
        assert resumed==dict(status='unknown',error='goal_round_recovery_required'),resumed
        assert rounds('crash')==rows
        with isolated_sqlite.connect(state/'conversations.sqlite') as fixture:
            checkpoint=json.loads(fixture.execute("SELECT state FROM chats WHERE id='crash'").fetchone()[0])
            marker=checkpoint['messages'][0]['_dunlin_goal_round']
            assert marker==dict(id=g['id'],revision=2,round=1)
        print('PASS cancellation and hard exit after independently approved file effect preserve exact round without replay')
    finally:
        if db:sdk.lib.dc_close(db)


if __name__=='__main__':
    sdk=SDK(sys.argv[1])
    if len(sys.argv)>2:
        assert sys.argv[2]=='--crash'
        crash(sdk,sys.argv[3],json.loads(sys.argv[4]))
    else:
        with tempfile.TemporaryDirectory(prefix='dunlin-round-') as tmp, ModelServer(('127.0.0.1',0),RoundPeer) as peer:
            peer.fail=False
            peer.calls=0
            thread=threading.Thread(target=peer.serve_forever,daemon=True)
            thread.start()
            try:
                exercise(sdk,Path(tmp),peer)
            finally:
                peer.shutdown()
                thread.join()
