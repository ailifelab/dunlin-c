#!/usr/bin/env python3
"""Observe the actual desktop registry on a caller-owned empty data root.

No transport, model, credential, platform grant or original app-data access.
Legacy service-source scalars must not follow a changed connection in place.
"""
import argparse
import ctypes as C
import hashlib
import json
from pathlib import Path

p=argparse.ArgumentParser()
p.add_argument('sdk',type=Path)
p.add_argument('output',type=Path)
args=p.parse_args()
root=Path(__file__).resolve().parents[1]
out=args.output.resolve();assert root/'build' in out.parents
assert not out.exists(),'Use a new owned data root; never overwrite an earlier run'
out.mkdir(parents=True)
(out/'OWNER').write_text('Actual C SDK isolated capability-binding regression; no model/credentials/user data. Parent archives/removes.\n')
(out/'data').mkdir(mode=0o700)
lib=C.CDLL(str(args.sdk.resolve()));P,S=C.c_void_p,C.c_char_p
for name,arguments,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_workspace_request',[P,S],P),('dc_free',[P],None)]:
 fn=getattr(lib,name);fn.argtypes=arguments;fn.restype=result
store=lib.dc_open(str(out/'data').encode());assert store
requests=[]
def req(op,**kw):
 body=dict(op=op,**kw);raw=lib.dc_workspace_request(store,json.dumps(body).encode());assert raw
 try:value=json.loads(C.string_at(raw))
 finally:lib.dc_free(raw)
 requests.append({'request':body,'reply':value})
 assert value['ok'],value
 return value.get('data')
try:
 registry=req('config.list')
 model={'id':'owned-capability-binding','name':'Owned stale capability regression','endpoint':'http://127.0.0.1:1/v1',
        'model':'old-wire-model','protocolName':'chat','maxOutput':128,'contextReserve':128}
 registry=req('config.save',revision=registry['revision'],models=[model],providers=[])
 registry=req('config.capabilities',id=model['id'],revision=registry['revision'],contextLimit=65536,
              inputLimit=32768,outputLimit=2048,source='provider-model-inventory')
 old=registry['models'][0]
 assert old['contextLimit']==65536 and old['inputLimit']==32768 and old['advertisedOutputLimit']==2048
 changed=dict(old,endpoint='http://127.0.0.1:2/v1',model='new-wire-model')
 registry=req('config.save',revision=registry['revision'],models=[changed],providers=[])
 actual=registry['models'][0]
 stale={key:actual.get(key) for key in ['contextLimit','inputLimit','advertisedOutputLimit','contextSource']}
 passed=all(actual.get(key) in (None,0) for key in ['contextLimit','inputLimit','advertisedOutputLimit'])
 record={'pass':passed,'sdk_sha256':hashlib.sha256(args.sdk.read_bytes()).hexdigest(),
         'old_model':old,'new_model':actual,'stale_fields':stale,'requests':requests,
         'scope':'Actual C registry with injected synthetic metadata. No real service/model/native UI claim.'}
 (out/'result.json').write_text(json.dumps(record,ensure_ascii=False,indent=2)+'\n')
 print(json.dumps({'pass':passed,'stale_fields':stale},ensure_ascii=False))
 raise SystemExit(0 if passed else 1)
finally:lib.dc_close(store)
