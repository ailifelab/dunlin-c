"""Native production Swift lifecycle, real C review/controls, owned local model.
No external model, credential, user chat or frozen identity implementation edits.
"""
import argparse, ctypes as C, hashlib, http.server, json, os, subprocess, sys, threading, time, traceback
from pathlib import Path
from desktop_skill_draft_management import SDK, wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--observe-panel',action='store_true');a=p.parse_args()
root=a.scratch.resolve();root.mkdir();data=root/'data';work=root/'work';home=root/'home'
for d in [data,work,home]:d.mkdir(mode=0o700)
sdk=SDK(a.sdk);lib=sdk.lib;P,S=C.c_void_p,C.c_char_p
for n,args,res in [('dc_identity_open',[S],P),('dc_identity_request',[P,S],P),('dc_identity_close',[P],None)]:getattr(lib,n).argtypes=args;getattr(lib,n).restype=res
catalog=lib.dc_identity_open(os.fsencode(data));assert catalog
rows=sdk.take(lib.dc_identity_request(catalog,wire(dict(op='create',id='owned-b',name='Owned B',kind='person',members=[]))));assert rows['ok'],rows
identities=rows['data'];lib.dc_identity_close(catalog)
steps={};requests=[];reviews=[];errors=[]
def save():a.report.write_text(json.dumps(dict(requests=requests,reviews=reviews,errors=errors),ensure_ascii=False,indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  try:
   q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));assert not self.headers.get('Authorization')
   is_review=q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2')
   if is_review:
    source=json.loads(q['messages'][-1]['content']);assert set(source)=={'action','riskClass','user'} and source['riskClass']=='workspace-write';assert not q.get('tools');assert q.get('max_tokens',q.get('max_completion_tokens'))==256
    assert 'UNTRUSTED_BODY_NATIVE_' not in json.dumps(source),source
    phase=source['user'].removeprefix('native ');reviews.append(dict(phase=phase,source=source));save();(root/('review-started-'+phase)).touch()
    if phase in ['stop-review','grant-cancel','identity-switch']:
     deadline=time.monotonic()+10
     while not (root/('release-'+phase)).exists() and time.monotonic()<deadline:time.sleep(.01)
     assert (root/('release-'+phase)).exists(),'native cancellation never released held review'
    answer=dict(decision='ask' if phase=='panel-cancel' else 'allow',reason='owned native lifecycle fixture')
    message=dict(role='assistant',content=json.dumps(answer));finish='stop'
   else:
    users=[x['content'] for x in q['messages'] if x['role']=='user'];prompt=users[-1] if users else ''
    if not q.get('tools') or not isinstance(prompt,str) or not prompt.startswith('native '):
     message=dict(role='assistant',content='Owned native lifecycle');finish='stop';phase='auxiliary-title'
    else:
     phase=prompt.removeprefix('native ');n=steps.get(phase,0);steps[phase]=n+1;requests.append(dict(phase=phase,step=n));save()
     if n<2:
      target=work/'effect.txt';args=dict(path='effect.txt',text='UNTRUSTED_BODY_NATIVE_'+phase,expected_sha256=hashlib.sha256(target.read_bytes()).hexdigest() if target.exists() else 'new')
      message=dict(role='assistant',content=None,tool_calls=[dict(id=phase+'-'+str(n),type='function',function=dict(name='write_file',arguments=json.dumps(args)))]);finish='tool_calls'
     else:message=dict(role='assistant',content='DONE '+phase);finish='stop'
   if q.get('stream'):
    self.send_response(200);self.send_header('Content-Type','text/event-stream');self.end_headers()
    for i,call in enumerate(message.get('tool_calls',[])):call['index']=i
    self.wfile.write(b'data: '+wire(dict(choices=[dict(index=0,delta=message,finish_reason=finish)]))+b'\n\ndata: [DONE]\n\n');self.wfile.flush()
   else:
    b=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)]));self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
  except (BrokenPipeError,ConnectionResetError):pass
  except Exception:errors.append(traceback.format_exc());save()
  finally:
   if 'is_review' in locals() and is_review and 'phase' in locals():(root/('review-ended-'+phase)).touch()
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
 try:
  for row in identities:
   s=lib.dc_open(os.fsencode(row['directory']));assert s
   model=dict(id='owned-model',name='Owned lifecycle model',endpoint=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-lifecycle',protocolName='chat',maxOutput=512,authentication='none')
   sdk.get(s,'config.save',revision=0,providers=[],models=[model]);assert lib.dc_add_chat(s,b'owned-chat',b'Owned model review lifecycle',os.fsencode(work));sdk.get(s,'chats.update',id='owned-chat',field='model',value='owned-model');sdk.get(s,'permissions.set',chat='owned-chat',mode='agent');lib.dc_close(s)
  cmd=[str(a.host.resolve()),'--data-dir',str(data),'--fixture-root',str(root)]+(['--observe-panel'] if a.observe_panel else [])
  proc=subprocess.Popen(cmd,env=dict(os.environ,HOME=str(home)),stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True);(root/'host.pid').write_text(str(proc.pid));print('Owned native host PID',proc.pid,flush=True)
  stdout,stderr=proc.communicate(timeout=180);a.report.with_suffix('.stdout.log').write_text(stdout);a.report.with_suffix('.stderr.log').write_text(stderr or '(empty)\n');assert proc.returncode==0,(proc.returncode,stdout,stderr)
  assert not errors,errors
  expected=['baseline','stop-review','after-stop','grant-cancel','after-grant-cancel','panel-cancel','after-panel-cancel','identity-switch','identity-b','identity-a-again']
  assert [x['phase'] for x in reviews]==expected,reviews
  assert (root/'native-finished').exists();assert (work/'effect.txt').read_text()=='UNTRUSTED_BODY_NATIVE_identity-a-again'
  stored=[]
  for row in identities:
   with sqlite3.connect('file:'+str(Path(row['directory'])/'conversations.sqlite')+'?mode=ro',uri=True) as db:
    stored.append(dict(identity=row['id'],grants=db.execute('SELECT id,status,allowed FROM grant_records ORDER BY id').fetchall(),audit=db.execute('SELECT risk,via,decision,reason FROM grant_risk_v2 ORDER BY grant_id').fetchall()))
  save();j=json.loads(a.report.read_text());j.update(exit_code=proc.returncode,command=cmd,stored=stored,host_sha256=hashlib.sha256(a.host.read_bytes()).hexdigest(),sdk_sha256=hashlib.sha256(a.sdk.read_bytes()).hexdigest());a.report.write_text(json.dumps(j,ensure_ascii=False,indent=2)+'\n')
  print('PASS native Stop, exact-grant cancel, actual panel cancel, in-flight A->B->A, late allow no effects; ten distinct review rounds, successful rounds reused one review for two writes',flush=True)
 finally:
  for phase in ['stop-review','grant-cancel','identity-switch']:(root/('release-'+phase)).touch()
  peer.shutdown()
