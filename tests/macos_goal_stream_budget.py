"""真实分片的 Responses 回环验收。只在临时目录生成测试记录。"""
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_goal_round import drive
from desktop_goal import ref
from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire

TEXT='逐项检查，按回执复核。\n'*620+'全部结束。'


def frames():
    part=dict(type='output_text',text=TEXT,annotations=[])
    msg=dict(type='message',id='m1',role='assistant',status='completed',content=[part])
    response=dict(id='r1',status='completed',output=[msg])
    fields=dict(item_id='m1',content_index=0,output_index=0)
    yield dict(type='response.created',response=dict(response,status='in_progress',output=[]))
    yield dict(type='response.output_item.added',output_index=0,item=dict(msg,content=[],status='in_progress'))
    yield dict(type='response.content_part.added',part=dict(part,text=''),**fields)
    for i,c in enumerate(TEXT):
        yield dict(type='response.output_text.delta',delta=c,sequence_number=i+3,**fields)
    yield dict(type='response.completed',response=response)


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_POST(self):
        req=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert self.path=='/v1/responses' and req['stream'] and req['max_output_tokens']==16384
        self.server.calls+=1
        self.send_response(200)
        self.send_header('Content-Type','text/event-stream')
        self.send_header('Content-Length',str(len(self.server.body)))
        self.end_headers()
        try:self.wfile.write(self.server.body)
        except (BrokenPipeError,ConnectionResetError):pass


def exercise(sdk,tmp,peer):
    peer.body=b''.join(b'event: '+f['type'].encode()+b'\ndata: '+wire(f)+b'\n\n' for f in frames())
    assert 1024*1024<len(peer.body)<2*1024*1024
    print('wire',len(peer.body),'text',len(TEXT.encode()),'deltas',len(TEXT))
    db=sdk.lib.dc_open(os.fsencode(tmp))
    assert db
    try:
        for chat,explicit,goal in [('goal',False,True),('explicit',True,True),('direct',False,False),('direct-limit',True,False)]:
            cfg=dict(base_url='http://127.0.0.1:%s/v1'%peer.server_port,protocol='responses',
                     model='owned',stream=True,max_tokens=16384,desktop_tools='ask')
            if explicit:cfg['max_response_bytes']=1048576
            peer.calls=0
            assert sdk.lib.dc_add_chat(db,chat.encode(),b'Owned',b'')
            if goal:
                g=sdk.get(db,'goal.create',chat=chat,objective='Inspect local report',maxGoalRounds=2)
                result=drive(sdk,db,chat,cfg,g)
            else:
                result=sdk.take(sdk.lib.dc_run(db,chat.encode(),wire(cfg),b'Report',None))
            print(chat,result.get('status'),len(result.get('text','')),peer.calls)
            assert peer.calls==1
            if explicit:
                assert result['status']=='budget' and result['text']=='model response exceeds byte limit'
                if goal:
                    sealed=sdk.get(db,'goal.get',chat=chat)
                    assert sealed['activation']=='disarmed'
                    def round_row():
                        return sdk.get(db,'goal.rounds',chat=chat)[0]
                    entry=round_row()
                    assert entry['reviewBudget'] and entry['settled'] and not entry['continueAutomatically'],entry
                    # 当前窗口已切换回合、未结束的请求和历史账本都不能借用这个已结算标志。
                    with isolated_sqlite.connect(tmp/'conversations.sqlite') as fixture:
                        fixture.execute("UPDATE run_records SET status='unknown' WHERE chat=?", (chat,))
                    assert not round_row()['reviewBudget'] and not round_row()['settled']
                    with isolated_sqlite.connect(tmp/'conversations.sqlite') as fixture:
                        fixture.execute("UPDATE run_records SET status='budget' WHERE chat=?", (chat,))
                    assert round_row()['reviewBudget']
                    resumed=sdk.get(db,'goal.resume',chat=chat,**ref(sealed))
                    del cfg['max_response_bytes']
                    verified=drive(sdk,db,chat,cfg,resumed)
                    assert verified['status']=='completed' and verified['text']==TEXT,str(verified)[:150]
                    assert peer.calls==2 and not round_row()['reviewBudget']
                    assert [r['status'] for r in sdk.get(db,'goal.rounds',chat=chat)]==['completed','budget']
                    print('PASS confirmed new round, previous failure retained, mismatched run blocked')
            else:
                assert result['status']=='completed' and result['text']==TEXT,str(result)[:150]
        print('PASS direct and autonomous long streams, explicit 1 MiB still rejects, no retries')
    finally:sdk.lib.dc_close(db)


if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d,http.server.HTTPServer(('127.0.0.1',0),Peer) as server:
        t=threading.Thread(target=server.serve_forever,daemon=True)
        t.start()
        try:exercise(SDK(sys.argv[1]),Path(d),server)
        finally:
            server.shutdown()
            t.join()
