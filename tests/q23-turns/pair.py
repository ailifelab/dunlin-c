"""以同一输入分别驱动包内 CLI 写者和离屏 WorkspaceStore。"""
from pathlib import Path
import ctypes as C, hashlib, http.server, json, os, subprocess, sys, tempfile, threading, time
from contextlib import contextmanager
sys.path.insert(0,str(Path("tests").resolve()))
from cli_desktop_controls import cli,sdk,running_owner,encode,take,P,S
from desktop_fixture_sqlite import connect
from contextlib import closing
sdk.dc_transcript_restore.argtypes=[P,S,S,S]
sdk.dc_bind_identity.argtypes=[P,S]
swift=sys.argv[3]
texts=["RED-APPLE-原文","BLUE-PEAR-原文"]
def sha(text):return hashlib.sha256(text.encode()).hexdigest()
digests=list(map(sha,texts))
calls=[]
hold=threading.Event()
release=threading.Event()

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_):pass
    def do_POST(self):
        assert not self.headers.get('Authorization') and self.path=='/v1/chat/completions'
        req=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        history=req['messages']
        prompt=history[-1].get('content','')
        quotes=[x['content'] for x in history if str(x.get('content')).startswith('Previously quoted chat text')]
        info=dict(model=req['model'],prompt=prompt[:70],mail=[x for x in ('first','second') if 'MAIL-'+x in prompt],pin='PIN-ORIGINAL' in prompt,quotes=quotes,tools=len(req.get('tools',[])),receipts=sum(x['role']=='tool' for x in history))
        calls.append(info)
        print('WIRE',info,flush=True)
        if prompt=='failonce' and sum(c['prompt']=='failonce' for c in calls)==1:
            self.send_error(400)
            return
        if prompt.startswith('hold'):
            hold.set()
            release.wait(15)
        reply='R-'+prompt.split('\n')[0][:20]
        if prompt=='long':reply='页'*3000+'END'
        msg=dict(role='assistant',content=reply)
        reason='stop'
        if req['model']=='limited' and not info['receipts']:
            tool=dict(id='probe',type='function',function=dict(name='job_list',arguments='{}'))
            if req.get('stream'):tool['index']=0
            msg=dict(role='assistant',content=None,tool_calls=[tool])
            reason='tool_calls'
        if req.get('stream'):
            body=b'data: '+encode(dict(choices=[dict(index=0,delta=msg,finish_reason=reason)]))+b'\n\ndata: [DONE]\n\n'
        else:body=encode(dict(choices=[dict(index=0,message=msg,finish_reason=reason)]))
        self.send_response(200)
        self.send_header('Content-Type','text/event-stream' if req.get('stream') else 'application/json')
        self.send_header('Content-Length',str(len(body)));self.end_headers()
        try:self.wfile.write(body)
        except OSError:pass

def setup():
    root.mkdir(mode=0o700)
    cat=sdk.dc_identity_open(bytes(root))
    selected=next(x for x in take(sdk.dc_identity_request(cat,encode(dict(op='list'))))['data'] if x['selected'])
    sdk.dc_identity_close(cat)
    print('IDENTITY',selected['id'],selected['epoch'])
    store=sdk.dc_open(bytes(root))
    assert store and sdk.dc_bind_identity(store,b'local')
    def req(op,**fields):
        row=take(sdk.dc_workspace_request(store,encode(dict(op=op,**fields))))
        assert row['ok'],row
        return row.get('data')
    provider=dict(id='owned',name='Test',routeID='local',endpoint=f'http://127.0.0.1:{server.server_port}/v1',protocolName='chat',authentication='none')
    model=dict(provider,id='fixture',providerID='owned',name='Fixture',model='wire',maxOutput=512,contextLimit=65536,contextBudget=65536,compactionStrategy='recent')
    model.pop('routeID')
    req('config.save',revision=0,providers=[provider],models=[model,dict(model,id='tiny',model='limited',maxRounds=1),dict({k:v for k,v in model.items() if k not in ('contextLimit','contextBudget','compactionStrategy')},id='nocontext',model='basic')])
    work=base/'work';work.mkdir();(work/'reference.txt').write_text('PIN-ORIGINAL')
    req('projects.create',id='proj',name='Owned',path=str(work),instructions='',model='fixture',context=['reference.txt'],contextVersions={'reference.txt':sha('PIN-ORIGINAL')},policy='ask')
    for name in ('direct','sender','ordinary','pause','recall','bare'):
        if name in ('recall','bare'):
            messages=[dict(role='assistant' if n%2 else 'user',content=v) for n,v in enumerate([texts[0],'first',texts[1],'second',texts[0],'third']+['history '*4500]*16+['tail','answer'])]
            assert sdk.dc_transcript_restore(store,name.encode(),b'local',encode(dict(title='Fixture',messages=messages)))
        else:assert sdk.dc_add_chat(store,name.encode(),name.encode(),bytes(work) if name in ('direct','sender') else b'')
        req('chats.update',id=name,field='model',value='tiny' if name=='pause' else 'nocontext' if name=='bare' else 'fixture')
    for name in ('sender','direct'):req('agents.join',project='proj',chat=name)
    sdk.dc_close(store)
    with closing(connect(root/'conversations.sqlite')) as db:
        db.execute("""INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status)
            VALUES(1,'recall','fixture-source','fixture-profile','recent',4,'fixture',2048,512,'committed')""")
        db.executemany("INSERT INTO compact_sources VALUES('recall','fixture-source',?,?)",[(0,digests[0]),(2,digests[1])])
        for rec,name,rows in [(2,'recall',[(0,digests[0]),(4,digests[0])]),(3,'bare',[(0,digests[0])])]:
            db.execute("INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status) VALUES(?,?,?,'fixture-profile','recent',6,'fixture',2048,512,'committed')",(rec,name,name))
            db.executemany("INSERT INTO compact_sources VALUES(?,?,?,?)",[(name,name,i,x) for i,x in rows])
        db.commit()
    return str(selected['epoch'])

