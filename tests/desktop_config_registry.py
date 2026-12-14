"""Isolated C configuration registry; no credentials, services or user state."""
import desktop_fixture_sqlite as fixture_sqlite
import ctypes as C
import json
import pathlib
import platform
import sqlite3
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import sys
import tempfile

lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
lib.dc_open.argtypes=[C.c_char_p];lib.dc_open.restype=C.c_void_p
lib.dc_close.argtypes=[C.c_void_p]
lib.dc_free.argtypes=[C.c_void_p]
lib.dc_workspace_request.argtypes=[C.c_void_p,C.c_char_p];lib.dc_workspace_request.restype=C.c_void_p
lib.dc_add_chat.argtypes=[C.c_void_p,C.c_char_p,C.c_char_p,C.c_char_p];lib.dc_add_chat.restype=C.c_int
lib.dc_read_view.argtypes=[C.c_char_p,C.c_char_p];lib.dc_read_view.restype=C.c_void_p
lib.dc_chats.argtypes=[C.c_void_p];lib.dc_chats.restype=C.c_void_p
def decode(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
with tempfile.TemporaryDirectory(prefix='dunlin-config-') as tmp:
 root=pathlib.Path(tmp);state=root/'private';state.mkdir(mode=0o700);work=root/'project';work.mkdir()
 db=lib.dc_open(str(state).encode());assert db
 def request(op,**kw):return decode(lib.dc_workspace_request(db,json.dumps(dict(op=op,**kw)).encode()))
 def ok(op,**kw):
  v=request(op,**kw);assert v['ok'],v;return v.get('data')
 def bad(op,**kw):
  v=request(op,**kw);assert not v['ok'],v;return v['error']
 model=dict(id='model-A',name='Fixture A',endpoint='http://127.0.0.1:8080/v1',model='fixture-A',protocolName='chat',maxOutput=4096)
 assert ok('config.list')==dict(revision=0,models=[],providers=[],connectionTests=[],modelIssues=[])
 assert bad('config.bootstrap',models=[model],providers=[])=='configuration_operation_unknown'
 assert ok('config.list')['revision']==0
 registry=ok('config.save',revision=0,models=[model],providers=[]);assert registry['revision']==1 and registry['models']==[model]
 assert bad('config.bootstrap',models=[],providers=[])=='configuration_operation_unknown'
 assert ok('config.list')==registry
 bad('config.save',revision=0,models=[],providers=[])
 for changes in [dict(endpoint='https://u:secret@example.com/v1'),dict(endpoint='https://example.com/v1?api_key=secret'),dict(endpoint='file:///etc/passwd'),dict(maxOutput=True),dict(providerID=3),dict(credentialID='../wrong'),dict(contextLimit=1024),dict(api_key='must-not-save')]:
  bad('config.save',revision=1,models=[dict(model,**changes)],providers=[])
 provider=dict(id='provider-A',name='Fixture provider',endpoint=model['endpoint'],protocolName='chat',credentialRevision=1,credentialID='credential-version-1')
 linked=dict(model,providerID='provider-A',credentialRevision=1,credentialID='credential-version-1')
 registry=ok('config.save',revision=1,models=[linked],providers=[provider]);assert registry['revision']==2
 bad('config.save',revision=2,models=[linked],providers=[])
 bad('config.save',revision=2,models=[dict(linked,credentialID='different')],providers=[provider])
 assert lib.dc_add_chat(db,b'active-chat',b'Guard fixture',str(work).encode())
 ok('chats.update',id='active-chat',field='model',value=model['id'])
 with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
  sql.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(dict(active=True,messages=[])),'active-chat'))
 bad('config.save',revision=2,models=[dict(linked,model='changed')],providers=[provider])
 bad('config.save',revision=2,models=[],providers=[provider])
 registry=ok('config.save',revision=2,models=[dict(linked,name='Renamed only')],providers=[provider]);assert registry['revision']==3
 print('PASS retired bootstrap rejection and current registry restart identity, revision CAS, strict types/URLs/budgets, provider references and active route guard')
 source=dict(base_url='https://example.com/v1',max_tokens=4096,api_key='FIXTURE_SECRET_MUST_NOT_PERSIST',models={'A':dict(model='upstream-A'),'B':dict(model='upstream-B',protocol='responses')})
 source.update(max_rounds=7,task_timeout_ms=12000,timeout_ms=4000,tool_timeout_ms=3000)
 source['models']['B'].update(max_rounds=23,task_timeout_ms=0)
 for key,value in [('max_rounds',0),('task_timeout_ms',-1),('timeout_ms',False),('tool_timeout_ms',3600001)]:
  bad('config.preview',source=json.dumps(dict(source,**{key:value})))
 plan=ok('config.preview',source=json.dumps(source));assert len(plan['models'])==2 and plan['warnings'];assert ok('config.list')==registry
 assert all(x['id']!='model-A' for x in plan['models'])
 bad('config.apply',plan=plan['plan'],confirmed=False)
 bad('config.apply',plan=plan['plan'],confirmed='true')
 updated=ok('config.apply',plan=plan['plan'],confirmed=True);assert len(updated['models'])==3 and updated['revision']==4
 for wire,limits in [('upstream-A',(7,12000,4000,3000)),('upstream-B',(23,0,4000,3000))]:
  profile=next(x for x in updated['models'] if x['model']==wire)
  mapped=ok('config.model',id=profile['id'],revision=updated['revision'])
  assert tuple(mapped[k] for k in ('max_rounds','task_timeout_ms','timeout_ms','tool_timeout_ms'))==limits
 default=ok('config.model',id=model['id'],revision=updated['revision'])
 assert not {'max_rounds','task_timeout_ms','timeout_ms','tool_timeout_ms'}.intersection(default)
 print('PASS desktop imported limit defaults, per-model overrides, persistence and strict bounds')
 bad('config.apply',plan=plan['plan'],confirmed=True)
 plan=ok('config.preview',source=json.dumps(source));registry=ok('config.save',revision=4,models=updated['models'],providers=updated['providers']);bad('config.apply',plan=plan['plan'],confirmed=True)
 plan=ok('config.preview',source=json.dumps(source))
 with fixture_sqlite.connect(state/'conversations.sqlite') as sql:sql.execute('UPDATE configuration_imports SET expires=0 WHERE id=?',(plan['plan'],))
 bad('config.apply',plan=plan['plan'],confirmed=True)
 for source in ['!!js > process.exit()',json.dumps(dict(include='other.json')),json.dumps(dict(plugins=['arbitrary-code'])),json.dumps(dict(models={'X':dict(base_url='http://localhost',model='X',unknown_field=1)})),json.dumps(dict(base_url='http://localhost',model='X',max_tokens=-1)), '{"model":"A","model":"B"}']:
  bad('config.preview',source=source)
 bad('config.preview',source='x'*1048577)
 assert not lib.dc_workspace_request(db,json.dumps(dict(op='projects.list',extra='x'*131072)).encode())
 large=dict(models={str(i):dict(base_url='http://localhost/v1',model=str(i),system_prompt='x'*60000) for i in range(3)})
 large_plan=ok('config.preview',source=json.dumps(large));assert len(large_plan['models'])==3 and len(large_plan['models'][0]['systemPrompt'])==60000
 print('PASS preview is inert, explicit typed one-use application, expiry/revision invalidation and dynamic/unsupported input refusal')
 exported=dict(format='dunlin.config',version=1,models=[linked],providers=[provider]);plan=ok('config.preview',source=json.dumps(exported));assert plan['providers'][0]['id']!='provider-A';assert 'credentialID' not in plan['providers'][0] and 'credentialID' not in plan['models'][0];assert plan['models'][0]['providerID']==plan['providers'][0]['id'];assert plan['models'][0]['credentialRevision']==0
 updated=ok('config.apply',plan=plan['plan'],confirmed=True)
 raw=json.dumps(dict(op='config.list')).encode();assert decode(lib.dc_read_view(str(state).encode(),raw))['data']==updated
 assert not decode(lib.dc_read_view(str(state).encode(),json.dumps(dict(op='config.apply',plan='invalid',confirmed=True)).encode()))['ok']
 with fixture_sqlite.connect(state/'conversations.sqlite') as sql:assert 'FIXTURE_SECRET_MUST_NOT_PERSIST' not in '\n'.join(sql.iterdump())
 lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db;assert ok('config.list')==updated
 if platform.system()=='Darwin':
  before=ok('config.list')
  state_file=state/'conversations.sqlite'
  pending=dict(active=True,status=5,messages=[],pending='owned-call',pending_arguments='{}',_dunlin_run='config-recovery',
               detail='Legacy pending command has no admission-event capability; do not infer no dispatch or replay.')
  def persist_run(status, finished, **changes):
   with fixture_sqlite.connect(state_file) as sql:
    sql.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(dict(pending,**changes)),'active-chat'))
    snapshot=json.dumps({'_public_settings':{'desktop_profile_id':'model-A'}})
    sql.execute('INSERT OR REPLACE INTO run_records(id,chat,profile,snapshot,status,finished) VALUES(?,?,?,?,?,?)',
                ('config-recovery','active-chat','fixture',snapshot,status,finished))
  def change_output():
   return request('config.save',revision=before['revision'],providers=before['providers'],
                  models=[dict(m,maxOutput=8192) if m['id']=='model-A' else m for m in before['models']])
  for status, finished, changes in [('running',None,{}),('unknown',None,{}),('failed',1,{}),
                                   ('unknown',1,dict(_dunlin_run='other-run')),
                                   ('unknown',1,dict(pending=None))]:
   persist_run(status,finished,**changes)
   assert change_output()['error']=='configuration_active_route'
   assert ok('config.list')==before
  persist_run('running',None)
  with fixture_sqlite.connect(state_file) as sql:
   raw_snapshot=json.dumps({'desktop_profile_id':'model-A','desktop_auth':'auto','desktop_credential_revision':1,
                            'desktop_provider_id':'provider-A','desktop_credential_id':'credential-version-1',
                            'base_url':linked['endpoint'],'model':linked['model'],'protocol':'chat','max_tokens':4096})
   snapshot=json.dumps({'_public_settings':json.loads(raw_snapshot),'_public_settings_raw':raw_snapshot})
   sql.execute("UPDATE run_records SET snapshot=? WHERE id='config-recovery'",(snapshot,))
  active_provider=next(p for p in before['providers'] if p['id']=='provider-A')
  inactive_models=[m for m in before['models'] if m['id']!='model-A']
  inactive_providers=[p for p in before['providers'] if p['id']!='provider-A']
  assert bad('config.save',revision=before['revision'],models=inactive_models,providers=before['providers'])=='configuration_active_route'
  assert bad('config.save',revision=before['revision'],models=inactive_models,providers=inactive_providers)=='configuration_active_route'
  credential_change=dict(credentialID='updated-credential',credentialRevision=2)
  rotated_models=[dict(m,**credential_change) if m['id']=='model-A' else m for m in before['models']]
  rotated_providers=[dict(p,**credential_change) if p['id']==active_provider['id'] else p for p in before['providers']]
  assert ok('config.list')==before
  edited_models=[dict(m,maxOutput=5120) if m['id']=='model-A' else m for m in rotated_models]
  before=ok('config.save',revision=before['revision'],models=edited_models,providers=rotated_providers)
  assert before['models']==edited_models
  with fixture_sqlite.connect(state_file) as sql:
   assert sql.execute("SELECT snapshot FROM run_records WHERE id='config-recovery'").fetchone()==(snapshot,)
  print('PASS live snapshot allows options and credential rotation while preserving the admitted route and deletion protection')
  persist_run('unknown',1)
  prior=ok('recovery.inspect',chat='active-chat')
  saved=change_output()
  assert saved['ok'],saved
  assert next(m for m in saved['data']['models'] if m['id']=='model-A')['maxOutput']==8192
  assert ok('recovery.inspect',chat='active-chat')==prior
  [chat]=decode(lib.dc_chats(db))
  assert chat['active'] and chat['lastStatus']=='unknown' and not chat['modelConfigurationLocked'],chat
  lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db
  assert ok('config.list')==saved['data']
  recovered=ok('recovery.inspect',chat='active-chat')
  assert recovered==prior,(recovered,prior)
  with fixture_sqlite.connect(state_file) as sql:
   sql.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(dict(active=True,messages=[])),'active-chat'))
  print('PASS finished unknown effect permits model parameter save across reopen; recovery unchanged and uncertain checkpoints stay guarded')
 # Provider deletion submits the remaining provider and model sets together.
 # An active checkpoint must reject the whole change.
 before=ok('config.list')
 remaining_models=[m for m in before['models'] if m.get('providerID')!='provider-A']
 remaining_providers=[p for p in before['providers'] if p['id']!='provider-A']
 bad('config.save',revision=before['revision'],models=remaining_models,providers=remaining_providers)
 assert ok('config.list')==before
 with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
  sql.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(dict(active=False,messages=[])),'active-chat'))
 after=ok('config.save',revision=before['revision'],models=remaining_models,providers=remaining_providers)
 assert after['models']==remaining_models and after['providers']==remaining_providers
 with fixture_sqlite.connect(state/'conversations.sqlite') as sql:
  assert sql.execute('SELECT count(*) FROM chats WHERE id=?',('active-chat',)).fetchone()[0]==1
 lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db;assert ok('config.list')==after
 # Individual deletion preserves all provider definitions.
 single=ok('config.save',revision=after['revision'],models=remaining_models[1:],providers=remaining_providers)
 assert single['models']==remaining_models[1:] and single['providers']==remaining_providers
 lib.dc_close(db)
 print('PASS atomic provider/model cascade, active rejection has no partial effects, retained chat, restart persistence and individual model deletion')
 print('PASS portable import creates fresh route/credential identities, original active chat preserved, read-only view and persisted data contain no supplied credential values')
