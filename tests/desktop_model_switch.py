#!/usr/bin/env python3
"""C model route review/apply; deterministic owned HTTP/file fixtures only."""
import desktop_fixture_sqlite as fixture_sqlite
import ctypes as C,hashlib,http.server,json,pathlib,sqlite3,sys,tempfile,threading
from contextlib import closing
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_read_view',[S,S],P),('dc_messages',[P,S],P),('dc_run_with_secret',[P,S,S,S,P,S],P)]:
 f=getattr(lib,name);f.argtypes=args;f.restype=result
def enc(v):return json.dumps(v,ensure_ascii=False).encode()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
EV=C.CFUNCTYPE(None,P,S,S);AP=C.CFUNCTYPE(C.c_int,P,S,S);CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
approvals=[];requests=[];errors=[]
@EV
def event(*_):pass
@AP
def approve(_,name,raw):
 try:
  args=json.loads(raw);assert name==b'write_file' and args==dict(path='greeting.txt',text='Actual switch fixture effect',expected_sha256='new');approvals.append((name,raw));return 1
 except BaseException as e:errors.append(repr(e));return 0
@CA
def cancelled(_):return 0
hooks=Hooks(None,event,approve,cancelled)
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(request)
   if self.path.endswith('/responses'):reply=dict(id='owned',status='completed',output=[dict(id='answer',type='message',role='assistant',status='completed',content=[dict(type='output_text',text='Continued original file context.',annotations=[])])])
   else:
    messages=request['messages'];last_user=max(i for i,m in enumerate(messages) if m['role']=='user');tail=messages[last_user+1:];calls=[]
    if not tail:calls=[dict(id='write',type='function',function=dict(name='write_file',arguments=json.dumps(dict(path='greeting.txt',text='Actual switch fixture effect',expected_sha256='new'))))]
    elif len([m for m in tail if m['role']=='tool'])==1:calls=[dict(id='read',type='function',function=dict(name='read_file',arguments='{"path":"greeting.txt"}'))]
    message=dict(role='assistant',content=None,tool_calls=calls) if calls else dict(role='assistant',content='Actual source retained.')
    reply=dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if calls else 'stop')])
   body=enc(reply);self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
  except BaseException as e:errors.append(repr(e))


