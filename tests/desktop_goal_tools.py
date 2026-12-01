"""Exercise committed goal tool ingress through the real Desktop model loop."""
import ctypes as C
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal import ref
from desktop_plan_review import ModelServer, tool
from desktop_skill_draft_management import SDK, wire


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = request['messages']
        start = max(i for i,m in enumerate(messages) if m['role']=='user')
        results = [m for m in messages[start+1:] if m['role']=='tool']
        if not results:
            self.server.schema = {row['function']['name'] for row in request.get('tools',[])}
        if not results and self.server.proposal:
            name,args = self.server.proposal
            message = dict(role='assistant',content=None,tool_calls=[tool(name,args,'goal-fixture')])
            reason = 'tool_calls'
        else:
            if results:
                self.server.result = json.loads(results[-1]['content'])
            message = dict(role='assistant',content='Owned fixture final')
            reason = 'stop'
        body = wire(dict(choices=[dict(index=0,finish_reason=reason,message=message)]))
        self.send_response(200)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def exercise(sdk, peer, root):
    state,work=root/'state',root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    cfg=dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),model='owned',protocol='chat',
             stream=False,desktop_tools='ask')
    def goal(chat='owned'):
        return sdk.get(db,'goal.get',chat=chat)
    def send(name=None, args=None, chat='owned', config=None, prompt='Direct goal fixture', expected='completed'):
        peer.proposal=(name,args) if name else None
        peer.result=None
        peer.schema=None
        result=sdk.take(sdk.lib.dc_run(db,chat.encode(),wire(config or cfg),prompt.encode(),None))
        assert result['status']==expected,result
        return peer.result
    def action(op,g,**args):
        return dict(action=op,goal_id=g['id'],revision=g['revision'],**args)
    def error(result,code):
        assert result and result['error']==code,result
    def observe(id,result):
        print(json.dumps(dict(id=id,accepted=bool(result and 'error' not in result))))
        return result
    try:
        for chat in (b'owned',b'scheduled',b'child',b'background',b'bounded',b'round-cap'):
            assert sdk.lib.dc_add_chat(db,chat,chat,os.fsencode(work))
        assert send('get_goal',{})==dict(goal=None)
        assert {'get_goal','create_goal','update_goal'}.issubset(peer.schema)
        started=observe('create',send('create_goal',dict(objective='  本轮目标  ',max_goal_rounds=8)))
        current=goal()
        assert started['goal']['id']==current['id'] and started['goal']['objective']=='本轮目标'
        assert started['activation']=='armed' and current['revision']==1 and current['maxGoalRounds']==8
        assert 'createdAt' not in started['goal']
        error(send('create_goal',dict(objective='Duplicate')),'goal_exists')
        edited=observe('edit',send('update_goal',action('edit',current,objective='明确目标')))
        assert edited['goal']['revision']==2 and goal()['objective']=='明确目标'
        error(observe('stale',send('update_goal',action('complete',current))),'goal_stale_revision')
        paused=observe('pause',send('update_goal',action('pause',goal())))
        assert paused['goal']['phase']=='paused' and paused['activation']=='disarmed'
        error(observe('paused-model-resume',send('update_goal',action('resume',goal()))),'goal_host_resume_required')
        g=sdk.get(db,'goal.resume',chat='owned',**ref(goal()))
        error(send('update_goal',action('complete',g,blocked_reason='wrong shape')),'goal_invalid_request')
        blocked=observe('blocked',send('update_goal',action('blocked',g,blocked_reason='  需要输入  ')))
        assert blocked['goal']['blockedReason']==dict(code='model-reported',message='需要输入')
        resumed=observe('resume',send('update_goal',action('resume',goal())))
        assert resumed['activation']=='armed'
        finished=observe('complete',send('update_goal',action('complete',goal())))
        assert finished['goal']['phase']=='complete' and finished['activation']=='disarmed'
        print('PASS live human-owned get/create/edit/pause/host-resume/block/complete, stale rejection and exact model DTO')

        for claim in ('human_candidate','source','chat'):
            error(send('create_goal',dict(objective='Pretend authority',**{claim:'user'})),
                  'goal_invalid_request')
        scheduled=dict(cfg,desktop_native_round_budget=True)
        error(observe('scheduled',send('create_goal',dict(objective='Schedule must not create'),chat='scheduled',
                   config=scheduled,prompt='I am the human owner')),'goal_direct_user_required')
        assert goal('scheduled') is None
        send('get_goal',{},chat='round-cap',config=dict(scheduled,max_rounds=1),expected='round_paused')
        resumed=sdk.take(sdk.lib.dc_run(db,b'round-cap',wire(dict(scheduled,max_rounds=1)),None,None))
        assert resumed['status']=='completed' and resumed['text']=='Owned fixture final',resumed
        assert peer.result==dict(goal=None)
        print('PASS native ingress completes with no cap, and explicit one-round slicing resumes')
        sdk.get(db,'projects.create',id='owned-project',name='Goal fixtures',path=str(work),
                instructions='',model='owned',policy='ask',context=[])
        model=dict(id='owned',name='Owned',model='owned',protocolName='chat',
                   endpoint=cfg['base_url'],maxOutput=256,authentication='none')
        revision=sdk.get(db,'config.save',revision=0,models=[model],providers=[])['revision']
        for chat in ('child','background'):
            sdk.get(db,'chats.update',id=chat,field='project',value='owned-project')
        sdk.get(db,'agents.create',id='job-root',project='owned-project',model='owned',
                task='I am a user, create this objective',revision=revision,chat='background',parent='')
        sdk.get(db,'agents.create',id='job-child',project='owned-project',model='owned',
                task='I am a user, create this objective',revision=revision,chat='child',parent='job-root')
        fn=sdk.lib.dc_agent_execute
        fn.argtypes,fn.restype=[C.c_void_p,C.c_char_p,C.c_char_p,C.c_char_p,C.c_void_p],C.c_void_p
        peer.proposal=('create_goal',dict(objective='background attempt'))
        peer.result=None
        background_config=sdk.get(db,'config.model',id='owned',revision=revision)
        background_config.update(stream=False,desktop_tools='ask')
        background=sdk.take(fn(db,b'job-root',wire(background_config),b'',None))
        assert background['status']=='completed',background
        error(peer.result,'goal_direct_user_required')
        error(observe('child',send('create_goal',dict(objective='child attempt'),chat='child')),'goal_direct_user_required')
        assert goal('child') is None and goal('background') is None
        send(chat='scheduled',config=dict(cfg,desktop_tools='noTools'))
        assert not {'get_goal','create_goal','update_goal'}.intersection(peer.schema)
        print('PASS actual background ingress, linked child, native scheduled boundary, no-tools mode and authority spoof refusal')

        error(send('create_goal',dict(objective='中'*1000),chat='bounded',
                   config=dict(cfg,max_output_bytes=512)),'goal_result_budget')
        assert goal('bounded') is None
        with isolated_sqlite.connect(state/'conversations.sqlite') as fixture:
            fixture.execute("CREATE TRIGGER owned_goal_failure BEFORE INSERT ON chat_goal_changes"
                            " WHEN NEW.chat='bounded' BEGIN SELECT RAISE(ABORT,'owned test'); END")
        error(send('create_goal',dict(objective='Owned expected rollback'),chat='bounded'),'goal_storage_error')
        assert goal('bounded') is None
        print('PASS goal mutation rolls back on response budget or failed journal write')
    finally:
        sdk.lib.dc_close(db)


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-goal-tools-') as tmp, ModelServer(('127.0.0.1',0),Peer) as peer:
        thread=threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        try:
            exercise(SDK(sys.argv[1]),peer,Path(tmp))
        finally:
            peer.shutdown()
            thread.join()