def cmd(*args,code=0,body=b''):
    p=subprocess.run([cli,'--desktop-data',str(root),'--identity','local','--json',*args],input=body,cwd=base,capture_output=True,timeout=15)
    print('CLI',args,p.returncode,p.stdout.decode()[:360],p.stderr.decode()[:150],flush=True)
    assert code is None or p.returncode==code,(args,p.returncode)
    return json.loads(p.stdout) if p.stdout else {}
def ui(*args):
    if args:
        temp=root/'new'
        temp.write_bytes(encode(args))
        temp.rename(root/'input')
    out=root/'output'
    for _ in range(600):
        if out.exists():
            text=out.read_text()
            out.unlink()
            return text
        assert proc.poll() is None,proc.returncode
        time.sleep(.05)
    raise RuntimeError(args)
@contextmanager
def host():
    global proc
    if not gui:
        with running_owner(base,root):yield
        return
    proc=subprocess.Popen([swift,'--data-dir',str(root)],cwd=base)
    try:
        assert ui()=='ready'
        time.sleep(.6)
        yield
    finally:
        if proc.poll() is None:
            (root/'input').write_bytes(encode(['exit']))
            try:proc.wait(4)
            except subprocess.TimeoutExpired:proc.kill();proc.wait()
def task(*args):
    taskid=cmd(*args)['data']['id']
    return cmd('wait',taskid,'12',code=None)['data']
def recall():
    a,b=digests
    seqA,seqB='0:'+a,'2:'+b
    src=cmd('history-sources','recall','1')
    assert [(x['seq'],x['digest']) for x in src['items']]==[(0,a),(2,b)]
    tail=['followup','recall','syntax','probe']
    for invalid in ('-1:'+a,'+0:'+a,'00:'+a,'0::'+a,'0:'+a.upper(),'9223372036854775808:'+a,'0:'+a[:63],':'+a):
        cmd('--reinclude','1',invalid,*tail,code=64)
    cmd('--reinclude','1',seqA,'--reinclude','1',seqA,*tail,code=64)
    cmd('--reinclude','1',seqA,'--reinclude','2',seqB,*tail,code=64)
    cmd('--reinclude','1',seqA,'start','local','wire','startbad','reject','proj',code=64)
    cmd('--reference','reference.txt',seqA,*tail,code=64)
    def query(label,keys,expect=None,record='1',chat='recall'):
        opts=sum((['--reinclude',record,x] for x in keys),[])
        args=opts+['followup',chat,label,label]
        n=len(calls)
        row=task(*args)
        detail=cmd('status',row['id'])['data']
        print('CHECK',label,row['state'],len(calls)-n,detail.get('text','')[:150])
        if expect is None:
            assert row['state']=='failed' and len(calls)==n
        else:
            assert row['state']=='completed' and len(calls)==n+1
            quotes=calls[-1]['quotes']
            assert len(quotes)==1 and json.loads(quotes[0].split(': ',1)[1])==expect,quotes
            assert cmd(*args)['data']['id']==row['id'] and len(calls)==n+1
            cmd('--reinclude','1','3:'+a,*args[-4:],code=1)
    for label,keys,rec,chat in [('wrongseq',['2:'+a],'1','recall'),('wrongsha',['0:'+b],'1','recall'),
            ('mixedduplicate',[a,seqA],'1','recall'),('wrongchat',[seqA],'1','direct'),('wrongchatold',[a],'1','direct'),
            ('missing',[seqA],'91','recall'),('ambiguous',[a],'2','recall'),('stale',['0:'+'0'*64],'1','recall'),
            ('mixedstale',[seqA,'2:'+a],'1','recall')]:
        query(label,keys,record=rec,chat=chat)
    print('PASS B04 malformed, stale, cross-chat, mixed duplicate, ambiguous legacy, missing record')
    query('old',[a],[texts[0]])
    generated=cmd('history-context','recall')['items'][0]
    assert generated['id']>3 and generated['status']=='committed'
    new_record=str(generated['id'])
    rows=cmd('history-sources','recall',new_record)['items']
    assert any(x['seq']==2 and x['digest']==b for x in rows)
    query('actual',[seqB],[texts[1]],record=new_record)
    query('oldpair',digests,texts)
    query('precise',[seqB,seqA],texts[::-1])
    query('repeat',['4:'+a],[texts[0]],record='2')
    query('repeatboth',[seqA,'4:'+a],[texts[0]]*2,record='2')
    query('mixed',[seqB,a],texts[::-1])
    assert task('followup','recall','without','without')['state']=='completed'
    assert not calls[-1]['quotes']
    if gui:
        ui('source','recall','recall-gui','1',seqA,seqB)
        assert json.loads(calls[-1]['quotes'][0].split(': ',1)[1])==texts
        ui('normal','recall','after-gui')
        assert not calls[-1]['quotes']
        print('PASS B04 Swift two quotes then none')
    from cli_desktop_dialog import terminal
    with terminal(root,'--reinclude','1',seqB,'chat','recall') as (_,run):
        n=len(calls)
        run()
        assert b'R-typed' in run(text='typed')
        assert json.loads(calls[-1]['quotes'][0].split(': ',1)[1])==texts[1:]
        assert b'R-later' in run(text='later')
        assert len(calls)==n+2 and not calls[-1]['quotes']
    print('PASS B04 actual generated record, terminal first only')
    print('PASS B04 unique legacy, order, duplicate content at exact positions, one-turn, deduplication')