def verify_atomic_thinking_control(root, endpoint):
    """Exercise the same transaction used to confirm a model and effort."""
    state = root / 'atomic-options'
    state.mkdir(mode=0o700)
    database = state / 'conversations.sqlite'
    db = lib.dc_open(str(state).encode())
    assert db

    def request(op, **fields):
        return value(lib.dc_workspace_request(db, enc(dict(op=op, **fields))))

    def success(op, **fields):
        reply = request(op, **fields)
        assert reply['ok'], reply
        return reply.get('data')

    def review(control, revision, target='reasoned'):
        return request('chats.model.preview', chat='atomic-chat', target=target,
                       revision=revision, thinkingControl=control)

    def confirm(plan, **changes):
        fields = dict(chat=plan['chat'], target=plan['targetID'],
                      revision=plan['configRevision'], currentID=plan['currentID'],
                      historyHash=plan['historyHash'], pendingID=plan.get('pendingID', ''),
                      currentImagePolicy=plan.get('currentImagePolicy', 'images'),
                      imagePolicy=plan.get('imagePolicy', 'images'),
                      thinkingControl=plan['thinkingControl'])
        fields.update(changes)
        return request('chats.model.apply', **fields)

    def persisted():
        with fixture_sqlite.connect(database) as sql:
            stored = sql.execute('SELECT revision, models, providers FROM configuration_registry').fetchall()
            visibility = sql.execute('SELECT model, visible FROM configuration_model_visibility ORDER BY model').fetchall()
            chat = sql.execute("SELECT state FROM chats WHERE id='atomic-chat'").fetchone()
            policy = sql.execute("SELECT 1 FROM sqlite_master WHERE name='chat_attachment_policy'").fetchone()
            if policy:
                policy = sql.execute("SELECT images FROM chat_attachment_policy WHERE chat='atomic-chat'").fetchone()
        return stored, visibility, chat, policy, success('chats.metadata', id='atomic-chat')

    try:
        source = dict(id='source', name='Source Chat', endpoint=endpoint, model='source-model',
                      protocolName='chat', maxOutput=256, authentication='none',
                      thinkingToggleSupported=True, enableThinking=True, chatVisible=False)
        target = dict(id='reasoned', name='Target Responses', endpoint=endpoint, model='reasoned-model',
                      protocolName='responses', maxOutput=256, authentication='none',
                      reasoningCapabilities=['levels'], reasoningEffort='low', chatVisible=True)
        registry = success('config.save', revision=0, models=[source, target], providers=[])
        assert lib.dc_add_chat(db, b'atomic-chat', b'Atomic fixture', b'')
        success('chats.update', id='atomic-chat', field='model', value='source')
        success('chats.update', id='atomic-chat', field='draft', value='Retain my draft')
        before = persisted()
        count = len(requests)
        result = review('high', registry['revision'])
        assert result['ok'], result
        plan = result['data']
        assert plan.get('thinkingControl') == 'high', ('review dropped staged thinking change', result)
        assert 'configuration' not in plan and persisted() == before and len(requests) == count
        for invalid in (None, 'unknown-control', 'thinking-on', 'ultra', True):
            assert review(invalid, registry['revision'])['error'] == 'model_switch_options_invalid', invalid
            assert confirm(plan, thinkingControl=invalid)['error'] == 'model_switch_options_invalid', invalid
            assert persisted() == before
        assert len(requests) == count
        print('PASS staged effort preview/cancel and unsupported choices leave settings, chat and inference untouched')

        registry = success('config.save', revision=registry['revision'],
                           models=[dict(source, name='Renamed Source'), target], providers=[])
        before = persisted()
        assert confirm(plan)['error'] == 'model_switch_configuration_changed'
        assert persisted() == before
        plan = review('high', registry['revision'])['data']

        with fixture_sqlite.connect(database) as sql:
            sql.execute("UPDATE chats SET state=? WHERE id='atomic-chat'",
                        (json.dumps(dict(version=1, rounds=0, active=True, messages=[])),))
        active = persisted()
        assert confirm(plan)['error'] == 'model_switch_active_checkpoint'
        assert persisted() == active
        with fixture_sqlite.connect(database) as sql:
            sql.execute("UPDATE chats SET state=NULL WHERE id='atomic-chat'")

        assert lib.dc_add_chat(db, b'active-other', b'Active target', b'')
        success('chats.update', id='active-other', field='model', value='reasoned')
        with fixture_sqlite.connect(database) as sql:
            sql.execute("UPDATE chat_properties SET active=1 WHERE chat='active-other'")
        assert confirm(plan)['error'] == 'model_switch_options_active'
        assert persisted() == before
        with fixture_sqlite.connect(database) as sql:
            sql.execute("UPDATE chat_properties SET active=0 WHERE chat='active-other'")
        print('PASS stale revision, active source and active target reject without partial effects')

        with fixture_sqlite.connect(database) as sql:
            sql.execute(f"""
              CREATE TRIGGER reject_atomic_route BEFORE UPDATE OF model ON chat_properties
              WHEN NEW.chat='atomic-chat'
                AND (SELECT revision FROM configuration_registry)={registry['revision'] + 1}
              BEGIN SELECT RAISE(ABORT,'owned failure after registry publish'); END
            """)
        assert confirm(plan)['error'] == 'model_switch_storage_error'
        assert persisted() == before
        with fixture_sqlite.connect(database) as sql:
            sql.execute('DROP TRIGGER reject_atomic_route')
            sql.execute("""
              CREATE TRIGGER reject_atomic_registry BEFORE UPDATE ON configuration_registry
              BEGIN SELECT RAISE(ABORT,'owned registry failure'); END
            """)
        assert confirm(plan)['error'] == 'model_switch_storage_error'
        assert persisted() == before
        with fixture_sqlite.connect(database) as sql:
            sql.execute('DROP TRIGGER reject_atomic_registry')
        print('PASS registry failure and later route failure roll back both writes')

        applied = confirm(plan)
        assert applied['ok'], applied
        assert applied['data']['thinkingControl'] == 'high'
        committed = applied['data']['configuration']
        assert committed == success('config.list')
        assert committed['revision'] == registry['revision'] + 1
        assert committed['providers'] == registry['providers']
        assert committed['models'] == [registry['models'][0], dict(target, reasoningEffort='high')]
        assert success('chats.metadata', id='atomic-chat') == dict(model='reasoned', draft='Retain my draft')
        assert not confirm(plan)['ok'] and success('config.list') == committed
        assert len(requests) == count

        lib.dc_close(db)
        db = None
        db = lib.dc_open(str(state).encode())
        assert db
        assert success('config.list') == committed
        assert success('chats.metadata', id='atomic-chat')['model'] == 'reasoned'
        config = success('config.model', id='reasoned', revision=committed['revision'])
        config['stream'] = False
        answer = value(lib.dc_run_with_secret(db, b'atomic-chat', enc(config),
                                              b'Confirm the saved effort', None, b''))
        assert answer['status'] == 'completed', answer
        assert len(requests) == count + 1 and requests[-1]['reasoning']['effort'] == 'high'

        off = review('thinking-off', committed['revision'], target='source')['data']
        disabled = confirm(off)
        assert disabled['ok'], disabled
        committed = disabled['data']['configuration']
        assert committed['models'][0]['enableThinking'] is False
        assert 'reasoningEffort' not in committed['models'][0]
        assert success('chats.metadata', id='atomic-chat')['model'] == 'source'

        same_effort = review('high', committed['revision'])['data']
        returned = confirm(same_effort)
        assert returned['ok'] and 'configuration' not in returned['data'], returned
        assert success('config.list') == committed
        assert success('chats.metadata', id='atomic-chat')['model'] == 'reasoned'

        default = review('default', committed['revision'], target='source')['data']
        reset = confirm(default)
        assert reset['ok'], reset
        reset_registry = reset['data']['configuration']
        assert reset_registry['revision'] == committed['revision'] + 1
        assert 'enableThinking' not in reset_registry['models'][0]
        assert 'reasoningEffort' not in reset_registry['models'][0]
        print('PASS confirmation advances one revision atomically, survives reopen, sends the chosen effort, and preserves no-op and default behavior')
    finally:
        if db:
            lib.dc_close(db)


