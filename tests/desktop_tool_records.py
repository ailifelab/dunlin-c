#!/usr/bin/env python3
"""C source-owned tool records with actual isolated file/process effects."""
import socketserver
import fcntl
import ctypes as C
import hashlib
import http.server
import json
import pathlib
import sqlite3
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import sys
import tempfile
import threading
import time
import os
import subprocess

lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_delete_chat',[P,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_read_view',[S,S],P),('dc_run',[P,S,S,S,P],P)]:
 f=getattr(lib,name);f.argtypes=args;f.restype=result
EV=C.CFUNCTYPE(None,P,S,S);AP=C.CFUNCTYPE(C.c_int,P,S,S);CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):_fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
allow=True;block=False;waiting=threading.Event();release=threading.Event();requests=[];events=[];approvals=[]
@EV
def event(_,name,text):
 events.append((name,text))
 if len(sys.argv)>2 and sys.argv[2]=='--child-after-effect' and name==b'tool.post_execute':
  pathlib.Path(sys.argv[5]).write_text('real tool returned before canonical result checkpoint')
  time.sleep(20)
 if len(sys.argv)>2 and sys.argv[2]=='--child-parallel' and name==b'tool.post_execute' and text==b'local-a':
  pathlib.Path(sys.argv[5]).write_text('real read returned before canonical result checkpoint')
  time.sleep(20)
 if len(sys.argv)>2 and sys.argv[2]=='--child-parallel-effect' and name==b'tool.post_execute' and text==b'local-write':
  pathlib.Path(sys.argv[5]).write_text('exclusive write returned before canonical result checkpoint')
  time.sleep(20)
@AP
def approval(_,name,args):
 approvals.append((name,args))
 if block:
  waiting.set();assert release.wait(8)
 return int(allow)
@CA
def cancelled(_):return 0
hooks=Hooks(None,event,approval,cancelled)
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def call(name,args,id='reused-call'):
 return dict(id=id,type='function',function=dict(name=name,arguments='  '+json.dumps(args,ensure_ascii=False)+'\n'))
if len(sys.argv)>2 and sys.argv[2]=='--child-after-effect':
 db=lib.dc_open(sys.argv[3].encode());assert db
 print(value(lib.dc_run(db,b'crash',sys.argv[4].encode(),b'WRITE crash.txt',C.byref(hooks))),flush=True)
 raise SystemExit(5)
if len(sys.argv)>2 and sys.argv[2] in ('--child-parallel','--child-parallel-effect'):
 db=lib.dc_open(sys.argv[3].encode());assert db
 chat=sys.argv[6]
 print(value(lib.dc_run(db,chat.encode(),sys.argv[4].encode(),chat.encode(),C.byref(hooks))),flush=True)
 raise SystemExit(5)
class Model(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  request=json.loads(self.rfile.read(int(self.headers['Content-Length'])));requests.append(request)
  messages=request['messages'];last_user=max(i for i,m in enumerate(messages) if m['role']=='user');prompt=messages[last_user]['content'];tail=messages[last_user+1:];calls=[]
  if not tail:
   if prompt=='repeat':calls=[call('write_file',dict(path='repeat.txt',text='source-owned output',expected_sha256='new'))]
   elif prompt=='failed-command':calls=[call('shell',dict(command="printf TOOL_RECORDS_OK; printf fixture-error >&2; exit 3"))]
   elif prompt=='missing':calls=[call('read_file',dict(path='missing.txt'))]
   elif prompt=='read':calls=[call('read_file',dict(path='repeat.txt'))]
   elif prompt.startswith('parallel-'):
    calls=[call('read_file',dict(path='repeat.txt'),'local-a'),
           call('read_file',dict(path='second.txt'),'local-b'),
           call('write_file',dict(path=prompt+'.txt',text='approved parallel barrier',expected_sha256='new'),'local-write')]
   elif prompt.startswith('WRITE '):calls=[call('write_file',dict(path=prompt[6:],text='do not invent completion',expected_sha256='new'))]
  elif prompt=='repeat' and len([m for m in tail if m['role']=='tool'])==1:
   calls=[call('read_file',dict(path='repeat.txt'))]
  final=('Tool failed; task incomplete. Actual observation: '+tail[-1]['content']) if prompt in ('failed-command','missing') and tail else 'Observed actual fixture tool result.'
  message=dict(role='assistant',content=None,tool_calls=calls) if calls else dict(role='assistant',content=final)
  body=json.dumps(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if calls else 'stop')])).encode();self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
class ThreadedHTTPServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=ThreadedHTTPServer(('127.0.0.1',0),Model);threading.Thread(target=server.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix='dunlin-tool-records-') as tmp:
 root=pathlib.Path(tmp);state=root/'state';state.mkdir(mode=0o700);work=root/'project';work.mkdir();db=lib.dc_open(str(state).encode());assert db
 def req(op,**kw):return value(lib.dc_workspace_request(db,json.dumps(dict(op=op,**kw)).encode()))
 def read(op,**kw):return value(lib.dc_read_view(str(state).encode(),json.dumps(dict(op=op,**kw)).encode()))
 def ok(op,**kw):
  r=req(op,**kw);assert r['ok'],r;return r.get('data')
 assert req('projects.create',id='project',name='Fixture project',path=str(work),instructions='',model='',policy='ask',context=[])['ok']
 for chat in ['normal','denied','live','unknown','audit-fault','fact-fault','other','crash',
              'parallel-ok','parallel-denied','parallel-resume','parallel-abandon','parallel-effect-kill']:
  assert lib.dc_add_chat(db,chat.encode(),chat.encode(),str(work).encode())
 config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture-A',protocol='chat',stream=False,desktop_tools='ask',desktop_file_profile='dsh-rc3')
 def run(prompt,chat='normal',model='fixture-A'):
  return value(lib.dc_run(db,chat.encode(),json.dumps(dict(config,model=model)).encode(),prompt.encode(),C.byref(hooks)))
 def rows(chat='normal',**kw):return read('tools.list',chat=chat,**kw)['data']['items']
 def detail(row):
  r=read('tools.detail',chat=row['chat'],id=row['id']);assert r['ok'],r;return r['data']
 ok('trace.config',enabled=False,capture=True,quota=1048576)
 result=run('repeat');assert result['status']=='completed',result;assert (work/'repeat.txt').read_text()=='source-owned output'
 records=rows();assert len(records)==2 and len({r['run'] for r in records})==1 and len({r['sourceSequence'] for r in records})==2 and all(r['callID']=='reused-call' for r in records)
 for row in records:
  d=detail(row);assert d['stage']=='committed' and d['outcome']=='completed' and d['resultSequence']>d['sourceSequence'] and d['executionMs']>=0 and d['committedMs']>=d['executionMs']
  assert d['arguments'].startswith('  ') and d['arguments'].endswith('\n') and json.loads(d['schema'])['function']['name']==d['name']
  execution=d['execution'];assert execution['status']=='completed' and execution['output']==d['result']
  assert execution['outputBytes']==len(execution['output'].encode()) and execution['postStatus']=='completed'
  assert 'execution' not in row
 write=next(detail(r) for r in records if r['name']=='write_file');assert write['grantID']>0 and write['waitMs']>=0 and write['approvedArguments']==write['arguments'] and write['fileReceiptID'] and write['grantStatus']=='expired'
 assert write['grantAllowed'] is True
 assert all('grantAllowed' not in detail(r) for r in records if r['name']!='write_file')
 assert read('tools.locate',chat='normal',sequence=write['resultSequence'])['data']['items'][0]['id']==write['id']
 assert not read('tools.detail',chat='other',id=write['id'])['ok']
 assert read('trace.segments',chat='normal')['data']['items']==[]
 visible=read('chat.messages',chat='normal')['data'];assert len(visible)==4 and len([m for m in visible if m['role']=='tool'])==2
 with sqlite3.connect(state/'conversations.sqlite') as sql:assert sql.execute("SELECT json_array_length(json_extract(state,'$.messages')) FROM chats WHERE id='normal'").fetchone()[0]==6
 print('PASS real file/read effects; complete original arguments, scoped repeated call IDs, exact statuses/schema/source/grant/receipt links independent of optional trace')
 # A known failed observation can support an honest final answer. Turn
 # completion is not command success: preserve the failed receipt and actual
 # stdout/stderr, and verify the final answer explicitly reports incompletion.
 before=len(requests)
 failed=run('failed-command')
 command=detail(rows()[0])
 if sys.platform=='darwin':
  # fab87bb makes the desktop preflight authoritative. No dispatch means
  # no invented execution, grant or duration, even for a failed observation.
  search='Command executor unavailable'
  expected='Tool not executed. Command executor unavailable. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用 Continue without this tool.'
  assert command['stage']=='not_executed' and command['result']==expected,command
  assert command['resultSequence']==command['sourceSequence']+1 and not command['unknownEffect']
  assert not {'grantID','grantStatus','execution','outcome'}.intersection(command),command
  assert failed=={'status':'completed','text':'Tool failed; task incomplete. Actual observation: '+expected}
  assert len(requests)==before+2 and requests[-1]['messages'][-1]['tool_call_id']==command['callID']
  assert requests[-1]['messages'][-1]['content']==expected
  print('PASS unavailable macOS executor paired before dispatch without a grant or execution')
 else:
  assert command['stage']=='committed',command
  assert failed['status']=='completed' and failed['text'].startswith('Tool failed; task incomplete.'),failed
  assert command['outcome']==command['execution']['status']=='execution_failed',command
  refusal='Forbidden: trusted namespace write isolation unavailable'
  search=refusal if '--namespace-refusal' in sys.argv[2:] else 'TOOL_RECORDS_OK'
  raw=command['execution']['output']
  assert search in command['result'] and search in raw,command
  if search==refusal:
   assert raw.startswith('exit_code=126\n') and 'TOOL_RECORDS_OK' not in raw,command
   print('OBSERVED shell isolation refusal; command stdout/stderr requires a host with trusted write isolation')
  else:
   assert raw.startswith('exit_code=3\n') and 'fixture-error' in raw and 'fixture-error' in command['result'],command
   print('PASS guarded shell exit 3 with real stdout and stderr retained in execution record and paired result',flush=True)
 missing=run('missing');assert missing['status']=='completed' and missing['text'].startswith('Tool failed; task incomplete.'),missing;assert detail(rows()[0])['outcome']!='completed'
 allow=False;denied=run('WRITE denied.txt','denied');allow=True;assert denied['status']=='denied' and not (work/'denied.txt').exists();d=detail(rows('denied')[0]);assert d['stage']=='denied' and d['outcome']=='denied' and 'executionMs' not in d
 assert d['grantStatus']=='denied' and d['grantAllowed'] is False
 assert 'execution' not in d
 print('PASS committed failure remains failure; approval refusal has no file effect or invented execution time')
 block=True;waiting.clear();release.clear();answers=[];thread=threading.Thread(target=lambda:answers.append(run('WRITE live.txt','live')));thread.start()
 try:
  assert waiting.wait(8)
  # Keep the original positive-wait assertion meaningful: the read-only queries
  # can finish within one millisecond on this host. This is a controlled fixture
  # interval, not a production timing floor or a performance budget.
  hold_until=time.monotonic()+0.010
  pending=detail(rows('live')[0]);assert pending['stage']=='awaiting' and 'result' not in pending and 'executionMs' not in pending and 'waitMs' not in pending
  assert read('tools.list',chat='other')['data']['items']==[]
  while True:
   remaining=hold_until-time.monotonic()
   if remaining<=0:break
   time.sleep(remaining)
 finally:release.set();thread.join(10);block=False
 assert not thread.is_alive(),('live writer did not return',answers)
 assert answers and answers[0]['status']=='completed',('live writer outcome',answers)
 settled=detail(rows('live')[0])
 assert settled['stage']=='committed',('live settlement stage',settled)
 assert settled['waitMs']>0,('expected positive approval interval',settled)
 assert settled['resultSequence']>settled['sourceSequence'],('invalid result pairing',settled)
 print('PASS independent read-only WAL inspection during blocked approval, no fabricated running duration or cross-chat data')
 original_run=write['run'];assert len(rows(run=original_run))==2 and rows(query=search)[0]['name']=='shell' and rows(stage='denied')==[]
 for _ in range(52):assert run('read')['status']=='completed'
 ok('trace.config',enabled=True)
 assert run('read',model='fixture-B')['status']=='completed';latest=detail(rows()[0]);assert latest['run']!=original_run
 segments=read('trace.segments',chat='normal',run=latest['run'])['data']['items'];assert segments and all(s['run']==latest['run'] and s['model']=='fixture-B' for s in segments)
 switched=next(r for r in reversed(requests) if r['model']=='fixture-B')
 assert any(m['role']=='tool' and m.get('content')==write['result'] for m in switched['messages'])
 assert all('execution' not in m for m in switched['messages'])
 assert any(m['role']=='user' and m.get('content')=='repeat' for m in switched['messages'])
 first=read('tools.list',chat='normal')['data'];assert len(first['items'])==50 and first['more']
 older=read('tools.list',chat='normal',before=first['nextCursor'])['data'];assert len(older['items'])==7 and not older['more'] and not set(r['id'] for r in first['items'])&set(r['id'] for r in older['items'])
 for kw in [dict(query=3),dict(query='x\x00y'),dict(before=True),dict(before=-1),dict(stage=[]),dict(run='x'*65)]:assert not read('tools.list',chat='normal',**kw)['ok']
 print('PASS stable 50-call paging, filters/search/type rejection, indexed run deep link and switched model retains earlier tool facts')
 with sqlite3.connect(state/'conversations.sqlite') as sql:
  sql.execute("CREATE TRIGGER reject_tool_audit BEFORE UPDATE OF stage ON tool_records WHEN NEW.chat='audit-fault' AND NEW.stage='validating' BEGIN SELECT RAISE(ABORT,'fixture audit admission');END")
 r=run('WRITE no-effect.txt','audit-fault');assert r['status']!='completed' and not (work/'no-effect.txt').exists()
 with sqlite3.connect(state/'conversations.sqlite') as sql:
  sql.execute('DROP TRIGGER reject_tool_audit')
  sql.execute("CREATE TRIGGER reject_tool_source BEFORE UPDATE OF state ON chats WHEN NEW.id='unknown' AND json_array_length(json_extract(NEW.state,'$.messages'))>2 BEGIN SELECT RAISE(ABORT,'fixture result commit');END")
 r=run('WRITE unknown.txt','unknown');assert r['status']=='unknown' and (work/'unknown.txt').exists();u=detail(rows('unknown')[0]);assert u['unknownEffect'] and u['stage']=='unknown' and 'resultSequence' not in u
 assert 'execution' not in u
 lib.dc_close(db);db=lib.dc_open(str(state).encode());assert db;assert detail(rows('unknown')[0])['unknownEffect'];assert len(rows())==50
 with sqlite3.connect(state/'conversations.sqlite') as sql:sql.execute('DROP TRIGGER reject_tool_source')
 before=len(requests);recovery=ok('recovery.inspect',chat='unknown');ok('recovery.abandon',chat='unknown',stateHash=recovery['stateHash'],acknowledgeUnknown=True);assert len(requests)==before and (work/'unknown.txt').exists()
 abandoned=detail(rows('unknown')[0]);assert abandoned['stage']=='unknown' and abandoned['unknownEffect'] and abandoned['resultSequence']>abandoned['sourceSequence'] and 'UNKNOWN external effect' in abandoned['result']
 with sqlite3.connect(state/'conversations.sqlite') as sql:
  sql.execute("CREATE TRIGGER reject_tool_facts BEFORE INSERT ON tool_execution_facts WHEN (SELECT chat FROM tool_records WHERE id=NEW.record)='fact-fault' BEGIN SELECT RAISE(ABORT,'fixture execution facts');END")
 before=len(requests)
 r=run('WRITE fact-fault.txt','fact-fault')
 assert r['status']=='unknown' and len(requests)==before+1 and (work/'fact-fault.txt').exists(),r
 fact_fault=detail(rows('fact-fault')[0])
 assert fact_fault['unknownEffect'] and 'resultSequence' not in fact_fault and 'execution' not in fact_fault
 with sqlite3.connect(state/'conversations.sqlite') as sql:
  sql.execute('DROP TRIGGER reject_tool_facts')
  sql.execute('DELETE FROM tool_execution_facts WHERE record=?',(write['id'],))
 legacy=detail(write)
 assert legacy['result']==write['result'] and not 'execution' in legacy
 print('PASS execution facts and paired result share commit; absent historical facts stay absent')
 if not os.environ.get('DUNLIN_SKIP_CRASH_CHILD'):
  lib.dc_close(db);marker=root/'after-effect.marker'
  child=subprocess.Popen([sys.executable,__file__,str(pathlib.Path(sys.argv[1]).resolve()),'--child-after-effect',str(state),json.dumps(config),str(marker)],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   deadline=time.monotonic()+8
   while not marker.exists() and child.poll() is None and time.monotonic()<deadline:time.sleep(.01)
   assert marker.exists(),'owned C writer did not reach actual post-effect boundary'
  finally:
   if child.poll() is None:child.kill()
   child.communicate(timeout=5)
  assert (work/'crash.txt').read_text()=='do not invent completion'
  db=lib.dc_open(str(state).encode());assert db;crashed=detail(rows('crash')[0]);assert crashed['stage']=='interrupted' and crashed['unknownEffect'] and 'resultSequence' not in crashed and 'executionMs' not in crashed
  assert 'execution' not in crashed
  before=len(requests);reply=value(lib.dc_run(db,b'crash',json.dumps(config).encode(),None,C.byref(hooks)));assert reply['status']=='unknown' and len(requests)==before and len(rows('crash'))==1
  print('PASS genuinely killed owned writer after actual file effect and before source result; restart exposes unknown without invented outcome/time, duplicate call or replay')
 else:print('UNVERIFIED sanitizer child crash path omitted; normal fixture genuinely kills writer after actual file effect')
 (work/'second.txt').write_text('second file')
 def checkpoint(chat):
  with sqlite3.connect(state/'conversations.sqlite') as sql:
   return json.loads(sql.execute('SELECT state FROM chats WHERE id=?',(chat,)).fetchone()[0])
 def assert_parallel_results(chat,attempt,allowed):
  ordered=[detail(row) for row in reversed(rows(chat))]
  assert [row['callID'] for row in ordered]==['local-a','local-b','local-write'],ordered
  assert ordered[0]['resultSequence']+1==ordered[1]['resultSequence'],ordered
  for row,expected in zip(ordered[:2],['source-owned output','second file']):
   assert row['stage']=='committed' and row['execution']['output']==row['result'],row
   assert json.loads(row['result'])['text']==expected and row['executionMs']>=0,row
   assert 'grantID' not in row,row
  records=checkpoint(chat)
  assert records['version']==1 and 'parallel_reads' not in records,records
  assert [row['_dunlin_execution_attempt'] for row in records['messages'][2:4]]==[attempt,attempt],records
  assert ordered[2]['grantID'] and ordered[2]['stage']==('committed' if allowed else 'denied'),ordered
  assert (work/(chat+'.txt')).exists()==allowed
 for chat,allowed in [('parallel-ok',True),('parallel-denied',False)]:
  events.clear();approvals.clear();allow=allowed
  r=run(chat,chat)
  assert r['status']==('completed' if allowed else 'denied'),r
  assert events.index((b'tool.start',b'local-b'))<events.index((b'tool.post_execute',b'local-a')),events
  assert events.index((b'tool.result',b'local-a'))<events.index((b'tool.result',b'local-b')),events
  if sys.platform=='darwin':
   live = [(index, json.loads(text)) for index, (name, text) in enumerate(events)
           if name == b'tool.running_summary']
   assert [item['callID'] for _, item in live] == ['local-a', 'local-b'] + (['local-write'] if allowed else []), live
   for (index, item), path in zip(live, ['repeat.txt', 'second.txt', chat + '.txt']):
    call_id = item['callID'].encode()
    assert path in item['summary'] and '执行中' in item['summary'], item
    assert events.index((b'tool.start', call_id)) < index < events.index((b'tool.post_execute', call_id)), events
  if allowed:
   assert events.index((b'tool.result',b'local-b'))<events.index((b'tool.pre_execute',b'local-write')),events
  assert len(approvals)==1 and approvals[0][0]==b'write_file',approvals
  assert_parallel_results(chat,1,allowed)
 allow=True
 assert all('_dunlin_execution_attempt' not in m for m in requests[-1]['messages'])
 print('PASS actual desktop read batch dispatched together and recorded by call, write barrier approves once, refusal leaves no file')
 if not os.environ.get('DUNLIN_SKIP_CRASH_CHILD'):
  for chat in ['parallel-resume','parallel-abandon']:
   lib.dc_close(db);marker=root/(chat+'.marker')
   child=subprocess.Popen([sys.executable,__file__,str(pathlib.Path(sys.argv[1]).resolve()),'--child-parallel',
       str(state),json.dumps(config),str(marker),chat],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
   try:
    deadline=time.monotonic()+8
    while not marker.exists() and child.poll() is None and time.monotonic()<deadline:time.sleep(.01)
    assert marker.exists(),'owned writer did not reach first returned read'
    assert checkpoint(chat)['parallel_reads']=={'local-a':1,'local-b':1}
    live_rows=[detail(row) for row in reversed(rows(chat))]
    assert [row['stage'] for row in live_rows]==['running','running','proposed'],live_rows
    assert all('execution' not in row and 'resultSequence' not in row for row in live_rows),live_rows
    work_fd=os.open(str(work),os.O_RDONLY)
    try:
     try:
      fcntl.flock(work_fd,fcntl.LOCK_EX|fcntl.LOCK_NB)
     except BlockingIOError:
      pass
     else:
      raise AssertionError('workspace lease vanished while parallel results were unsettled')
    finally:os.close(work_fd)
   finally:
    if child.poll() is None:child.kill()
    child.communicate(timeout=5)
   db=lib.dc_open(str(state).encode());assert db
   recovery=ok('recovery.inspect',chat=chat)
   assert recovery['parallelReads']=={'local-a':1,'local-b':1} and recovery['pending']=='',recovery
   assert not (work/(chat+'.txt')).exists()
   if chat=='parallel-resume':
    approvals.clear()
    r=value(lib.dc_run(db,chat.encode(),json.dumps(config).encode(),None,C.byref(hooks)))
    assert r['status']=='completed',r
    assert len(approvals)==1
    assert_parallel_results(chat,2,True)
   else:
    before=len(requests)
    ended=ok('recovery.abandon',chat=chat,stateHash=recovery['stateHash'])
    assert not ended['active'] and 'parallelReads' not in ended and len(requests)==before,ended
    records=[detail(row) for row in reversed(rows(chat))]
    assert [row['stage'] for row in records]==['interrupted','interrupted','not_executed'],records
    assert all('execution' not in row and not row['unknownEffect'] for row in records),records
    assert checkpoint(chat)['version']==1 and not (work/(chat+'.txt')).exists()
  print('PASS hard kill of desktop read batch, redispatch with increased attempts, and independent abandonment without replay or invented facts')
  chat='parallel-effect-kill'
  lib.dc_close(db);marker=root/(chat+'.marker')
  child=subprocess.Popen([sys.executable,__file__,str(pathlib.Path(sys.argv[1]).resolve()),'--child-parallel-effect',
      str(state),json.dumps(config),str(marker),chat],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   deadline=time.monotonic()+8
   while not marker.exists() and child.poll() is None and time.monotonic()<deadline:time.sleep(.01)
   assert marker.exists(),'owned writer did not reach exclusive file effect'
   current=checkpoint(chat)
   assert current['pending']=='local-write' and 'parallel_reads' not in current,current
   assert [row['_dunlin_execution_attempt'] for row in current['messages'][2:4]]==[1,1],current
   written=work/(chat+'.txt')
   stamp=written.stat().st_mtime_ns
   assert written.read_text()=='approved parallel barrier'
  finally:
   if child.poll() is None:child.kill()
   child.communicate(timeout=5)
  db=lib.dc_open(str(state).encode());assert db
  before=len(requests);approvals.clear()
  r=value(lib.dc_run(db,chat.encode(),json.dumps(config).encode(),None,C.byref(hooks)))
  assert r['status']=='unknown' and not approvals and len(requests)==before,r
  assert written.stat().st_mtime_ns==stamp
  ordered=[detail(row) for row in reversed(rows(chat))]
  assert [row['stage'] for row in ordered[:2]]==['committed','committed'],ordered
  assert ordered[2]['unknownEffect'] and 'resultSequence' not in ordered[2] and 'execution' not in ordered[2],ordered
  print('PASS hard kill after exclusive write following a committed read batch: preserve both reads and never replay the effect')
 assert lib.dc_delete_chat(db,b'normal');assert not read('tools.list',chat='normal')['ok'];assert (work/'repeat.txt').exists()
 with sqlite3.connect(state/'conversations.sqlite') as sql:
  assert sql.execute("SELECT count(*) FROM tool_records WHERE chat='normal'").fetchone()[0]==0
  assert sql.execute('SELECT count(*) FROM tool_record_schemas WHERE record NOT IN(SELECT id FROM tool_records)').fetchone()[0]==0
  assert sql.execute('SELECT count(*) FROM tool_execution_facts WHERE record NOT IN(SELECT id FROM tool_records)').fetchone()[0]==0
 lib.dc_close(db)
 print('PASS audit admission failure prevents effect; actual effect with failed source settlement remains unknown across reopen; explicit abandonment never replays; deletion cleans owned records but preserves project files')
server.shutdown()
