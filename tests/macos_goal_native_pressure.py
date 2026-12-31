"""合成 Responses 协议长任务。真实 C 宿主、目标、文件和 SQLite，只访问本机回环。"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading
from desktop_skill_draft_management import SDK, wire
from desktop_goal_round import drive
from desktop_plan_review import APPROVE, EVENT, CANCEL, Hooks

assert __debug__ and sys.platform=='darwin'
GOAL='RIVER-9142: verify the index, preserve every existing item and only create the receipt once.'
SUMMARY='RIVER-9142: keep every item. The receipt exists. Continue with the remaining index entries.'
CONFIG=dict(modelLimit=65536,deploymentLimit=0,selectedLimit=65536,outputLimit=4096,
            requestedOutput=2048,reserve=512,strategy='semantic',automatic=True,
            threshold=.50,retainRatio=.12,headroomTokens=8192,retainTurns=2,summaryOutput=1024)

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        s=self.server
        raw=self.rfile.read(int(self.headers['Content-Length']))
        req=json.loads(raw)
        assert self.path=='/v1/responses' and not req.get('stream')
        kind='main' if req.get('tools') else 'summary'
        n=len(s.requests)
        s.requests.append((kind,len(raw),req))
        if kind=='main' and len(raw)>285000:
            self.send_error(400)
            return
        if kind=='summary':
            content='UNFINISHED-IGNORE' if s.mode=='truncated' else SUMMARY
        else:
            assert GOAL in raw.decode()
            i=s.main
            s.main+=1
            content=None
            if i==0 or (s.mode=='replay' and i==15):
                name,args='write_file',dict(path='receipt.txt',text='ONLY-ONCE\n',expected_sha256='new')
            elif s.mode=='progress' and i in (2,29):
                name,args='todo_write',dict(todos=[
                    dict(content='Receipt A918',status='completed'),
                    dict(content='Review K412',status='pending' if i==2 else 'completed')])
            elif i<s.limit:
                name,args='read_file',dict(path='item-%02d.txt'%i)
            elif s.mode=='budget':
                content='Review is still in progress.'
            elif i==s.limit:
                name,args='update_goal',dict(goal_id=s.goal['id'],revision=s.goal['revision'],action='complete')
            else:content='Verified RIVER-9142.'
        if content:
            items=[dict(type='message',id='m'+str(n),role='assistant',status='completed',
                        content=[dict(type='output_text',text=content,annotations=[])])]
        else:
            items=[dict(type='reasoning',id='r'+str(n),summary=[],encrypted_content='opaque-%d-'%n+'Z'*8192),
                   dict(type='function_call',id='i'+str(n),call_id='c'+str(n),name=name,
                        arguments=wire(args).decode(),status='completed')]
        inp=1024+len(raw)//6
        if s.mode=='usage' and s.main in (6,12,18,24,30):inp=33500
        response=dict(id='response_'+str(n),status='completed',output=items,
                      usage=dict(input_tokens=inp,output_tokens=28,total_tokens=inp+28))
        if kind=='summary' and s.mode=='truncated':
            response.update(status='incomplete',incomplete_details=dict(reason='max_output_tokens'))
            items[0]['status']='incomplete'
        body=wire(response)
        self.send_response(200)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(body)))
        self.end_headers()
        self.wfile.write(body)

def check(sdk,path,peer,mode):
    print("case",mode)
    peer.mode=mode
    state=path/'state';work=path/'work'
    state.mkdir(mode=0o700);work.mkdir(mode=0o700)
    peer.limit=5 if mode in ('budget','unresolved') else 32
    peer.main=0;peer.requests=[]
    prompts=[];events=[]
    if mode in ('unresolved','unresolved-boundary'):
        (work/'receipt.txt').write_text('NEWER\n')
    for i in range(1,peer.limit):
        (work/('item-%02d.txt'%i)).write_text('ENTRY-%02d '%i+('case information '*96))
    @APPROVE
    def approve(_,name,args):
        prompts.append((name,json.loads(args)))
        return int(prompts==[(b'write_file',dict(path='receipt.txt',text='ONLY-ONCE\n',expected_sha256='new'))])
    @EVENT
    def observe(_,topic,payload):
        if topic:events.append(topic.decode())
    @CANCEL
    def cancel(_):
        return int(mode=='cancel' and 'context.compacting' in events)
    hooks=Hooks(None,observe,approve,cancel)
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db and sdk.lib.dc_add_chat(db,b'job',b'Test',os.fsencode(work))
    sdk.get(db,'permissions.set',chat='job',mode='request')
    peer.goal=sdk.get(db,'goal.create',chat='job',objective=GOAL,maxGoalRounds=1 if mode=='budget' else 12)
    cfg=dict(base_url='http://127.0.0.1:%s/v1'%peer.server_port,model='owned',protocol='responses',stream=False,
             desktop_tools='ask',desktop_file_profile='dsh-rc3',max_tokens=2048,desktop_context=CONFIG,timeout_ms=20000)
    try:
        for i in range(12):
            result=drive(sdk,db,'job',cfg,peer.goal,hooks)
            goal=sdk.get(db,'goal.get',chat='job')
            print('round',i+1,'status',result.get('status'),goal['phase'],'requests',peer.main,
                  'summaries',sum(k=='summary' for k,_,_ in peer.requests),
                  'largest',max((b for k,b,_ in peer.requests if k=='main'),default=0),flush=True)
            if mode in ('unresolved','unresolved-boundary'):
                rounds=sdk.get(db,'goal.rounds',chat='job')
                assert (work/'receipt.txt').read_text()=='NEWER\n' and len(prompts)<=1
                assert len(rounds)==1 and rounds[0]['status']=='failed' and result['status']=='failed'
                assert goal['activation']=='disarmed' and goal['phase']=='active'
                assert 'context.round_boundary' not in events
                with sqlite3.connect((state/'conversations.sqlite').as_uri()+'?mode=ro',uri=True) as dbfile:
                    rows=dbfile.execute("select name,outcome,result from tool_records where chat='job' order by proposal").fetchall()
                    assert len([r for r in rows if r[0]=='write_file'])==1
                    assert 'file_version_conflict' in rows[0][2],rows[0]
                    assert any(r[0]=='read_file' and r[1]=='completed' for r in rows)
                    assert any(r[0]=='update_goal' for r in rows)==(mode=='unresolved')
                print('PASS unresolved effect cannot be cleared by reads, completion request or pressure')
                return
            if mode=='cancel' and i==1:
                assert result['status']=='cancelled' and goal['phase']=='paused',result
                assert len(prompts)==1 and (work/'receipt.txt').read_text()=='ONLY-ONCE\n'
                assert 'context.compacted' not in events and not any(k=='summary' for k,_,_ in peer.requests)
                print('PASS cancellation, no second dispatch or summary')
                return
            assert result['status']=='completed',str(result)[:360]
            if mode=='budget':
                rounds=sdk.get(db,'goal.rounds',chat='job')
                assert goal['phase']=='blocked' and len(rounds)==1 and rounds[0]['reason']=='round_budget'
                print('PASS configured round cap, blocked instead of completion')
                return
            if mode=='usage' and i==0:assert peer.main==6
            if goal['phase']=='complete': break
            assert goal['phase']=='active' and goal['activation']=='armed'
        assert goal['phase']=='complete'
        rounds=sdk.get(db,'goal.rounds',chat='job')
        assert 3<=len(rounds)<=12 and rounds[0]['reason']=='goal_complete'
        assert all(r['reason']=='context_boundary' for r in rounds[1:])
        assert all(r['settled'] and r['continueAutomatically'] for r in rounds[1:])
        assert rounds[0]['settled'] and not rounds[0]['continueAutomatically']
        assert events.count('context.round_boundary')==len(rounds)-1
        assert events.count('context.compacted')>=2
        assert len(prompts)==1 and (work/'receipt.txt').read_text()=='ONLY-ONCE\n'
        assert peer.main in [peer.limit+1,peer.limit+2]
        prev={}
        for kind,length,r in peer.requests:
            text=wire(r).decode()
            if kind=='summary':
                assert 'opaque-' not in text
                assert 'hard limit of 1024 output tokens' in text and '## Critical Context' in text
                assert r['max_output_tokens']==1024
                continue
            assert GOAL in text
            for item in r['input']:
                if item.get('type')=='reasoning':
                    key=item['id']
                    assert item['encrypted_content']=='opaque-%s-'%key[1:]+'Z'*8192
                    assert prev.setdefault(key,item)==item
        scope=sqlite3.connect((state/'conversations.sqlite').as_uri()+'?mode=ro',uri=True)
        try:
            records=scope.execute("select source_count,before_bytes,after_bytes,summary from compaction_records where chat='job' and status='committed' order by created").fetchall()
            assert len(records)>=2 and all(a>b and 'RIVER-9142' in text for _,a,b,text in records)
            rows=scope.execute("select state from chats where id='job'").fetchone()
            history=json.loads(rows[0])['messages']
            assert sum(m['role']=='tool' for m in history)==peer.limit+1
            assert sum('opaque-' in wire(m).decode() for m in history)==peer.limit+1
            assert scope.execute("select count(*) from file_operations where chat='job' and state='applied'").fetchone()[0]==1
            rows=scope.execute("select name,stage,outcome,result from tool_records where chat='job' order by proposal").fetchall()
            assert len(rows)==peer.limit+1
            assert all(row[1:3]==('committed','completed') for i,row in enumerate(rows) if not(mode=='replay' and i==15))
            if mode=='replay':
                assert rows[15][1]=='not_executed' and 'already applied' in rows[15][3],rows[15]
            if mode=='progress':
                scope_rows=[wire(r).decode() for k,_,r in peer.requests if k=='main']
                assert len([r for r in rows if r[0]=='todo_write'])==2
                assert all('Review K412' not in x[-1] for x in records)
                for before,r in enumerate(scope_rows[:-1],1):
                    if 11<=before<29:
                        assert 'Review K412' in r and 'Receipt A918' in r and 'pending' in r,before
                print('PASS previous verified plan available despite omission in model summaries')
            if mode=='truncated':
                assert all('UNFINISHED-IGNORE' not in text for _,a,b,text in records)
                assert all('UNFINISHED-IGNORE' not in wire(r).decode() for k,_,r in peer.requests)
                assert events.count('context.local_candidate')==len(records)
                assert len(records)==sum(k=='summary' for k,_,_ in peer.requests)
                assert any('navigationOnly' in wire(req).decode() for k,_,req in peer.requests if k=='main')
            else:
                assert any(SUMMARY in wire(req).decode() for k,_,req in peer.requests if k=='main')
            print('PASS committed',len(records),'canonical rows',len(history),'full tool pairs',peer.limit+1,'applied once')
        finally: scope.close()
    finally:sdk.lib.dc_close(db)
if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d,http.server.HTTPServer(('127.0.0.1',0),Peer) as server:
        thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
        try:
            for mode in ('unresolved','unresolved-boundary','progress','truncated','volume','replay','usage','cancel','budget'):
                p=Path(d).resolve()/mode
                p.mkdir(mode=0o700)
                check(SDK(sys.argv[1]),p,server,mode)
        finally:server.shutdown();thread.join()