def verify_long_checkpoint(root, model, second):
    lib.dc_bind_identity.argtypes, lib.dc_bind_identity.restype = [P, S], C.c_int
    lib.dc_transcript_restore.argtypes, lib.dc_transcript_restore.restype = [P, S, S, S], C.c_int
    state = root / "long-restore"
    state.mkdir(mode=0o700)
    store = lib.dc_open(bytes(state))
    assert store and lib.dc_bind_identity(store, b"fixture")
    chat = "long-restored"
    limit = 8 * 1024 * 1024
    try:
        def request(op, **fields):
            return value(lib.dc_workspace_request(store, enc(dict(op=op, **fields))))

        def success(op, **fields):
            result = request(op, **fields)
            assert result["ok"], result
            return result.get("data")

        registry = success("config.save", revision=0, models=[model, second], providers=[])
        messages = [dict(role=("user", "assistant")[i % 2], content=f"Original {i}\n" + "x" * 900_000)
                    for i in range(6)]
        assert lib.dc_transcript_restore(store, chat.encode(), b"fixture", enc(dict(title=chat, messages=messages)))
        success("chats.update", id=chat, field="model", value=model["id"])
        success("chats.update", id=chat, field="draft", value="Unsent long-chat draft")
        file = state / "pending.txt"
        file.write_text("Exact queued attachment bytes")
        success("attachments.queueFile", chat=chat, path=str(file), format="text")
        queued = success("attachments.pendingList", chat=chat)
        count = len(requests)

        def preview():
            return request("chats.model.preview", chat=chat, target=second["id"], revision=registry["revision"])

        def confirm(plan):
            return request("chats.model.apply", chat=chat, target=plan["targetID"], revision=plan["configRevision"],
                           currentID=plan["currentID"], historyHash=plan["historyHash"],
                           pendingID=plan["pendingID"], currentImagePolicy=plan["currentImagePolicy"],
                           imagePolicy=plan["imagePolicy"])

        with closing(fixture_sqlite.connect(state / "conversations.sqlite")) as sql:
            sql.create_function("dunlin_attachment_writer_v1", 0, lambda: 1)

            def raw():
                return sql.execute("SELECT state FROM chats WHERE id=?", (chat,)).fetchone()[0]

            def replace(checkpoint):
                with sql:
                    sql.execute("UPDATE chats SET state=? WHERE id=?", (checkpoint, chat))

            original = raw()
            assert 4 * 1024 * 1024 < len(original.encode()) < limit
            result = preview()
            assert result["ok"], (len(original.encode()), result)
            plan = result["data"]
            assert plan["canSwitch"] and plan["messageCount"] == 6 and plan["contextFit"] == "requires_compaction", plan
            assert plan["historyHash"] == hashlib.sha256(original.encode()).hexdigest()
            assert success("chats.metadata", id=chat) == dict(model=model["id"], draft="Unsent long-chat draft")
            boundary = original.ljust(limit)
            replace(boundary)
            assert preview()["ok"]
            assert confirm(plan)["error"] == "model_switch_history_changed"
            for altered, error in (
                (boundary + " ", "model_switch_history_invalid"),
                (original + "\0", "model_switch_history_invalid"),
                (original[:-1], "model_switch_history_invalid"),
                (original.replace('"active":false', '"active":true', 1), "model_switch_active_checkpoint"),
                (original[:-1] + ',"pending":{}}', "model_switch_active_checkpoint"),
            ):
                replace(altered)
                assert preview() == dict(ok=False, error=error)
                assert confirm(plan) == dict(ok=False, error=error)
                assert raw() == altered
                assert success("chats.metadata", id=chat)["model"] == model["id"]
            replace(original)
            assert confirm(plan)["ok"]
            assert raw() == original
        assert success("chats.metadata", id=chat) == dict(model=second["id"], draft="Unsent long-chat draft")
        assert success("attachments.pendingList", chat=chat) == queued
        assert len(requests) == count
        print("PASS restored >4 MiB and exact 8 MiB model review, bounded negatives, original history/draft/queue, no model dispatch")
    finally:
        lib.dc_close(store)


