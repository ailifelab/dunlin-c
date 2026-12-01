#!/usr/bin/env python3
"""Finder metadata cannot invalidate code assets; code tampering still fails closed."""
import ctypes as C,json,pathlib,shutil,sys,tempfile
library,original,node=map(lambda x:pathlib.Path(x).resolve(),sys.argv[1:4])
manifest=json.loads((original/'assets.json').read_text())
assert not any(pathlib.PurePosixPath(x['path']).name=='.DS_Store' for x in manifest['files']), 'mutable Finder metadata must not enter immutable code identity'
lib=C.CDLL(str(library));P,S=C.c_void_p,C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_extensions_call',[P,S,P],P)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
with tempfile.TemporaryDirectory(prefix='dunlin-asset-metadata-') as temp:
 root=pathlib.Path(temp);assets=root/'assets';shutil.copytree(original,assets)
 metadata=assets/'toolchain/node_modules/.DS_Store';metadata.write_bytes(b'owned Finder metadata before activation')
 state=root/'state';state.mkdir(mode=0o700);db=lib.dc_open(str(state).encode());assert db
 def req(op,**args):
  raw=lib.dc_extensions_call(db,json.dumps(dict(op=op,**args)).encode(),None);assert raw
  try:return json.loads(C.string_at(raw))
  finally:lib.dc_free(raw)
 try:
  assert req('extensions.assets',path=str(assets))['ok']
  metadata.write_bytes(b'owned Finder metadata changed after manifest generation')
  started=req('compat.enable',node=str(node));assert started['ok'],started
  assert started['data']['healthy'],started
  assert req('compat.disable')['ok']
  worker=assets/'hosts/node-dsh/worker.mjs';worker.write_bytes(worker.read_bytes()+b'\n// owned code tamper negative\n')
  denied=req('compat.enable',node=str(node));assert not denied['ok'] and denied['error']=='compatibility_assets_invalid',denied
 finally:lib.dc_close(db)
print('PASS mutable Finder metadata omitted; actual Node/Cordis activation succeeds; code tampering is rejected')
