"""Native host goal driving with a deterministic loopback model."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler

from desktop_plan_review import ModelServer, tool
from desktop_skill_draft_management import SDK, wire


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        req=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages=req['messages']
        index=max(i for i,m in enumerate(messages) if m['role']=='user')
        prompt=messages[index]['content']
        tail=[m for m in messages[index+1:] if m['role']=='tool']
        if prompt=='owned-goal-automatic' and not tail:
            self.server.calls.append('user-create')
            message=dict(role='assistant',content=None,tool_calls=[tool(
                'create_goal',dict(objective='Owned automatic objective',max_goal_rounds=2),'goal-create')])
            reason='tool_calls'
        else:
            if prompt=='owned-goal-automatic':
                assert json.loads(tail[-1]['content'])['goal']['maxGoalRounds']==2
                self.server.calls.append('user-create-result')
            elif prompt.startswith('Continue the existing goal in round '):
                if prompt.endswith('Owned stop objective'):
                    self.server.calls.append('goal-awaits-stop')
                    time.sleep(1.2)
                else:
                    self.server.calls.append(prompt.split('.')[0])
            else:
                assert prompt=='owned-priority',prompt
                self.server.calls.append('user-priority')
            message=dict(role='assistant',content='Owned completed turn')
            reason='stop'
        if req.get('stream'):
            delta=dict(message)
            if reason=='tool_calls':
                delta['tool_calls'][0]['index']=0
            chunk=dict(choices=[dict(index=0,delta=delta,finish_reason=reason)])
            data=b'data: '+wire(chunk)+b'\n\ndata: [DONE]\n\n'
            mime='text/event-stream'
        else:
            data=wire(dict(choices=[dict(index=0,message=message,finish_reason=reason)]))
            mime='application/json'
        self.send_response(200)
        self.send_header('Content-Type',mime)
        self.send_header('Content-Length',str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError,ConnectionResetError):
            assert prompt.endswith('Owned stop objective')


def seed(sdk, state, work, endpoint):
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        assert sdk.lib.dc_add_chat(db,b'goal-fixture',b'Owned goal chat',os.fsencode(work))
        model=dict(id='profile',name='Owned',model='fixture',protocolName='chat',
                   endpoint=endpoint,maxOutput=256,authentication='none')
        sdk.get(db,'config.save',revision=0,models=[model],providers=[])
        sdk.get(db,'chats.update',id='goal-fixture',field='model',value='profile')
    finally:
        sdk.lib.dc_close(db)


with tempfile.TemporaryDirectory(prefix='dunlin-native-goal-') as tmp, ModelServer(('127.0.0.1',0),Peer) as peer:
    state,work=Path(tmp)/'state',Path(tmp)/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    peer.calls=[]
    thread=threading.Thread(target=peer.serve_forever,daemon=True)
    thread.start()
    endpoint='http://127.0.0.1:{}/v1'.format(peer.server_port)
    try:
        if sys.argv[1]=='mac':
            seed(SDK(sys.argv[3]),state,work,endpoint)
            command=[sys.argv[2],'--data-dir',str(state)]
            env=os.environ
        else:
            assert sys.argv[1]=='gtk'
            command=[sys.argv[2],str(state),str(work),endpoint]
            env=dict(os.environ,DUNLIN_UI_GOAL='1')
        try:
            subprocess.run(command,env=env,check=True,timeout=50)
        except (subprocess.CalledProcessError,subprocess.TimeoutExpired):
            print('Observed fixture requests: {}'.format(peer.calls),flush=True)
            raise
        assert peer.calls==['user-create','user-create-result',
            'Continue the existing goal in round 1 of 2','Continue the existing goal in round 2 of 2',
            'user-priority','Continue the existing goal in round 1 of 1','goal-awaits-stop'],peer.calls
        print('PASS model trace has exact native wake order and no round ahead of the human draft')
    finally:
        peer.shutdown()
        thread.join()
