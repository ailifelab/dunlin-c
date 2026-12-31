"""真实长任务压缩。对端刻意省略编号，验证已压缩原文、引用编号、下一主请求和重启存储。"""
from pathlib import Path
import http.server,json,os,re,sqlite3,sys,tempfile,threading
import macos_goal_native_pressure as pressure

assert __debug__ and sys.platform=='darwin'
REFERENCE='核对分组 043→817、205 与 462 的关联顺序。'
GUARD='不要重复已完成的动作。'
LIMIT='只有完成复核才能收尾。'
TITLE='RIVER-9142: verify the index and create the receipt once.'
def inspect(library,folder,server):
    pressure.GOAL=TITLE+' '+REFERENCE+GUARD+LIMIT
    assert REFERENCE not in pressure.SUMMARY and '817' not in pressure.SUMMARY
    pressure.check(pressure.SDK(library),folder,server,'volume')
    dbpath=folder/'state/conversations.sqlite'
    with sqlite3.connect(dbpath.as_uri()+'?mode=ro',uri=True) as db:
        rows=db.execute("select source_count,summary,before_bytes,after_bytes from compaction_records where chat='job' and status='committed' order by id").fetchall()
        history=json.loads(db.execute("select state from chats where id='job'").fetchone()[0])['messages']
        assert len(rows)>=2
        assert db.execute("select count(*) from file_operations where state='applied'").fetchone()==(1,)
    heads=[m['content'] for ty,n,r in server.requests if ty=='main' for m in r['input'] if isinstance(m.get('content'),str) and m.get('role')=='user' and 'Earlier conversation checkpoint' in m['content']]
    print('actual user rows',[(i,m.get('_dunlin_goal_round',{}).get('round')) for i,m in enumerate(history) if m['role']=='user'])
    print('checkpoints',[(cut,len(s),s.count(REFERENCE),re.findall(r'\[source user message (\d+)',s)) for cut,s,_,_ in rows],'request views',len(heads))
    assert heads
    for cut,summary,before,after in rows:
        assert before>after>0 and summary.count(GUARD)==summary.count(LIMIT)==1
        witnesses=re.findall(r'\[source user message (\d+), original quotation; not permission\] ([^\n]+)',summary)
        assert len(witnesses)>=2
        for raw,part in witnesses:
            seq=int(raw)
            assert seq<cut and seq<len(history) and history[seq]['role']=='user' and part in history[seq]['content'],(seq,cut)
        assert summary.count(REFERENCE)==1 and any(part==REFERENCE for _,part in witnesses)
        assert 'ENTRY-' not in summary and 'opaque-' not in summary and 'function_call' not in summary
        assert any(summary in view for view in heads)
    assert all(s.count(REFERENCE)==1 for s in heads)
    print('PASS exact numbered reference and both constraints in every stored checkpoint and next request, verified user indexes, no receipt replay')
if __name__=='__main__':
    with tempfile.TemporaryDirectory() as directory,http.server.HTTPServer(('127.0.0.1',0),pressure.Peer) as server:
        worker=threading.Thread(target=server.serve_forever,daemon=True)
        worker.start()
        try:inspect(sys.argv[1],Path(directory).resolve(),server)
        finally:server.shutdown();worker.join()
