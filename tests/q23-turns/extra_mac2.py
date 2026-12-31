"""mac2 补充边界。用真实来源序号核对 32 段顺序、跨宿主找回与未开启的自动回合。"""
from contextlib import closing
from pathlib import Path
import http.server
import json
import sys
import tempfile
import threading

modes=sys.argv[4:]
del sys.argv[4:]
import pair as p

def seed():
    items=['source-%02d-原文'%i for i in range(33)]
    history=[]
    for text in items:
        history.extend([text,'response'])
    history+=['padding '*4500]*16+['tail','answer']
    messages=[dict(role='assistant' if n%2 else 'user',content=v) for n,v in enumerate(history)]
    store=p.sdk.dc_open(bytes(p.root))
    assert store
    try:
        assert p.sdk.dc_bind_identity(store,b'local')
        assert p.sdk.dc_transcript_restore(store,b'full',b'local',p.encode(dict(title='Cap',messages=messages)))
        row=p.take(p.sdk.dc_workspace_request(store,p.encode(dict(op='chats.update',id='full',field='model',value='fixture'))))
        assert row['ok'],row
    finally:p.sdk.dc_close(store)
    with closing(p.connect(p.root/'conversations.sqlite')) as db:
        db.execute("""INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status)
          VALUES(4,'full','boundary','owned','recent',66,'owned',50000,256,'committed')""")
        db.executemany("INSERT INTO compact_sources VALUES('full','boundary',?,?)",[(2*i,p.sha(text)) for i,text in enumerate(items)])
        db.commit()
    return items

def capacity(items):
    start=len(p.calls)
    rows=p.cmd('history-sources','full','4')['items']
    assert [(v['seq'],v['digest']) for v in rows]==[(2*i,p.sha(text)) for i,text in enumerate(items)]
    def opt(i):
        return ['--reinclude','4',str(2*i)+':'+p.sha(items[i])]
    args=sum((opt(i) for i in reversed(range(32))),[])
    follow=['followup','full','cap32','limit']
    p.cmd(*args,*opt(32),*follow,code=64)
    assert len(p.calls)==start
    result=p.task(*args,*follow)
    assert result['state']=='completed' and len(p.calls)==start+1,result
    quotes=p.calls[-1]['quotes']
    assert len(quotes)==1 and json.loads(quotes[0].split(': ',1)[1])==items[:32][::-1]
    print('PASS B04 33 rejected before dispatch; 32 accepted in exact reverse order')
    return result['id'],args,follow

def inbox_disabled():
    before=len(p.calls)
    p.hold.clear()
    p.release.clear()
    if p.gui:
        temp=p.root/'staged'
        temp.write_bytes(p.encode(['normal','direct','hold-default']))
        temp.rename(p.root/'input')
    else:tid=p.cmd('followup','direct','optout','hold-default')['data']['id']
    try:
        assert p.hold.wait(10)
        p.cmd('--stdin','team-send','proj','sender','direct','pending','next-turn',body=b'MAIL-first')
    finally:p.release.set()
    if p.gui:p.ui()
    else:assert p.cmd('wait',tid,'12')['data']['state']=='completed'
    assert len(p.calls)==before+1 and p.calls[-1]['mail']==[]
    assert p.cmd('team-messages','proj')['messages'][0]['state']=='pending'
    print('PASS B03 no automatic dispatch while disabled; next-turn still pending')

with http.server.ThreadingHTTPServer(('127.0.0.1',0),p.Peer) as p.server:
    threading.Thread(target=p.server.serve_forever,daemon=True).start()
    for mode in modes:
        print('HOST',mode)
        with tempfile.TemporaryDirectory() as tmp:
            p.base=Path(tmp).resolve()
            p.root=p.base/'db'
            p.gui=mode=='gui'
            p.epoch=p.setup()
            items=seed()
            with p.host():
                tid,options,follow=capacity(items)
                inbox_disabled()
            before=len(p.calls)
            p.gui=not p.gui
            with p.host():
                assert p.cmd('request','cap32')['data']['id']==tid
                assert p.cmd(*options,*follow)['data']['id']==tid
                p.cmd(*options[3:],*options[:3],*follow,code=1)
                assert p.cmd('team-messages','proj')['messages'][0]['state']=='pending'
                if p.gui:
                    assert 'completed' in p.ui('lookup','cap32',p.epoch)
                assert len(p.calls)==before
                print('PASS B05 owner handoff, exact selection idempotent, reordered selection conflicts, no replay')
    p.server.shutdown()
