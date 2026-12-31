"""Real signed broker -> real local Docker sshd; finite explicit proposals only.
No live model, LAN acceptance, user SSH configuration or credential contents.
"""
from pathlib import Path
import sys,os,json,subprocess,http.server,threading,time,hashlib,shutil,plistlib
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
sdk=SDK(Path(sys.argv[1]));host=Path(sys.argv[2]).resolve();root=Path(sys.argv[3]).resolve();report=Path(sys.argv[4]);key=Path(sys.argv[5]).resolve();known=Path(sys.argv[6]).resolve();port=int(sys.argv[7]);root.mkdir()
rows=[];errors=[]
writes='--writes' in sys.argv[8:]
if writes:
 import pwd,uuid,tempfile
 account=pwd.getpwuid(os.getuid()).pw_name
else:
 account='root'
def save():report.write_text(json.dumps(dict(rows=rows,errors=errors,limits='Nonroot loopback sshd and signed broker with deterministic write proposals' if writes else 'Actual local Docker SSH service and exact normal signed SSH broker in minimal sealed C host. Finite deterministic tool proposals and explicit fixture callbacks; not native manual approval or real LAN/provider acceptance.'),indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server
   assert not q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2'),'SSH decisions belong to host policy'
   assert 'ssh_exec' in [x['function']['name'] for x in q.get('tools',[])],q.keys()
   assert str(key) not in json.dumps(q) and str(known) not in json.dumps(q),'registration paths must not be exported to model requests'
   tools=[x for x in q['messages'] if x['role']=='tool'];name=args=None
   if not tools and peer.case.startswith('mention-'):
    system=q['messages'][0]['content']
    if peer.case=='mention-ambiguous':
     assert '"registered_ssh_exec_targets":["docker-sshd","private-fixture"]' in system
    else:assert 'private-fixture' not in system
    assert ('"registered_ssh_exec_targets":["docker-sshd"]' in system)==(peer.case=='mention-exact')
   if not tools and 'upload' in peer.arguments and not peer.unbound:
    schema=next(t['function'] for t in q['tools'] if t['function']['name']=='ssh_exec')
    assert 'upload' in schema['parameters']['properties']
    assert 'ssh_exec 的 upload' in q['messages'][0]['content']
   if not tools:name,args=peer.first,peer.arguments
   else:
    try:last=json.loads(tools[-1]['content'])
    except ValueError:last={}
    prior=q['messages'][-2].get('tool_calls',[{}])[0].get('function',{}).get('name')
    if last.get('state')=='submitted' or (prior==peer.first and last.get('kind')=='foreground'):
     assert prior==peer.first
     peer.job=last['job_id']
     if peer.duplicate:
      for _ in range(100):
       with sqlite3.connect(str(peer.database)) as db: claimed=db.execute('SELECT COUNT(*) FROM ssh_broker_claims WHERE id=?',(peer.job,)).fetchone()[0]
       if claimed:break
       time.sleep(.01)
      assert claimed,'original signed broker never claimed admission'
      p=subprocess.run([str(host.parents[1]/'Helpers/dunlin-ssh-broker'),str(peer.database),peer.job,str(peer.work)],input=wire(dict(command=peer.arguments['command'],timeout_ms=5000)),capture_output=True,timeout=5)
      peer.duplicate_exit=p.returncode;assert p.returncode==126,(p.returncode,p.stdout,p.stderr)
     name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_status':
     peer.status=last
     if last.get('state') in ['completed','failed','unknown','cancelled']:name,args='job_output',dict(job_id=peer.job,max_bytes=4096)
     elif peer.cancel and not peer.did_cancel:peer.did_cancel=True;time.sleep(.15);name,args='job_cancel',dict(job_id=peer.job)
     else:time.sleep(.05);name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_cancel':name,args='job_status',dict(job_id=peer.job)
    elif prior=='job_output' and peer.remaining:
     if peer.fault=='old-receipt':
      with sqlite3.connect(str(peer.database)) as db:
       summary=db.execute('SELECT command_summary FROM ssh_broker_audit WHERE id=?',(peer.job,)).fetchone()[0]
       assert summary.endswith(' 0')
       db.execute('UPDATE ssh_broker_audit SET command_summary=? WHERE id=?',(summary[:-2],peer.job))
     elif peer.fault in ('unknown','failed'):
      with sqlite3.connect(str(peer.database)) as db:
       db.execute("UPDATE ssh_broker_audit SET state=?,exit_code=? WHERE id=?",
                  ('unknown' if peer.fault=='unknown' else 'returned',1,peer.job))
     elif peer.fault=='replace':
      replacement=path.with_suffix('.replacement')
      with replacement.open('xb') as stream:stream.write(path.read_bytes())
      replacement.chmod(0o600)
      replacement.replace(path)
     elif peer.fault=='tamper':
      path.write_bytes(b'z')
     next_call=peer.remaining.pop(0)
     if isinstance(next_call,tuple):name,args=next_call
     else:name,args='ssh_exec',next_call if isinstance(next_call,dict) else dict(peer.arguments,command=next_call)
   message=dict(role='assistant',tool_calls=[dict(id='ssh-'+str(len(tools)),type='function',function=dict(name=name,arguments=json.dumps(args)))]) if name else dict(role='assistant',content='Recorded actual SSH fixture observation')
   raw=wire(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if name else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except Exception as e:errors.append(repr(e));save();self.send_error(500)
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 def run(case,mode='request',command='hostname',allow=True,cancel=False,arguments=None,missing_known=False,fault=None,remaining=None,duplicate=False,mutate=False,signature_fault=None,unbound=False,sources=None,first='ssh_exec',prompt=None):
  owned=root/case;state=owned/'state';work=owned/'work';state.mkdir(parents=True,mode=0o700);work.mkdir()
  for name,content in (sources or {}).items():
   entry=work/name
   entry.parent.mkdir(parents=True,exist_ok=True)
   if content is None:entry.symlink_to('app.bin')
   else:entry.write_bytes(content)
  s=sdk.lib.dc_open(os.fsencode(state));assert s
  assert sdk.lib.dc_add_chat(s,b'owned',b'Explicit SSH fixture',b'' if unbound else os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode)
  fields=dict(name='docker-sshd',host='127.0.0.1',port=port,user=account,identity=str(key),known_hosts=str(known) if not missing_known else str(known)+'.absent')
  sdk.get(s,'remote_hosts.save',host=fields,expectedRevision=0)
  peer.case=case
  if case.startswith('mention-'):
   sdk.get(s,'remote_hosts.save',host=dict(fields,name='private-fixture'),expectedRevision=0)
  sdk.lib.dc_close(s)
  if fault:
   with sqlite3.connect(str(state/'conversations.sqlite')) as db:
    if fault=='admission':db.execute("CREATE TRIGGER owned_admission_failure BEFORE INSERT ON ssh_broker_audit BEGIN SELECT RAISE(ABORT,'owned failure');END")
    elif fault=='settlement':db.execute("CREATE TRIGGER owned_settlement_failure BEFORE UPDATE ON ssh_broker_audit BEGIN SELECT RAISE(ABORT,'owned failure');END")
  peer.unbound=unbound
  peer.first=first
  peer.fault=fault
  peer.duplicate=duplicate;peer.duplicate_exit=None;peer.database=state/'conversations.sqlite';peer.work=work
  peer.arguments=arguments or dict(target='docker-sshd',command=command,timeout_ms=300 if case=='deadline' else 5000)
  peer.job=peer.status=None;peer.cancel=cancel;peer.did_cancel=False;peer.remaining=list(remaining or [])
  (owned/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='explicit-ssh-fixture',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=128,max_calls=128,max_output_bytes=524288,tool_timeout_ms=10000)))
  (owned/'input.txt').write_text(prompt or 'Run only the predeclared SSH fixture action and inspect its actual job. No additional commands.')
  cmd=[str(host),str(state),str(owned/'config.json'),str(owned/'input.txt'),'mutate' if mutate else 'allow' if allow else 'deny']
  app=host.parents[2];helper=host.parents[1]/'Helpers/dunlin-ssh-broker';backup=owned/'original-broker';fault_identity=None
  if signature_fault:
   shutil.copyfile(helper,backup)
   if signature_fault=='missing':helper.unlink()
   else:
    signing=['codesign','--force','--sign','-','--identifier','org.dunlin.fixture.wrong' if signature_fault=='identifier' else 'org.dunlin.desktop.ssh-broker']
    if signature_fault=='entitlements':
     ent=owned/'unexpected.plist';ent.write_bytes(plistlib.dumps({'org.dunlin.fixture.unexpected':True}));signing+=['--entitlements',str(ent)]
    subprocess.run(signing+[str(helper)],check=True,capture_output=True)
   subprocess.run(['codesign','--force','--sign','-','--identifier','org.dunlin.desktop.acceptance',str(app)],check=True,capture_output=True)
   verified=subprocess.run(['codesign','--verify','--deep','--strict',str(app)],capture_output=True);assert verified.returncode==0,verified.stderr
   fault_identity=dict(kind=signature_fault,outer_signature_valid=True)
   if helper.exists():
    recorded=owned/'fault-input-broker';shutil.copyfile(helper,recorded);recorded.chmod(0o755);fault_identity['path']=str(recorded);fault_identity['sha256']=hashlib.sha256(recorded.read_bytes()).hexdigest()
  try:p=subprocess.run(cmd,capture_output=True,text=True,timeout=35)
  finally:
   if signature_fault:
    shutil.copyfile(backup,helper);helper.chmod(0o755)
    subprocess.run(['codesign','--force','--sign','-','--identifier','org.dunlin.desktop.acceptance',str(app)],check=True,capture_output=True)
  row=dict(case=case,mode=mode,command=cmd,exit_code=p.returncode,stderr=p.stderr,job_status=peer.status,duplicate_exit=peer.duplicate_exit,fault_identity=fault_identity);rows.append(row);save();assert p.returncode==0,row
  row['data']=json.loads(p.stdout)
  with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
   db.row_factory=sqlite3.Row
   row['ssh_audit']=[dict(x) for x in db.execute('SELECT * FROM ssh_broker_audit')]
   row['ssh_events']=[dict(x) for x in db.execute('SELECT * FROM ssh_broker_audit_events')]
  save();return row
 try:
  if writes:
   import tarfile
   package=bytes(range(256))*200
   members={'public/app.js':b'const value = 42;', 'image.bin':package, 'empty.txt':b''}
   if '--package' in sys.argv:
    fixture=Path(sys.argv[sys.argv.index('--package')+1])
    package=(fixture/'package.bin').read_bytes()
    members={name:(fixture/'project'/name).read_bytes() for name in json.loads((fixture/'members.json').read_text())}
   with tempfile.TemporaryDirectory(prefix='transfer-',dir='/tmp') as staging:
    def upload(name,**fields):
     return dict(target='docker-sshd',timeout_ms=10000,upload=dict(path=str(Path(staging)/name),**fields))
    sources={'app.bin':package,'alias':None,'.env':b'protected'}
    for label,alias in [('exact','docker-sshd'),('prefix','docker-sshd-test'),('suffix','new-docker-sshd')]:
     args=upload(label+'.bin',source='app.bin')
     row=run('mention-'+label,mode='request',allow=False,sources=sources,arguments=args,
             prompt=f'把 app.bin 上传到{alias}。')
     assert not row['ssh_audit'] and not Path(args['upload']['path']).exists()
    for label in ('wrapped','flat','omitted'):
     dest=Path(staging)/(label+'.bin')
     fields=dict(path=str(dest),source='app.bin')
     args={'wrapped':dict(target=json.dumps(dict(fields,timeout_ms=5000))),
           'flat':fields,'omitted':dict(upload=fields,timeout_ms=5000)}[label]
     row=run('natural-'+label,mode='agent',allow=False,sources=sources,arguments=args,
             prompt='把 app.bin 上传到 docker-sshd。')
     assert len(row['ssh_audit'])==1 and not row['data']['prompts'] and dest.read_bytes()==package
    # 模型多加引号、误抄说明文字，并在重试时换名。实际只应生成一个可核对的包。
    raw_name='pkg-'+uuid.uuid4().hex+'.tar'
    row=run('implicit-upload',mode='agent',allow=False,sources={raw_name:package},
            prompt=f'把 {raw_name} 上传到 docker-sshd。',
            arguments=dict(target=json.dumps('docker-sshd'),source=json.dumps(raw_name)),
            remaining=[dict(upload=dict(source=raw_name,path='fresh /tmp/another.tar'),timeout_ms=5000)])
    assert len(row['ssh_audit'])==1 and not row['data']['prompts']
    outputs=[json.loads(m['content']) for m in row['data']['messages'] if m['role']=='tool']
    assert outputs[0]['state']=='completed' and outputs[0]['output']==outputs[-1]['output']
    assert outputs[-1]==outputs[-2]
    dest=Path(outputs[-1]['output'].split('path=')[1].strip())
    assert dest.parent==Path('/tmp') and dest.name.endswith('-'+raw_name)
    assert not dest.is_symlink() and dest.read_bytes()==package
    dest.unlink()
    for label,alias,extra in [('mention-ambiguous','docker-sshd 或 private-fixture',{}),
                              ('unspecified','服务器',{}),('mixed-upload','docker-sshd',dict(command='hostname')),
                              ('wrong-alias','docker-sshd',dict(target='unregistered'))]:
     dest=Path(staging)/(label+'.bin')
     row=run(label,mode='agent',allow=False,sources=sources,arguments=dict(source='app.bin',path=str(dest),**extra),
             prompt=f'把 app.bin 上传到 {alias}。')
     assert not row['ssh_audit'] and not dest.exists()
    # 复现真实提案中的漏字，第二次切换入口并改变超时，仍应读取原任务。
    for first in ('shell','exec'):
     path_ok=Path(staging)/f'{first}-1b49469a9db8864674e2.tar'
     typo=Path(str(path_ok).replace('8864674','864674'))
     def proposal(tool,path):
      dest='docker-sshd:'+str(path)
      return dict(command='scp app.bin '+dest) if tool=='shell' else dict(executable='/usr/bin/scp',argv=['app.bin',dest])
     other='exec' if first=='shell' else 'shell'
     row=run('exact-'+first,mode='agent',allow=False,sources=sources,first=first,
             prompt='请上传，参数为'+json.dumps(proposal(first,path_ok))+'。仅一次。',
             arguments=proposal(first,typo),remaining=[(other,dict(proposal(other,path_ok),timeout_ms=5000))])
     assert len(row['ssh_audit'])==1 and not row['data']['prompts'] and not typo.exists()
     assert path_ok.read_bytes()==package
     outputs=[json.loads(m['content']) for m in row['data']['messages'] if m['role']=='tool']
     assert outputs[-1]==outputs[-2] and outputs[-1]['job_id']==row['ssh_audit'][0]['id']
    raw=upload('package.bin',source='app.bin')
    archive=upload('files.tar.gz',files=list(members))
    for case,args,inputs in [('binary',raw,sources),('archive',archive,members)]:
     row=run(case,mode='agent',arguments=args,allow=False,sources=inputs)
     assert not row['data']['prompts'] and len(row['ssh_audit'])==1,row
     audit=row['ssh_audit'][0]
     assert audit['state']=='returned' and audit['exit_code']==0 and audit['grant_id']>0,row
     received=Path(args['upload']['path'])
     digest=hashlib.sha256(received.read_bytes()).hexdigest()
     assert audit['command_summary'].endswith(f' upload {received.stat().st_size} {digest}')
     assert any(digest in m['content'] for m in row['data']['messages'] if m['role']=='tool')
     expected=f'bytes={received.stat().st_size}\nsha256={digest}\npath={received}\n'
     assert any(json.loads(m['content']).get('output')==expected for m in row['data']['messages'] if m['role']=='tool')
     if case=='binary':assert received.read_bytes()==package
     else:
      with tarfile.open(received,'r:gz') as tar:
       assert tar.getnames()==list(members)
       for item in tar:
        assert item.isfile() and item.mode==0o644 and tar.extractfile(item).read()==members[item.name]
    Path(raw['upload']['path']).write_bytes(b'original')
    row=run('upload-existing',mode='agent',allow=False,arguments=raw,sources=sources)
    assert row['ssh_audit'][0]['exit_code']!=0 and Path(raw['upload']['path']).read_bytes()==b'original'
    for case,source in [('denied','app.bin'),('unbound','app.bin'),('credential','.env'),('escape','../app.bin'),('link','alias'),('missing','absent')]:
     args=upload(case,source=source)
     row=run('upload-'+case,mode='request' if case=='denied' else 'agent',allow=False,
             arguments=args,unbound=case=='unbound',sources=sources)
     assert not row['ssh_audit'] and not Path(args['upload']['path']).exists(),row
     if case=='denied':assert len(row['data']['prompts'])==1
    for fault in ('unknown',None):
     args=upload('repeat-'+str(fault),source='app.bin')
     row=run('upload-repeat-'+str(fault),mode='agent',arguments=args,allow=False,sources=sources,
             remaining=[args],fault=fault)
     assert not row['data']['prompts'] and len(row['ssh_audit'])==1 and Path(args['upload']['path']).read_bytes()==package,row
   row=run('unbound-query',mode='agent',allow=False,unbound=True,remaining=['printf SECOND_SSH_CALL | wc -c'])
   assert not row['data']['prompts'] and len(row['ssh_audit'])==2,row
   assert len({x['grant_id'] for x in row['ssh_audit']})==2,row
   assert all(x['state']=='returned' and x['exit_code']==0 for x in row['ssh_audit']),row
   outputs=[json.loads(x['content']).get('output','') for x in row['data']['messages'] if x['role']=='tool']
   assert any(x.strip()=='15' for x in outputs),outputs
   row=run('blocked',mode='agent',command='sudo true',allow=False)
   assert not row['data']['prompts'] and not row['ssh_audit'],row
   path=Path('/tmp')/('dunlin-write-'+uuid.uuid4().hex+'.txt')
   def write(offset,data):
    return dict(target='docker-sshd',write=dict(path=str(path),offset=offset,text=data),timeout_ms=5000)
   def check_parts(case,first,remaining,expected):
    row=run(case,mode='agent',arguments=first,remaining=remaining,allow=False)
    assert not row['data']['prompts'],row['data']['prompts']
    assert len(row['ssh_audit'])==len(remaining)+1,row['ssh_audit']
    assert len({entry['grant_id'] for entry in row['ssh_audit']})==len(remaining)+1
    assert all(entry['state']=='returned' and entry['exit_code']==0 for entry in row['ssh_audit']),row['ssh_audit']
    assert path.read_bytes()==expected and path.stat().st_mode&0o777==0o600
    return row
   with tempfile.TemporaryDirectory(prefix='upload-',dir='/tmp') as staging:
    flat=path
    folder=Path(staging)/'public'
    folder.mkdir(mode=0o755)
    path=folder/'photo-viewer.js'
    marker=Path(staging)/'unexpected'
    def document(op,body,tail=''):
     command=f"cat {op} {path} <<'CHUNK_END'\n{body}CHUNK_END{tail}"
     return dict(target='docker-sshd',command=command,timeout_ms=30000)
    first="const label = '库存批次';\n" + "const x = 3; // 100%\n"*230
    last=f"// $(touch {marker})\n"+'const name = `file-${id}`;\n'
    verify=f'\n\nwc -c {path} && sha256sum {path}'
    content=(first+last).encode()
    row=check_parts('document',document('>',first),[document('>>',last,verify),write(len(content),'end')],content+b'end')
    output=[json.loads(m['content']).get('output','') for m in row['data']['messages'] if m['role']=='tool']
    expected=f'{len(content)} {path}\n{hashlib.sha256(content).hexdigest()}  {path}\n'
    assert any(text.endswith(expected) for text in output),output
    assert not marker.exists()
    row=run('document-existing',mode='agent',arguments=document('>',first),allow=False)
    assert not row['data']['prompts'] and row['job_status']['exit_code']!=0 and path.read_bytes()==content+b'end'
    path.unlink()
    folder.rmdir()
    folder.symlink_to(staging)
    row=run('document-link',mode='agent',arguments=document('>',first),allow=False)
    assert not row['data']['prompts'] and row['job_status']['exit_code']!=0 and not path.exists()
    folder.unlink()
    folder.mkdir()
    folder.chmod(0o777)
    row=run('document-shared',mode='agent',arguments=document('>',first),allow=False)
    assert not row['data']['prompts'] and row['job_status']['exit_code']!=0 and not path.exists()
    path=flat
    print('PASS literal upload, exact bytes, same-file checks, receipt continuation, collision and parent protections')
   try:
    first='A'*12000
    last="literal $HOME ' `id` % 文本"+chr(10)
    check_parts('three-parts',write(0,first),[write(12000,'second'),write(12006,last)],(first+'second'+last).encode())
    row=run('existing',mode='agent',arguments=write(0,'overwrite'),allow=False)
    assert row['job_status']['exit_code']!=0 and path.read_bytes()==(first+'second'+last).encode()
    path.unlink()
    def append(data):
     return dict(target='docker-sshd',command="printf '%s' '"+data+"' >> "+str(path),timeout_ms=5000)
    check_parts('legacy',append(first),[append('b'),append('c')],(first+'bc').encode())
    path.unlink()
    check_parts('same-bytes',write(0,'a'),[write(1,'a')],b'aa')
    path.unlink()
    row=run('old-receipt',mode='agent',arguments=write(0,'a'),remaining=[write(1,'b')],allow=False,fault='old-receipt')
    assert not row['data']['prompts'] and len(row['ssh_audit'])==2 and path.read_bytes()==b'ab'
    path.unlink()
    for fault in ('unknown','failed','duplicate','implicit-repeat','replace','tamper'):
     follow=append('a') if fault=='implicit-repeat' else write(0 if fault=='duplicate' else 1,'b')
     row=run(fault,mode='agent',arguments=write(0,'a'),remaining=[follow],allow=False,fault=fault)
     assert not peer.remaining and not row['data']['prompts'],row
     if fault in ('replace','tamper'):
      assert len(row['ssh_audit'])==2 and row['job_status']['exit_code']==74,row
     else:
      assert len(row['ssh_audit'])==1,row
     assert path.read_bytes()==(b'z' if fault=='tamper' else b'a')
     path.unlink()
    row=run('wrong-offset',mode='agent',arguments=write(99,'x'),allow=False)
    assert not row['ssh_audit'] and not path.exists()
    row=run('manual',mode='request',arguments=write(0,'x'),allow=False)
    assert row['data']['prompts']==['ssh_exec'] and not row['ssh_audit'] and not path.exists()
    row=run('mixed',mode='request',command='echo data > '+str(path)+' && rm '+str(path),allow=False)
    assert row['data']['prompts']==['ssh_exec'] and not row['ssh_audit'] and not path.exists()
    row=run('ordinary-compound',mode='agent',allow=False,
            command='for v in first second; do printf "%s" "$v"; done > '+str(path))
    assert not row['data']['prompts'] and len(row['ssh_audit'])==1 and row['job_status']['exit_code']==0,row
    assert path.read_bytes()==b'firstsecond'
    path.unlink()
    victim=root/'victim'
    victim.write_text('preserved')
    path.symlink_to(victim)
    row=run('link',mode='agent',arguments=write(0,'overwrite'),allow=False)
    assert row['job_status']['exit_code']!=0 and victim.read_text()=='preserved'
    assert not errors,errors
   finally:
    if path.is_symlink() or path.exists():path.unlink()
   print('PASS signed broker, 2 x 3 chunks, zero prompts, exact bytes, distinct grants, offset, collision, link, manual denial and mixed command')
   sys.exit(0)
  for mode in ['request','agent','full-access']:
   row=run(mode+'-hostname',mode=mode);assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0,row
   assert row['data']['prompts'].count('ssh_exec')==(1 if mode=='request' else 0),row
   audit=row['ssh_audit'];assert len(audit)==1 and audit[0]['state']=='returned' and audit[0]['ssh_spawned']==1 and audit[0]['exit_code']==0 and len(audit[0]['output_sha256'])==64,row
   receipts=[json.loads(x['content']) for x in row['data']['messages'] if x['role']=='tool'];output=next(x['output'] for x in receipts if 'output' in x)
   assert output.strip() and audit[0]['output_sha256']==hashlib.sha256(output.encode()).hexdigest(),row
   assert audit[0]['identity']==str(key) and audit[0]['known_hosts']==str(known) and audit[0]['host']=='127.0.0.1' and audit[0]['port']==port and audit[0]['user']=='root',row
   assert [x['event'] for x in row['ssh_events']]==['admitted','returned'],row
  for mode in ['request','agent','full-access']:
   row=run(mode+'-unbound',mode=mode,unbound=True)
   assert row['job_status']['state']=='completed' and row['job_status']['exit_code']==0,row
   assert row['data']['prompts'].count('ssh_exec')==(1 if mode=='request' else 0),row
  for mode in ['request','agent','full-access']:
   row=run(mode+'-two-calls',mode=mode,remaining=['printf SECOND_SSH_CALL']);assert row['job_status']['state']=='completed',row
   assert row['data']['prompts'].count('ssh_exec')==(2 if mode=='request' else 0),row
   assert len(row['ssh_audit'])==2 and len({x['grant_id'] for x in row['ssh_audit']})==2 and all(x['state']=='returned' for x in row['ssh_audit']),row
  row=run('duplicate-admission',command='printf DUNLIN_SSH_ONCE; sleep 1',duplicate=True)
  assert row['duplicate_exit']==126 and row['job_status']['state']=='completed' and len(row['ssh_audit'])==1 and row['ssh_audit'][0]['state']=='returned',row
  outputs=[json.loads(x['content']).get('output','') for x in row['data']['messages'] if x['role']=='tool'];assert sum(x.count('DUNLIN_SSH_ONCE') for x in outputs)==1,row
  row=run('target-changed-during-review',mutate=True);assert not row['ssh_audit'] and row['job_status'] is None and 'changed since turn start' in json.dumps(row),row
  for problem in ['missing','identifier','entitlements']:
   row=run('helper-'+problem,signature_fault=problem)
   assert not row['ssh_audit'] and row['job_status'] is None and 'Signed dunlin-ssh-broker unavailable' in json.dumps(row),row
  row=run('manual-deny',allow=False);assert not row['ssh_audit'] and row['job_status'] is None,row
  row=run('unregistered',arguments=dict(target='not-registered',command='hostname',timeout_ms=5000));assert not row['ssh_audit'] and not row['data']['prompts'] and '远程主机' in json.dumps(row,ensure_ascii=False),row
  row=run('free-host-rejected',arguments=dict(target='docker-sshd',command='hostname',timeout_ms=5000,host='example.test'));assert not row['ssh_audit'] and not row['data']['prompts'],row
  row=run('missing-known',missing_known=True);assert not row['ssh_audit'] and 'known_hosts path is missing' in json.dumps(row),row
  row=run('remote-nonzero',command='exit 7');assert row['job_status']['exit_code']==7 and row['ssh_audit'][0]['state']=='returned',row
  row=run('remote-shell',command='printf DUNLIN_SSH_SIGNED_BROKER; hostname');assert 'DUNLIN_SSH_SIGNED_BROKER' in json.dumps(row) and row['job_status']['state']=='completed',row
  for case,cancel in [('cancel',True),('deadline',False)]:
   row=run(case,command='sleep 30',cancel=cancel);assert row['job_status']['state']=='unknown' and row['ssh_audit'][0]['state']=='unknown',row
  row=run('admission-failure',fault='admission');assert not row['ssh_audit'] and row['job_status'] is None,row
  row=run('settlement-failure',fault='settlement');assert row['job_status']['state']=='unknown' and row['ssh_audit'][0]['state']=='admitted',row
  assert not errors,errors
 finally:peer.shutdown();save()
print('PASS actual Docker sshd + signed production broker/registry/three modes/audit/negative and unknown seams; LAN endpoint not endorsed')