server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Model);worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
try:
 with tempfile.TemporaryDirectory(prefix='dunlin-model-switch-') as tmp:
  root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir();db=lib.dc_open(str(state).encode());assert db
  def req(op,**kw):return value(lib.dc_workspace_request(db,enc(dict(op=op,**kw))))
  def ok(op,**kw):
   r=req(op,**kw);assert r['ok'],r;return r.get('data')
  def read(op,**kw):return value(lib.dc_read_view(str(state).encode(),enc(dict(op=op,**kw))))
  model=dict(id='a',name='First model',endpoint=f'http://127.0.0.1:{server.server_port}/v1',model='fixture-a',protocolName='chat',maxOutput=256,authentication='none',contextLimit=8192)
  second=dict(model,id='b',name='Second model',protocolName='responses',model='fixture-b');registry=ok('config.save',revision=0,models=[model,second],providers=[])
  ok('projects.create',id='project',name='Fixture project',path=str(work),instructions='',model='a',policy='ask',context=[])
  assert lib.dc_add_chat(db,b'chat',b'Actual conversation',str(work).encode());ok('chats.update',id='chat',field='model',value='a');ok('chats.update',id='chat',field='draft',value='Keep my unsent draft')
  def preview(target='b',chat='chat',revision=None):return req('chats.model.preview',chat=chat,target=target,revision=registry['revision'] if revision is None else revision)
  def apply(plan,**kw):return req('chats.model.apply',**dict(dict(chat=plan['chat'],target=plan['targetID'],revision=plan['configRevision'],currentID=plan['currentID'],historyHash=plan['historyHash']),**kw))
  first=preview();assert first['ok'],('missing C model-switch review',first);assert first['data']['messageCount']==0 and first['data']['canSwitch']
  # Config mapping deliberately grants no tools; the native host explicitly
  # requests ask for this bounded file-effect fixture. Project policy cannot
  # override the mapper's noTools restriction.
  config=ok('config.model',id='a',revision=registry['revision']);config['stream']=False;config['desktop_tools']='ask'
  # 本场景明确测试兼容文件工具的历史回执；默认收敛面不提供 write_file。
  if sys.platform=='darwin':config['desktop_file_profile']='dsh-rc3'
  result=value(lib.dc_run_with_secret(db,b'chat',enc(config),b'Create and verify the owned greeting file',C.byref(hooks),b''));assert result['status']=='completed',(result,errors);assert not errors and len(approvals)==1
  original=(work/'greeting.txt').read_bytes();assert original==b'Actual switch fixture effect';rows=value(lib.dc_messages(db,b'chat'));assert all(m.get('modelName')=='fixture-a' for m in rows if m['role']=='assistant')
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:source=sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]
  before_requests=len(requests);plan=preview()['data'];assert plan['messageCount']==6 and plan['toolResults']==2 and plan['fileReceipts']==1 and plan['contextKnown'] and plan['contextSelected']>0 and plan['canSwitch'] and plan['imageCount']==0,plan
  assert plan['currentID']=='a' and plan['targetID']=='b' and plan['historyHash']==hashlib.sha256(source.encode()).hexdigest() and plan['contextFit']=='within_history_estimate' and 0<plan['historyEstimateTokens']<plan['inputBudget'] and plan['estimateKind']=='portable-history-heuristic-tokens'
  assert read('chats.model.preview',chat='chat',target='b',revision=registry['revision'])['data']==plan
  assert not read('chats.model.apply',chat='chat',target='b',revision=registry['revision'],currentID='a',historyHash=plan['historyHash'])['ok']
  assert len(requests)==before_requests and ok('chats.metadata',id='chat')['model']=='a' # preview/cancel is inert
  result=apply(plan);assert result['ok'],result
  assert ok('chats.metadata',id='chat')==dict(draft='Keep my unsent draft',model='b');assert value(lib.dc_messages(db,b'chat'))==rows
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:assert sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]==source
  assert len(requests)==before_requests and (work/'greeting.txt').read_bytes()==original and len(approvals)==1
  assert apply(plan)['error']=='model_switch_history_changed'
  config=ok('config.model',id='b',revision=registry['revision']);config['stream']=False
  result=value(lib.dc_run_with_secret(db,b'chat',enc(config),b'Continue with the retained history',C.byref(hooks),b''));assert result['status']=='completed',result
  assert 'Create and verify the owned greeting file' in json.dumps(requests[-1]) and 'Actual switch fixture effect' in json.dumps(requests[-1]);assert len(approvals)==1 and (work/'greeting.txt').read_bytes()==original
  assert value(lib.dc_messages(db,b'chat'))[:len(rows)]==rows and value(lib.dc_messages(db,b'chat'))[-1]['modelName']=='fixture-b'
  print('PASS exact review counts after real fixture file/read effects; inert preview/cancel, read-only query, atomic preferred-route apply, unchanged checkpoint/draft/receipts/tools and actual next-protocol history')
  plan=preview(target='a')['data'];registry=ok('config.save',revision=registry['revision'],models=[model,dict(second,name='Renamed second')],providers=[]);assert apply(plan)['error']=='model_switch_configuration_changed'
  plan=preview(target='a')['data']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   saved=sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0];changed=json.loads(saved);changed['detail']='Owned changed settlement';sql.execute("UPDATE chats SET state=? WHERE id='chat'",(json.dumps(changed),))
  assert apply(plan)['error']=='model_switch_history_changed';assert ok('chats.metadata',id='chat')['model']=='b'
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='chat'",(saved,))
  plan=preview(target='a')['data'];ok('chats.update',id='chat',field='model',value='other-ui-choice');assert apply(plan)['error']=='model_switch_history_changed';ok('chats.update',id='chat',field='model',value='b')
  ok('chats.update',id='chat',field='model',value='legacy route alias')
  legacy=preview(target='a')['data'];assert legacy['currentID']=='legacy route alias' and apply(legacy)['ok'];ok('chats.update',id='chat',field='model',value='b')
  print('PASS stale registry revision, canonical settlement and another preferred selection reject without changing source or executing anything')
  # Native adapters put encrypted/signed continuation data inside this capsule,
  # not in the top-level text fields. It is not a zero-cost text-only history.
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   capsule=json.loads(saved);capsule['messages'][1]['_dunlin_provider']={'version':1,'protocol':'responses','reasoning':{'encrypted_content':'owned-opaque-fixture'}}
   opaque=json.dumps(capsule);sql.execute("UPDATE chats SET state=? WHERE id='chat'",(opaque,))
  seen=len(requests);opaque_plan=preview(target='a')['data']
  assert opaque_plan['estimateKind']=='unmeasured' and opaque_plan['contextFit']=='unmeasured' and 'historyEstimateTokens' not in opaque_plan
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
   assert sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]==opaque
   sql.execute("UPDATE chats SET state=? WHERE id='chat'",(saved,))
  assert len(requests)==seen
  print('PASS nested provider-private capsule stays unmeasured without changing canonical state or dispatching')
  for altered,expected in [(dict(json.loads(saved),active=True),'model_switch_active_checkpoint'),(dict(json.loads(saved),pending={}), 'model_switch_active_checkpoint'),(dict(json.loads(saved),messages={}), 'model_switch_history_invalid'),(dict(json.loads(saved),active=None),'model_switch_history_invalid'),(dict(json.loads(saved),version=999),'model_switch_history_invalid')]:
   with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='chat'",(json.dumps(altered),))
   assert preview(target='a')['error']==expected
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='chat'",('broken source',))
  assert preview(target='a')['error']=='model_switch_history_invalid'
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='chat'",(saved,))
  for bad in [-1,True,'1',1.0,2**63]:assert not preview(revision=bad)['ok']
  assert not req('chats.model.preview',chat='chat\x00other',target='a',revision=registry['revision'])['ok'];assert preview(target='missing')['error']=='model_switch_model_missing'
  plan=preview(target='a')['data']
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("CREATE TRIGGER reject_route BEFORE UPDATE OF model ON chat_properties WHEN NEW.chat='chat' BEGIN SELECT RAISE(ABORT,'owned route publication failure');END")
  assert apply(plan)['error']=='model_switch_storage_error';assert ok('chats.metadata',id='chat')['model']=='b'
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute('DROP TRIGGER reject_route');assert sql.execute("SELECT state FROM chats WHERE id='chat'").fetchone()[0]==saved
  print('PASS active/unknown/corrupt/future-format/type guards, exact IDs and failed publication rollback')
  assert lib.dc_add_chat(db,b'image',b'Image history',str(work).encode());image_state=dict(version=1,rounds=0,active=False,messages=[dict(role='user',content=[dict(type='text',text='Original image prompt'),dict(type='image_url',image_url=dict(url='data:image/png;base64,fixture-only'))])])
  with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute("UPDATE chats SET state=? WHERE id='image'",(json.dumps(image_state),))
  plan=preview(target='a',chat='image')['data'];assert not plan['canSwitch'] and plan['reason']=='model_switch_image_capability_unconfirmed' and plan['imageCount']==1;assert apply(plan)['error']==plan['reason']
  model=dict(model,inputModalities=['text','image']);registry=ok('config.save',revision=registry['revision'],models=[model,second],providers=[])
  plan=preview(target='a',chat='image')['data'];assert plan['canSwitch'] and apply(plan)['ok']
  assert plan['estimateKind']=='unmeasured' and plan['contextFit']=='unmeasured' and 'historyEstimateTokens' not in plan
  for protocol in ['responses','anthropic','ollama','gemini']:
   vision=dict(second,id=protocol,protocolName=protocol,inputModalities=['text','image'])
   registry=ok('config.save',revision=registry['revision'],models=[model,second,vision],providers=[])
   plan=preview(target=protocol,chat='image')['data'];assert plan['canSwitch'] and plan['imageCount']==1 and apply(plan)['ok']
  small=dict(model,id='small',contextLimit=1024,contextBudget=1024,maxOutput=128,contextReserve=128)
  unknown={k:v for k,v in model.items() if k not in ('contextLimit','contextBudget')};unknown['id']='unmeasured'
  registry=ok('config.save',revision=registry['revision'],models=[model,second,small,unknown],providers=[])
  assert lib.dc_add_chat(db,b'long',b'Long',str(work).encode())
  long_cfg=ok('config.model',id='b',revision=registry['revision']);long_cfg['stream']=False
  assert value(lib.dc_run_with_secret(db,b'long',enc(long_cfg),('已确认原文'*300).encode(),None,b''))['status']=='completed'
  seen=len(requests);before=value(lib.dc_messages(db,b'long'))
  small_plan=preview(target='small',chat='long')['data']
  # Byte storage exceeds the token budget, but this Responses history contains
  # a native capsule. It must stay unmeasured, not imply a zero capsule cost.
  # The plain-text Chinese/ASCII comparison is in desktop_model_switch_meter.py.
  assert small_plan['historyBytes']>=len(('已确认原文'*300).encode())>small_plan['inputBudget']==768
  assert small_plan['contextFit']=='unmeasured' and small_plan['estimateKind']=='unmeasured' and 'historyEstimateTokens' not in small_plan
  assert preview(target='unmeasured',chat='long')['data']['contextFit']=='unmeasured'
  assert len(requests)==seen and value(lib.dc_messages(db,b'long'))==before
  print('PASS native Responses capsule and unknown capacity stay unmeasured independently of UTF-8 storage; preview preserves original')
  assert not errors;lib.dc_close(db)
  print('PASS image history requires explicit supported model/protocol capability; canonical image is never silently dropped (image fixtures do not claim actual decoding/vision)')
  verify_atomic_thinking_control(root,model['endpoint'])
  verify_long_checkpoint(root,model,second)
finally:server.shutdown();server.server_close();worker.join(2)
