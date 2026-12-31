"""Native C read API reason projection; SQL fixtures, no SwiftUI claim."""
import ctypes as C
import json
from pathlib import Path
import sys
import tempfile
from desktop_fixture_sqlite import connect

lib=C.CDLL(str(Path(sys.argv[1]).resolve()));P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),
                         ('dc_add_chat',[P,S,S,S],C.c_int),('dc_read_view',[S,S],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
def decode(pointer):
    assert pointer
    try:return json.loads(C.string_at(pointer))
    finally:lib.dc_free(pointer)
cases=[
 ('first',7,'model_first_byte_timeout: no response bytes received','model_first_byte_timeout','尚未开始'),
 ('idle',7,'model_idle_timeout: response bytes stopped arriving','model_idle_timeout','中途停止'),
 ('hard',7,'model request timed out','model_request_timeout','显式总时限'),
 ('tool',7,'tool_timeout: execution deadline','tool_timeout','自身时限'),
 ('turn',7,'timeout','turn_timeout','整轮时限'),
 ('mcp',5,'MCP request timed out','mcp_timeout','MCP'),
 ('reserved',4,'turn_budget_reserved: increase turn limit to at least tool timeout, or use job_start','turn_budget_reserved','工具未派发'),
 ('unknown',5,'tool_timeout: effect outcome is unknown','tool_timeout','自身时限'),
 ('mcp-tool',5,'tool response timed out','mcp_timeout','MCP'),
]
observations=[]
with tempfile.TemporaryDirectory(prefix='timeout-feedback-') as scratch:
    root=Path(scratch);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir()
    store=lib.dc_open(str(state).encode());assert store
    try:
        for name,status,detail,reason,text in cases:
            assert lib.dc_add_chat(store,name.encode(),name.encode(),str(work).encode())
            unknown=status==5
            row=dict(message=0,through=0,status=status,detail=detail,run=name)
            checkpoint=dict(messages=[dict(role='user',content='Owned timeout projection')],
                            active=unknown,status=status,detail=detail,_dunlin_run=name,
                            _dunlin_turn_outcomes=[row])
            if unknown:checkpoint['pending']='owned-effect'
            raw=json.dumps(checkpoint)
            with connect(state/'conversations.sqlite') as sql:
                sql.execute('UPDATE chats SET state=? WHERE id=?',(raw,name))
                sql.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES(?,?,'fixture','{}',?)",(name,name,'unknown' if unknown else 'timeout'))
                if name=='mcp-tool':
                    sql.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,result,stage,outcome) VALUES(?,?,0,'mcp','mcp.fixture','{}','response timed out','unknown','timeout')",(name,name))
            reply=decode(lib.dc_read_view(str(state).encode(),json.dumps(dict(op='chat.outcomes',chat=name)).encode()))
            assert reply['ok'],reply
            outcome,=reply['data'];assert outcome['timeoutReason']==reason and text in outcome['text'],outcome
            if name=='hard':
                # A connection timeout has the same stored detail as a request deadline.
                assert '连接' in outcome['text'] and '达到显式总时限' not in outcome['text'],outcome
            if unknown:
                assert not outcome['canContinue'],outcome
                assert '未知' in outcome['text'] or '未确认' in outcome['text'],outcome
            if name in ('reserved','tool'):assert 'job_start' not in outcome['text'],outcome
            if name=='reserved':assert '预留时间' in outcome['text'] and '不小于工具时限' in outcome['text'],outcome
            with connect(state/'conversations.sqlite') as sql:
                assert sql.execute('SELECT state FROM chats WHERE id=?',(name,)).fetchone()[0]==raw
            observations.append(dict(case=name,status='pass',outcome=outcome,checkpointUnchanged=True))
    finally:lib.dc_close(store)
Path(sys.argv[2]).write_text(json.dumps(observations,ensure_ascii=False,indent=2)+'\n')
print('PASS native timeout projection, distinct reasons, actionable reservation advice and unchanged unknown checkpoint')
