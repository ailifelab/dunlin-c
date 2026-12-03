#!/usr/bin/env python3
"""Real C desktop read projection, durable failure and bounded record previews.
Model/SQL peers are isolated fixtures, never live credentials or auto-approval.
"""
import ctypes as C, http.server, json, pathlib, sys, tempfile, threading
import desktop_fixture_sqlite as sql_fixture

lib = C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_read_view',[S,S],P),('dc_run_with_secret',[P,S,S,S,P,S],P)]:
    fn=getattr(lib,name);fn.argtypes=args;fn.restype=result
def enc(v): return json.dumps(v).encode()
def value(p):
    assert p
    try: return json.loads(C.string_at(p))
    finally: lib.dc_free(p)
def read(op='chat.outcomes',**kw):
    return value(lib.dc_read_view(str(root).encode(),enc(dict(op=op,chat='ordinary',**kw))))
requests=[];errors=[];stage=0;scenario='failure'
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_): pass
    def do_POST(self):
        global stage
        try:
            request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(request);stage+=1
            names=[v['function']['name'] for v in request.get('tools',[])]
            if scenario=='failure' and stage==1:
                assert 'inspect_environment' in names,names
                system="\n".join(m['content'] for m in request['messages'] if m['role']=='system')
                assert "reuse the existing program" in system, "Desktop did not send environment reuse guidance"
                inventory, = (v['function'] for v in request['tools'] if v['function']['name']=='inspect_environment')
                assert "a different PATH" in inventory['description']
                message=dict(role='assistant',content='I will check the available programs.',tool_calls=[dict(id='inventory',type='function',function=dict(name='inspect_environment',arguments='{"programs":["sh","dunlin-fixture-missing"]}'))])
            elif scenario=='failure':
                results=[m for m in request['messages'] if m['role']=='tool'];assert results
                observed=json.loads(results[-1]['content']);assert observed['programs'][0]['available'] and not observed['programs'][1]['available'],observed
                self.close_connection=True;return
            else: message=dict(role='assistant',content='A new answer, without replaying the previous observation.')
            body=enc(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if message.get('tool_calls') else 'stop')]))
            self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
        except BaseException as e: errors.append(repr(e));self.close_connection=True
server=http.server.HTTPServer(('127.0.0.1',0),Model);thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-turn-feedback-') as tmp:
        root=pathlib.Path(tmp);root.chmod(0o700);work=root/'work';work.mkdir();db=lib.dc_open(str(root).encode());assert db
        assert lib.dc_add_chat(db,b'ordinary',b'Ordinary task',str(work).encode())
        config=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='fixture',stream=False,max_tokens=512,desktop_tools='readOnly')
        def run(text): return value(lib.dc_run_with_secret(db,b'ordinary',enc(config),text.encode(),None,b''))
        result=run('Tell me which requested programs are available.');assert result['status']=='failed',result;assert not errors,errors
        rows=read()['data'];assert len(rows)==1 and rows[0]['canContinue'],rows
        assert '\u672c\u8f6e' in rows[0]['text'] and 'TLS transfer failed' not in rows[0]['text'],rows
        messages=read('chat.messages')['data'];assert messages[-1]['role']=='tool' and not any(m['role']=='assistant' and 'system' in m['content'].lower() for m in messages)
        with sql_fixture.connect(root/'conversations.sqlite') as sql:
            state=json.loads(sql.execute("SELECT state FROM chats WHERE id='ordinary'").fetchone()[0]);before=state['messages'];run_id=state['_dunlin_run']
        assert read(through=0)['data']==[]
        for bound in [-1,True,'1',None,2**63]: assert not read(through=bound)['ok'],bound
        assert not value(lib.dc_read_view(str(root).encode(),enc(dict(op='chat.outcomes',chat='ordinary\0other'))))['ok']
        lib.dc_close(db);db=lib.dc_open(str(root).encode());assert read()['data']==rows
        scenario='success';stage=0;assert run('A separate simple question.')['status']=='completed'
        assert read()['data'][0]['text']==rows[0]['text'] and not read()['data'][0]['canContinue']
        with sql_fixture.connect(root/'conversations.sqlite') as sql:
            now=json.loads(sql.execute("SELECT state FROM chats WHERE id='ordinary'").fetchone()[0]);assert now['messages'][:len(before)]==before
        print('PASS actual C inventory round trip without approval, failed model request, durable human system outcome, unchanged canonical messages, restart/prefix/new-turn isolation')
        # SQL fixtures retain genuinely incomplete arguments preview, not widened
        # limits or regenerated expected data. Full source feeds the summary.
        arguments=json.dumps(dict(command='echo "'+('fixture '*80)+'"; printf result'))
        with sql_fixture.connect(root/'conversations.sqlite') as sql:
            sql.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,result,result_sequence,stage,outcome) VALUES('ordinary',?,1,'long','shell',?,'no new privileges',2,'committed','completed')",(run_id,arguments))
        listed=read('tools.list');items=listed.get('data',listed).get('items',[]);row=next(r for r in items if r['callID']=='long')
        assert row['argumentsPreview'] and len(row['arguments'].encode())<=203,row
        try: json.loads(row['arguments'])
        except json.JSONDecodeError: pass
        else: raise AssertionError('fixture must reproduce truncated invalid JSON')
        assert row['actionSummary'] and '\\"' not in row['actionSummary'] and not row['actionSummary'].startswith('{'),row
        # Persisted unknown host status must not clear the active checkpoint or
        # offer replay, even when there is no paired tool message yet.
        unknown=dict(messages=[dict(role='user',content='Unknown effect')],active=True,status=5,_dunlin_run='unknown-run',pending=dict(id='pending'))
        with sql_fixture.connect(root/'conversations.sqlite') as sql:
            sql.execute("UPDATE chats SET state=? WHERE id='ordinary'",(json.dumps(unknown),))
            sql.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES('unknown-run','ordinary','fixture','{}','unknown')")
        rows=read()['data'];assert len(rows)==1 and rows[0]['status']==5 and not rows[0]['canContinue'],rows
        with sql_fixture.connect(root/'conversations.sqlite') as sql:
            assert json.loads(sql.execute("SELECT state FROM chats WHERE id='ordinary'").fetchone()[0])==unknown
            sql.execute("UPDATE chats SET state='invalid-json' WHERE id='ordinary'")
        assert not read()['ok'];lib.dc_close(db)
        print('PASS long preview remains bounded while summary uses full arguments; unknown effect remains active/non-replayable; corrupt state is rejected')
finally: server.shutdown();server.server_close();thread.join(3)