def discovery():
    pub=cmd('catalog')['data']
    page=cmd('catalog','models','0','1')['data']
    second=cmd('catalog','models','1','5',page['snapshot'])['data']
    assert page['models']+second['models']==pub['models'] and not second['has_more']
    for k in ['projects','providers']:
        assert cmd('catalog',k,'0','1',page['snapshot'])['data'][k]==pub[k]
    cmd('catalog','models','0','1','bad',code=None)
    rival=subprocess.run([cli,'--desktop-data',str(root),'--identity','local','owner'],cwd=base,capture_output=True,timeout=4)
    print('rival',rival.returncode,rival.stderr[:130])
    assert rival.returncode!=0 and cmd('catalog')['data']==pub
    print('PASS B01')
def tasks():
    n=len(calls)
    cmd('start','local','bad','wrong','reject',code=1)
    assert len(calls)==n
    for proj in [False,True]:
        key='project' if proj else 'plain'
        args=(['--terminal-approval'] if proj else [])+['start','local','wire',key,'open-'+key]+(['proj'] if proj else [])
        row=task(*args)
        assert row['state']=='completed',cmd('status',row['id'])
        chat=row['chat_id']
        assert cmd(*args)['data']['id']==row['id']
        cmd(*args[:5 if proj else 4],'another',*(['proj'] if proj else []),code=1)
        row=task('followup',chat,'next-'+key,'again-'+key)
        assert row['state']=='completed' and row['chat_id']==chat
        saved=cmd('messages',chat)['messages']
        assert [x['content'] for x in saved if x['role']=='user']==['open-'+key,'again-'+key]
        assert calls[-2]['tools']==0 if not proj else calls[-2]['tools']>0
    assert len(calls)==n+4
    rejected=cmd('followup','no-such-chat','invalid-target','missing',code=None)
    if rejected.get('ok'):
        assert cmd('wait',rejected['data']['id'],'8')['data']['state']=='failed'
    else:assert rejected.get('ok') is False or rejected.get('error')
    assert len(calls)==n+4
    print('PASS B02')
    row=task('followup','ordinary','pages','long')
    tid=row['id']
    assert row['state']=='completed'
    assert cmd('request','pages')['data']['id']==tid
    if os.getenv('FOREIGN_HOST'):
        subprocess.run([os.environ['FOREIGN_HOST'],str(root),epoch],check=True,timeout=6)
    full=''
    for _ in range(6):
        p=cmd('status',tid,str(len(full.encode())),'4096')['data']
        full+=p['text']
        assert len(full.encode())==p['next_offset']
        if not p['has_more']:break
    assert full=='页'*3000+'END'
    if gui:
        x=ui('lookup','pages',epoch)
        assert 'pages=3' in x and 'bytes=9003' in x,x
        assert 'missing' in ui('lookup','absent',epoch)
    cmd('continue',tid,'invalid-resume',code=1)
    hold.clear();release.clear()
    pending=cmd('followup','ordinary','blocked','hold-cancel')['data']['id']
    try:
        assert hold.wait(6)
        cmd('wait',pending,'1',code=124)
        assert cmd('request','blocked')['data']['id']==pending
        if gui:
            assert 'running' in ui('lookup','blocked',epoch,'stop')
            assert 'cancel' in ui('lookup','blocked',epoch,'cancel')
        else:cmd('cancel',pending)
    finally:release.set()
    assert cmd('wait',pending,'8')['data']['state']=='cancelled'
    if gui:
        paused=task('--terminal-approval','followup','pause','pauseone','budget','ask')
        assert paused['state']=='waiting_budget',cmd('status',paused['id'])
        assert 'completed' in ui('lookup','pauseone',epoch,'resume','goagain')
        assert cmd('status',paused['id'])['data']['state']=='completed'
        assert calls[-1]['receipts']==1 and calls[-2]['receipts']==0
    print('PASS B05')
