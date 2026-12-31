"""在隔离身份模拟预览后来源丢失或变更，核对发送与聊天持久状态。"""
from contextlib import closing
from pathlib import Path
import sys,http.server,threading,tempfile,json
import pair as p

def check():
    a,b=p.digests
    path=p.root/"conversations.sqlite"
    def state():
        with closing(p.connect(path)) as db:
            return {name:p.sha(data) for name,data in db.execute("SELECT id,state FROM chats WHERE id IN ('recall','bare')")}
    with p.host():
        before=p.cmd('history-sources','recall','1')['items']
        assert [x['digest'] for x in before]==[a,b]
    # 首记录正文在序号 4 也存在，不允许搜索同文自动补上丢失的序号 0。
    with closing(p.connect(path)) as db:
        for record,seq,status in [(10,1,'committed'),(11,999,'committed'),(12,0,'failed'),(13,0,'committed')]:
            source='record-'+str(record)
            db.execute("INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status) VALUES(?,'recall',?,'fixture','recent',6,'owned',2048,512,?)",(record,source,status))
            if record!=13:db.execute("INSERT INTO compact_sources VALUES('recall',?,?,?)",(source,seq,a))
        raw=json.loads(db.execute("SELECT state FROM chats WHERE id='recall'").fetchone()[0])
        raw['messages'][0]['content']='changed after preview'
        db.execute("UPDATE chats SET state=? WHERE id='recall'",(json.dumps(raw,ensure_ascii=False),))
        db.commit()
    initial=state()
    n=len(p.calls)
    with p.host():
        preview=p.cmd('history-sources','recall','1')['items']
        assert [(x['seq'],x['digest']) for x in preview]==[(2,b)]
        for label,chat,record,keys in [
            ('changed','recall',1,[a]),('same-text-other-chat','bare',1,[a]),
            ('wrong-sequence','recall',10,[a]),('missing-position','recall',11,[a]),
            ('failed-record','recall',12,[a]),('lost-manifest','recall',13,[a]),
            ('absent-record','recall',14,[a]),('partially-stale','recall',1,[b,a]),
            ('ambiguous-one-stale','recall',2,[a]),('outside-record','recall',2,[b])]:
            flags=sum((['--reinclude',str(record),key] for key in keys),[])
            result=p.task(*flags,'followup',chat,label,label)
            assert result['state']=='failed' and len(p.calls)==n,(label,result,len(p.calls))
            assert state()==initial,label
            print('PASS',label,'failed before HTTP, both states unchanged')
        result=p.task('--reinclude','1',b,'followup','recall','still-valid','unchanged')
        assert result['state']=='completed' and len(p.calls)==n+1
        assert json.loads(p.calls[-1]['quotes'][0].split(': ',1)[1])==p.texts[1:]
        print('PASS unique unaffected digest in same record')
    after=state()
    assert after['bare']==initial['bare'] and after['recall']!=initial['recall']
    print('COLD hashes',initial,after)

with http.server.ThreadingHTTPServer(('127.0.0.1',0),p.Peer) as p.server:
    threading.Thread(target=p.server.serve_forever,daemon=True).start()
    for mode in ('cli','gui'):
        with tempfile.TemporaryDirectory() as td:
            p.base=Path(td).resolve()
            p.root=p.base/'db'
            p.gui=mode=='gui'
            print('HOST',mode)
            p.epoch=p.setup()
            check()
    p.server.shutdown()
