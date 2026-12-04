#!/usr/bin/env python3
"""Actual SDK/SQLite/HTTP capability observation. Fixture transport, no real model.

Exercises trusted native entry vs ordinary config, route/late/version/storage
boundaries. No credentials, tools, original app state or external network.
"""
import argparse
import ctypes as C
import http.server
import json
from pathlib import Path
import sqlite3
import threading

p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('output',type=Path);args=p.parse_args()
root=Path(__file__).resolve().parents[1];out=args.output.resolve();assert root/'build' in out.parents
assert not out.exists();out.mkdir(parents=True);data=out/'data';data.mkdir(mode=0o700)
(out/'OWNER').write_text('Capability actual SDK/HTTP fixture contract; no real service/model/user data. Parent archives/removes.\n')
lib=C.CDLL(str(args.sdk.resolve()));P,S=C.c_void_p,C.c_char_p
for name,arguments,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_workspace_request',[P,S],P),('dc_free',[P],None),('dc_probe_model_capabilities',[P,S,C.c_int64,S,P],P)]:
 fn=getattr(lib,name);fn.argtypes=arguments;fn.restype=result
store=lib.dc_open(str(data).encode());assert store
# A second canonical writer is forbidden. The late-reply case below injects
# an independent SQLite change, not a second supported native writer.
assert not lib.dc_open(str(data).encode())
requests=[];http_records=[];arrived=threading.Event();release=threading.Event();delay=False
class Catalog(http.server.BaseHTTPRequestHandler):
 def log_message(self,*unused):pass
 def do_GET(self):
  assert self.path=='/v1/models' and not self.headers.get('Authorization')
  http_records.append({'method':'GET','path':self.path})
  if delay:arrived.set();assert release.wait(10)
  body=json.dumps({'data':[{'id':'fixture-model','context_window':65536,'input_token_limit':32768,
     'max_output_tokens':2048,'model_revision':'fixture-model@1','tokenizer_revision':'fixture-tokenizer@1',
     'input_modalities':['text','image']}]}).encode()
  self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
 def do_POST(self):raise AssertionError('Inventory must never dispatch a model request')
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Catalog);threading.Thread(target=server.serve_forever,daemon=True).start()
def decode(raw):
 assert raw
 try:return json.loads(C.string_at(raw))
 finally:lib.dc_free(raw)
def request(op,handle=None,**kw):
 if handle is None:handle=store
 body=dict(op=op,**kw);v=decode(lib.dc_workspace_request(handle,json.dumps(body).encode()));requests.append({'request':body,'reply':v});return v
def ok(op,**kw):
 v=request(op,**kw);assert v['ok'],v;return v.get('data')
