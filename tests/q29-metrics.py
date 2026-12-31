"""只统计隔离测试的请求和执行次数，不导出用户聊天或凭据。"""
import sqlite3,json
from pathlib import Path
root=Path.home()/'Library/Application Support/Dunlin C'
def db(name):
    return sqlite3.connect((root/(name+".sqlite")).as_uri()+"?mode=ro",uri=True)
with db('conversations') as chats,db('trajectory') as traces:
    for label in ['deepseek-5cef4d79','kimi-3473aaf2']:
        [(chat,)]=chats.execute('select distinct chat from tool_records where instr(arguments,?)>0',(label,)).fetchall()
        rows=chats.execute("select started,finished,status,json_extract(snapshot,'$._context_policy.selectedLimit'),json_extract(snapshot,'$._context_policy.threshold') from run_records where chat=? order by started",(chat,)).fetchall()
        print(label, 'runs',len(rows))
        for start,end,status,window,threshold in rows:
            segments=traces.execute('select id from segments where started between ? and ?',(start*1000-1000,(end+1)*1000)).fetchall()
            ids=[s for s, in segments if abs(traces.execute('select started from segments where id=?',(s,)).fetchone()[0]-start*1000)<1000]
            if len(ids)!=1:continue
            events=traces.execute("select kind,body from events where segment=? and kind in ('model.metrics','context.local_candidate','context.compacted','tool.start','context.model.end')",(ids[0],)).fetchall()
            print(status,window,threshold,'max input',max([0]+[json.loads(b).get('input_tokens',0) for k,b in events if k=='model.metrics']),'tools',sum(k=='tool.start' for k,b in events),'compact',sum(k=='context.compacted' for k,b in events),'local candidate',sum(k=='context.local_candidate' for k,b in events))