def inbox():
    n=len(calls)
    hold.clear();release.clear()
    cmd('--project-inbox','--ptc-only','--terminal-approval','followup','direct','invalid','bad','ask',code=64)
    args=['--reference','reference.txt',sha('PIN-ORIGINAL')]
    cmd(*args,*args,'followup','direct','repeated','bad',code=64)
    if gui:
        (root/'input').write_bytes(encode(['inbox','direct','hold-inbox']))
    else:
        tid=cmd('--project-inbox','followup','direct','inbox','hold-inbox')['data']['id']
    try:
        assert hold.wait(6)
        for key in ['first','second']:
            cmd('--stdin','team-send','proj','sender','direct',key,'next-turn',body=('MAIL-'+key).encode())
        cmd('team-messages','proj')
    finally:release.set()
    if gui:ui()
    else:cmd('wait',tid,'12')
    print('B03 mail',calls[n:])
    mail=cmd('team-messages','proj')['messages']
    assert len(mail)==2 and all(x['state']=='consumed' for x in mail)
    assert len(calls)==n+3 and [x['mail'] for x in calls[n:]]==[[],['first'],['second']]
    print('PASS B03 explicit inbox')
def native():
    n=len(calls)
    for kind,chat,prompt in [('normal','ordinary','first'),('normal','ordinary','again'),('normal','direct','plain'),('pin','direct','chosen'),('normal','direct','after')]:
        assert 'R-'+prompt in ui(kind,chat,prompt)
    assert [x['pin'] for x in calls[n:]]==[False,False,False,True,False]
    n=len(calls)
    ui('normal','ordinary','failonce')
    ui('retry','ordinary','retry')
    saved=cmd('messages','ordinary')['messages']
    print('B06 retry',calls[n:],[(x['role'],x['content'][:20]) for x in saved])
    assert sum(x['content']=='failonce' for x in saved)==1
    assert len(calls)==n+2 and saved[-1]['content']=='R-failonce'
    n=len(calls)
    ui('stale','direct','decline-stale')
    assert len(calls)==n
    assert not any(x['content']=='decline-stale' for x in cmd('messages','direct')['messages'])
    print('PASS B03 stale, B06 native retry')
def originals():
    with host():
        recall()
    prefs=root/'settings.json'
    original=prefs.read_bytes() if prefs.exists() else None
    setup_prefs=json.loads(original) if original else {}
    setup_prefs['context']=dict(automatic=False,strategy='recent',threshold=.8,retainTurns=2,summaryOutput=128)
    prefs.write_bytes(encode(setup_prefs))
    prefs.chmod(0o600)
    with host():
        before=len(calls)
        row=task('--reinclude','3','0:'+digests[0],'followup','bare','no-policy','no-policy')
        print('No context policy',row['state'],len(calls)-before)
        assert row['state']=='failed' and len(calls)==before
        print('PASS B04 reject without context policy')
    if original:prefs.write_bytes(original)
    else:prefs.unlink()
def exercise():
    if not os.getenv('SKIP_B04'): originals()
    if os.getenv('ONLY_B04'):return
    with host():
        discovery()
        tasks()
        inbox()
        if gui:native()
    cmd('catalog',code=69)
    for chat in ('ordinary','direct'):
        saved=cmd('messages',chat)['messages']
        if chat=='direct':
            assert sum('MAIL-first' in x['content'] for x in saved)==1
            if gui:assert saved[-1]['content']=='R-after'
        elif gui:assert saved[-1]['content']=='R-failonce'
        print('COLD',chat,[(x['role'],x['content'][:20]) for x in saved])
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as server:
    threading.Thread(target=server.serve_forever,daemon=True).start()
    for mode in sys.argv[4:]:
        gui=mode=='gui'
        print('HOST',mode)
        with tempfile.TemporaryDirectory(prefix='t-') as td:
            base=Path(td).resolve()
            root=base/'db'
            epoch=setup()
            exercise()
    server.shutdown()
