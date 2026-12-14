#!/usr/bin/env python3
"""Production C tool chain, finite local model, signed existing helper/broker.
Does not approve live-model commands or run Docker lifecycle/effect actions.
"""
import argparse,hashlib,http.server,json,os,subprocess,threading
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
p=argparse.ArgumentParser(description=__doc__);p.add_argument('sdk',type=Path);p.add_argument('host',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);a=p.parse_args();root=a.scratch.resolve();root.mkdir();sdk=SDK(a.sdk);rows=[];errors=[]
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def do_POST(self):
  q=json.loads(self.rfile.read(int(self.headers['Content-Length'])));peer=self.server
  try:
   assert not q['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2'),'Discovery must not invoke a reviewer'
   assert 'DUNLIN_HOST_FACTS_L0' in q['messages'][0]['content']
   names=[x['function']['name'] for x in q['tools']];assert 'capabilities' in names and 'probe_readonly' in names
   n=sum(x['role']=='tool' for x in q['messages']);name,args=peer.actions[n] if n<len(peer.actions) else (None,None)
   message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-'+str(n),type='function',function=dict(name=name,arguments=json.dumps(args)))]) if name else dict(role='assistant',content='Discovery fixture completed')
   raw=wire(dict(choices=[dict(index=0,message=message,finish_reason='tool_calls' if name else 'stop')]))
   self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
  except Exception as e:errors.append(str(e));self.send_error(500,str(e))
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
 threading.Thread(target=peer.serve_forever,daemon=True).start()
 try:
  for mode in ['request','agent','full-access']:
   owned=root/mode;work=owned/'work';state=owned/'state';work.mkdir(parents=True);state.mkdir(mode=0o700);(work/'note.txt').write_text('OWNED_DISCOVERY_WORKSPACE\n')
   s=sdk.lib.dc_open(os.fsencode(state));assert s;assert sdk.lib.dc_add_chat(s,b'owned',b'Owned discovery integration',os.fsencode(work));sdk.get(s,'permissions.set',chat='owned',mode=mode);sdk.lib.dc_close(s)
   peer.actions=[('capabilities',{}),('capabilities',dict(query='arch')),('capabilities',dict(query='git.version')),('capabilities',dict(query='git.version')),('probe_readonly',dict(program='/bin/cat',argv=['note.txt'])),('capabilities',dict(query='docker.version')),('capabilities',dict(query='docker.compose')),('capabilities',dict(query='docker.info')),('capabilities',dict(query='docker.socket')),('capabilities',{})]
   (owned/'config.json').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-discovery',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=32,max_calls=32,max_output_bytes=131072,tool_timeout_ms=10000)))
   (owned/'input.txt').write_text('Observe only the predeclared owned discovery fixture.')
   cmd=[str(a.host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),'deny'];r=subprocess.run(cmd,capture_output=True,text=True,timeout=45);assert not r.returncode,(r.returncode,r.stderr)
   data=json.loads(r.stdout);row=dict(mode=mode,command=cmd,exit_code=r.returncode,data=data);rows.append(row);a.report.write_text(json.dumps(dict(rows=rows,errors=errors),indent=2)+'\n');assert data['result']['status']=='completed' and data['prompts']==[],row
   receipts=[json.loads(x['content']) for x in data['messages'] if x['role']=='tool'];assert len(receipts)==10,row;assert all(x.get('state') in [None,'declared','ok'] for x in receipts),receipts;assert receipts[3]['cacheHit'];assert 'OWNED_DISCOVERY_WORKSPACE' in receipts[4]['output'] and receipts[4]['inputSnapshot']
   with sqlite3.connect('file:'+str(state/'conversations.sqlite')+'?mode=ro',uri=True) as db:
    row['audit']=db.execute('SELECT layer,query,action,receipt,probe_starts FROM discovery_audit ORDER BY id').fetchall();assert db.execute('SELECT count(*) FROM grant_records').fetchone()[0]==0
   assert all(x[4]==0 for x in row['audit'] if x[0]=='L0.returned');assert sum(x[4] for x in row['audit'] if x[0]=='L1a.returned')==1;assert sum(x[4] for x in row['audit'] if x[0]=='L1b.returned')==4
   assert all('OWNED_DISCOVERY_WORKSPACE' not in x[2]+x[3] for x in row['audit'])
   a.report.write_text(json.dumps(dict(rows=rows,errors=errors),indent=2)+'\n')
  assert not errors,errors;print('PASS request/agent/full-access actual discovery tool assembly, fixed helper/broker reads, no reviewer/manual grant, TTL cache and summary-only audit')
 finally:peer.shutdown()