def observe(revision):return decode(lib.dc_probe_model_capabilities(store,b'owned-observed',revision,None,None))
try:
 endpoint='http://127.0.0.1:'+str(server.server_port)+'/v1'
 model={'id':'owned-observed','name':'Observed fixture','model':'fixture-model','endpoint':endpoint,
        'protocolName':'chat','authentication':'none','maxOutput':128,'contextReserve':128}
 registry=ok('config.list');registry=ok('config.save',revision=registry['revision'],models=[model],providers=[])
 # Arbitrary JSON cannot publish a service-origin receipt, even with valid-looking facts.
 fake={'schemaVersion':1,'source':{'kind':'service_reported','revision':'FORGED_OBSERVATION_SENTINEL','observedAt':1}}
 forged=dict(model,capabilitiesRecord=fake,capabilitiesRevision='f'*64)
 registry=ok('config.save',revision=registry['revision'],models=[forged],providers=[])
 assert 'capabilitiesRecord' not in registry['models'][0] and 'FORGED' not in json.dumps(registry)
 result=observe(registry['revision']);assert result['ok'] and result['capabilitiesStored'],result
 registry=result['registry'];actual=registry['models'][0];record=actual['capabilitiesRecord'];stamp=actual['capabilitiesRevision']
 assert record['schemaVersion']==1 and record['binding']['modelID']=='fixture-model'
 assert record['source']['kind']=='service_reported' and record['source']['observedAt']>0
 assert record['modelRevision']=='fixture-model@1' and record['tokenizerRevision']=='fixture-tokenizer@1'
 assert record['contextLimit']==65536 and record['inputLimit']==32768 and record['outputLimit']==2048
 assert record['inputModalities']==['text','image'] and len(stamp)==64
 assert (actual['contextLimit'],actual['inputLimit'],actual['advertisedOutputLimit'])==(65536,32768,2048)
 for field,value in [('contextLimit',131072),('inputLimit',4096),('advertisedOutputLimit',4096),('inputModalities',['text'])]:
  reply=request('config.save',revision=registry['revision'],models=[dict(actual,**{field:value})],providers=[])
  assert not reply['ok'] and reply['error']=='configuration_capabilities_readonly',reply
 assert ok('config.list')==registry
 # A forged read-only echo is ignored, and a real rename keeps the exact observed record.
 registry=ok('config.save',revision=registry['revision'],models=[dict(actual,name='Renamed',capabilitiesRecord=fake,capabilitiesRevision='f'*64)],providers=[])
 assert registry['models'][0]['capabilitiesRevision']==stamp and registry['models'][0]['capabilitiesRecord']==record
 before_http=len(http_records);stale=observe(registry['revision']-1);assert not stale['ok'] and len(http_records)==before_http
 # Observed read-only projections must not poison the import merge validator.
 plan=ok('config.preview',source=json.dumps({'base_url':endpoint,'model':'imported-fixture','protocol':'chat'}))
 imported=ok('config.apply',plan=plan['plan'],confirmed=True)
 assert len(imported['models'])==2 and next(x for x in imported['models'] if x['id']==model['id'])['capabilitiesRevision']==stamp
 registry=ok('config.save',revision=imported['revision'],models=[next(x for x in imported['models'] if x['id']==model['id'])],providers=[])
 portable=ok('config.preview',source=json.dumps({'format':'dunlin.config','version':1,'models':registry['models'],'providers':[]}))
 assert 'capabilitiesRecord' not in portable['models'][0] and portable['models'][0]['id']!=model['id']
 combined=ok('config.apply',plan=portable['plan'],confirmed=True)
 copied=next(x for x in combined['models'] if x['id']!=model['id'])
 assert 'capabilitiesRecord' not in copied and copied['contextSource']=='导入配置声明（尚未联调核验）'
 registry=ok('config.save',revision=combined['revision'],models=[next(x for x in combined['models'] if x['id']==model['id'])],providers=[])
 # Canonical route change preserves NEW declarations and permanently invalidates the old receipt.
 manual=dict(model,model='replacement-model',contextLimit=16384,inputLimit=8192,advertisedOutputLimit=1024,inputModalities=['text'])
 changed=ok('config.save',revision=registry['revision'],models=[manual],providers=[])
 manual_row=changed['models'][0]
 assert (manual_row['contextLimit'],manual_row['inputLimit'],manual_row['advertisedOutputLimit'])==(16384,8192,1024),manual_row
 assert manual_row['inputModalities']==['text'] and 'capabilitiesRecord' not in manual_row
 restored=ok('config.save',revision=changed['revision'],models=[dict(manual_row,model='fixture-model')],providers=[])
 assert 'capabilitiesRecord' not in restored['models'][0],restored
 refreshed=observe(restored['revision']);assert refreshed['capabilitiesStored'],refreshed
 registry=refreshed['registry']
 # Actual late callback: independent SQLite fault writer while GET is pending.
 delay=True;returned=[]
 worker=threading.Thread(target=lambda:returned.append(observe(registry['revision'])));worker.start();assert arrived.wait(10)
 with sqlite3.connect(data/'conversations.sqlite') as db:
  assert db.execute("UPDATE configuration_registry SET models=json_set(models,'$[0].model','replacement-model'),revision=revision+1 WHERE singleton=1 AND revision=?",(registry['revision'],)).rowcount==1
 release.set();worker.join(10);assert not worker.is_alive()
 assert returned[0]['ok'] and not returned[0]['capabilitiesStored'] and returned[0]['capabilityError']=='configuration_revision_conflict'
 current=ok('config.list');row=current['models'][0]
 assert not row.get('contextLimit') and not row.get('inputLimit') and not row.get('advertisedOutputLimit') and 'capabilitiesRecord' not in row
 assert row.get('capabilityIssue')
 # New manual declarations survive route changes; restoring an old route does not revive an old receipt.
 current=ok('config.save',revision=current['revision'],models=[manual],providers=[])
 manual_row=current['models'][0]
 assert (manual_row['contextLimit'],manual_row['inputLimit'],manual_row['advertisedOutputLimit'])==(16384,8192,1024),manual_row
 assert manual_row['inputModalities']==['text'] and 'capabilitiesRecord' not in manual_row
 restored=dict(manual_row,model='fixture-model')
 current=ok('config.save',revision=current['revision'],models=[restored],providers=[])
 assert 'capabilitiesRecord' not in current['models'][0],current
 # Back to the original route, then force writer failure after a real successful GET.
 delay=False
 current=ok('config.save',revision=current['revision'],models=[model],providers=[])
 with sqlite3.connect(data/'conversations.sqlite') as db:
  before_rows=db.execute('select * from configuration_model_capabilities').fetchall()
  db.execute("CREATE TRIGGER owned_capability_failure BEFORE INSERT ON configuration_model_capabilities BEGIN SELECT RAISE(ABORT,'owned fault'); END")
 baseline=ok('config.list');failed=observe(baseline['revision']);assert failed['ok'] and not failed['capabilitiesStored'],failed
 assert ok('config.list')==baseline
 with sqlite3.connect(data/'conversations.sqlite') as db:
  assert db.execute('select * from configuration_model_capabilities').fetchall()==before_rows
  db.execute('DROP TRIGGER owned_capability_failure')
 # Refresh is a new fact version, then deleting its profile removes only its receipt.
 final=observe(baseline['revision']);assert final['capabilitiesStored'],final
 # A data root with the earlier three-column record table migrates without losing facts.
 lib.dc_close(store);store=None
 with sqlite3.connect(data/'conversations.sqlite') as db:
  db.executescript('CREATE TABLE owned_legacy_caps(model TEXT PRIMARY KEY,record TEXT NOT NULL,fingerprint TEXT NOT NULL);'
    'INSERT INTO owned_legacy_caps SELECT model,record,fingerprint FROM configuration_model_capabilities;'
    'DROP TABLE configuration_model_capabilities;ALTER TABLE owned_legacy_caps RENAME TO configuration_model_capabilities;')
 store=lib.dc_open(str(data).encode());assert store
 migrated=ok('config.list');assert migrated==final['registry'],migrated
 registry=ok('config.save',revision=final['registry']['revision'],models=[],providers=[])
 with sqlite3.connect(data/'conversations.sqlite') as db:
  assert db.execute('select count(*) from configuration_model_capabilities').fetchone()[0]==0
 assert registry['models']==[] and all(x['method']=='GET' for x in http_records)
 result={'pass':True,'HTTP_fixture_GETs':http_records,'no_model_POST_no_credentials_no_user_state':True,
         'initial_observation':record,'initial_fingerprint':stamp,'late_result':returned[0],
         'storage_failure_result':failed,'requests':requests}
 (out/'result.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
 print('PASS actual SDK: bound service facts, JSON forgery refused, immutable limits, late route/CAS, rollback and orphan cleanup; GET fixture only')
finally:
 release.set();server.shutdown();lib.dc_close(store)
