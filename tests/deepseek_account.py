#!/usr/bin/env python3
"""Actual C PKCE/loopback state machine; isolated vault and Platform HTTP peer.

No real account/password, browser cookies or production credentials are used.
"""
import ctypes as C,hashlib,base64,http.client,json,pathlib,sys,tempfile,threading,time,urllib.parse
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P,S=C.c_void_p,C.c_char_p
Load=C.CFUNCTYPE(C.c_int,P,S,C.POINTER(P));Save=C.CFUNCTYPE(C.c_int,P,S,S);Http=C.CFUNCTYPE(P,P,S,S,S,S,C.POINTER(C.c_long))
class Vault(C.Structure):_fields_=[('user',P),('load',Load),('save',Save)]
class Transport(C.Structure):_fields_=[('user',P),('request',Http)]
for n,a,r in [('dc_deepseek_account_open',[S,C.POINTER(Vault),C.POINTER(Transport)],P),('dc_deepseek_account_request',[P,S],P),('dc_deepseek_account_cancel',[P],None),('dc_deepseek_account_close',[P],None),('dc_deepseek_account_reject',[P,S],C.c_int),('dc_deepseek_account_resolve',[P,S],P),('dc_deepseek_account_target',[S],C.c_int),('dc_free',[P],None)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
allocator=C.CDLL(None);allocator.strdup.argtypes=[S];allocator.strdup.restype=P
vault={};calls=[];fail_save=False;fail_load=False;mode='normal';handle=None;initial=None;errors=[];blocked=threading.Event();release=threading.Event()
@Load
def load(_,key,out):
 try:
  if fail_load:return 0
  if mode=='cancel-loading':lib.dc_deepseek_account_cancel(handle)
  value=vault.get(key.decode());out[0]=allocator.strdup(value.encode()) if value else None;return 1
 except BaseException as e:errors.append(repr(e));return 0
@Save
def save(_,key,value):
 try:
  name=key.decode()
  if fail_save and not name.endswith('-device'):return 0
  if value:vault[name]=value.decode()
  else:vault.pop(name,None)
  return 1
 except BaseException as e:errors.append(repr(e));return 0
@Http
def request(_,method,url,token,raw,status):
 global initial
 try:
  method,url=method.decode(),url.decode();body=json.loads(raw) if raw else None;calls.append((method,url));status[0]=200
  assert url.startswith('https://platform.deepseek.com/') or url=='https://api.deepseek.com/models'
  if url.endswith('/auth_init'):
   assert method=='POST' and token is None and body['code_challenge_method']=='S256' and len(body['code_challenge'])==43 and len(body['state'])==43
   assert body['locale'] in ['zh_CN','en_US'] and body['login_source']=='desktop';initial=body
   data=dict(authorize_url='https://platform.deepseek.com/dsh/authorize?authorize_id=owned',authorize_id='owned',expires_in=0.001 if mode=='expiry' else 600)
   if mode=='foreign-authorize':data['authorize_url']='https://foreign.invalid/dsh/authorize'
   if mode=='cancel-init':lib.dc_deepseek_account_cancel(handle)
  elif url.endswith('/auth_exchange'):
   assert body['redirect_uri']==initial['redirect_uri'] and body['code']=='owned-code' and len(body['device_id'])==36
   digest=base64.urlsafe_b64encode(hashlib.sha256(body['code_verifier'].encode()).digest()).decode().rstrip('=');assert digest==initial['code_challenge']
   if mode=='block-exchange':blocked.set();assert release.wait(5)
   data=dict(token='OWNED_ACCOUNT_TOKEN',authorized_url='https://platform.deepseek.com/dsh/authorized')
   if mode=='foreign-completion':data['authorized_url']='https://foreign.invalid/dsh/authorized'
   if mode=='invalid-token':data['token']='owned\ninvalid'
  elif url.endswith('/auth_cancel'):assert body['authorize_id']=='owned' and len(body['code_verifier'])==43;data={}
  elif url.endswith('/logout'):
   assert token==b'OWNED_ACCOUNT_TOKEN' and not any(v=='OWNED_ACCOUNT_TOKEN' for v in vault.values()),'local credential must be gone before remote logout'
   status[0]=503 if mode=='logout-fail' else 200;data={}
  elif url.endswith('/models'):
   if mode=='cancel-listing':lib.dc_deepseek_account_cancel(handle)
   assert method=='GET' and token==b'OWNED_ACCOUNT_TOKEN';data={'data':[{'id':'deepseek-flash','context_window':524288,'max_output_tokens':32768},{'id':'unknown-model'},{'id':'deepseek-v4-pro','client_requirements':{'deepseek-harness':{'min_version':'9.0.0'}}}]};status[0]=401 if mode=='listing401' else 200;return allocator.strdup(json.dumps(data).encode())
  else:raise AssertionError(url)
  return allocator.strdup(json.dumps({'code':0,'data':{'biz_code':0,'biz_data':data}}).encode())
 except BaseException as e:errors.append(repr(e));status[0]=500;return allocator.strdup(b'{}')
v=Vault(None,load,save);t=Transport(None,request)
def call(op,**kw):
 ptr=lib.dc_deepseek_account_request(handle,json.dumps(dict(op=op,**kw)).encode());assert ptr
 try:r=json.loads(C.string_at(ptr))
 finally:lib.dc_free(ptr)
 assert 'OWNED_ACCOUNT_TOKEN' not in json.dumps(r) and 'code_verifier' not in json.dumps(r);return r
def cb(query=None,path='/oauth/callback',host=None):
 url=urllib.parse.urlparse(initial['redirect_uri']);out=[]
 def run():
  conn=http.client.HTTPConnection('127.0.0.1',url.port,timeout=5)
  try:
   target=path+'?'+(query or urllib.parse.urlencode({'state':initial['state'],'code':'owned-code'}));conn.putrequest('GET',target,skip_host=True);conn.putheader('Host',host or '127.0.0.1:'+str(url.port));conn.endheaders();r=conn.getresponse();out.append((r.status,r.getheader('Location'),r.read().decode('utf-8')))
  except BaseException as e:out.append(type(e).__name__)
  finally:conn.close()
 thread=threading.Thread(target=run);thread.start();return thread,out
def finish_callback(thread):
 for _ in range(100):
  result=call('poll')
  if result['data']['phase']!='waiting-browser':break
  if not thread.is_alive():break
  time.sleep(.01)
 thread.join(5);assert not thread.is_alive();return result
with tempfile.TemporaryDirectory(prefix='dunlin-deepseek-') as tmp:
 root=pathlib.Path(tmp);root.chmod(0o700);handle=lib.dc_deepseek_account_open(str(root).encode(),C.byref(v),C.byref(t));assert handle
 try:
  assert not call('status')['data']['signedIn'];key=call('status')['data']['credentialID']
  mode='foreign-authorize';assert call('begin')['data']['phase']=='failed';assert key not in vault
  mode='cancel-init';assert call('begin')['data']['phase']=='cancelled';assert key not in vault
  mode='normal';started=call('begin',locale='zh-CN',theme='dark');assert started['data']['phase']=='waiting-browser' and 'theme=dark' in started['data']['browserURL']
  for kwargs in [dict(query='state=wrong&code=owned-code'),dict(query='state='+initial['state']+'&state='+initial['state']+'&code=owned-code'),dict(path='/untrusted'),dict(host='foreign.invalid')]:
   thread,reply=cb(**kwargs);result=finish_callback(thread);assert reply[0][0]==400 and result['data']['phase']=='waiting-browser',reply
  thread,reply=cb();result=finish_callback(thread);assert result['data']['signedIn'] and result['data']['phase']=='succeeded' and reply[0][0]==302
  assert vault[key]=='OWNED_ACCOUNT_TOKEN';assert not errors,errors
  reference=result['data']['credentialID'];resolved=lib.dc_deepseek_account_resolve(handle,reference.encode());assert resolved and C.string_at(resolved)==b'OWNED_ACCOUNT_TOKEN';lib.dc_free(resolved)
  models=call('models');assert models['ok'] and [x['id'] for x in models['data']]==['deepseek-flash','unknown-model','deepseek-v4-pro'],models
  assert [x['id'] for x in models['data'] if x['compatible']]==['deepseek-flash'],models
  # 读凭据中取消不能发起请求，已返回的目录也不能覆盖下一次选择或改变登录状态。
  for mode,delta in [('cancel-loading',0),('cancel-listing',1)]:
   before=len(calls)
   reply=call('models')
   assert reply==dict(ok=False,error='account_models_cancelled'),reply
   assert len(calls)==before+delta and vault[key]=='OWNED_ACCOUNT_TOKEN'
   mode='normal'
   assert call('status')['data']['credentialID']==reference and call('models')==models
  print('PASS cancellation during account read and listing, same handle reload, same identity')
  mode='listing401';assert not call('models')['ok'] and vault[key]=='OWNED_ACCOUNT_TOKEN','listing refusal must not erase login'
  vault[key]='NEWER_OWNED_TOKEN';assert not lib.dc_deepseek_account_resolve(handle,reference.encode()),'old model reference must not resolve a newer login';assert not lib.dc_deepseek_account_reject(handle,b'OWNED_ACCOUNT_TOKEN') and vault[key]=='NEWER_OWNED_TOKEN'
  assert lib.dc_deepseek_account_reject(handle,b'NEWER_OWNED_TOKEN') and key not in vault
  for mode in ['foreign-completion','invalid-token']:
   assert call('begin')['data']['phase']=='waiting-browser';thread,reply=cb();result=finish_callback(thread);assert not result['data']['signedIn'] and result['data']['phase']=='failed' and reply[0][0]==410
  mode='normal';fail_save=True;call('begin');thread,reply=cb();result=finish_callback(thread);assert result['data']['error']=='account_storage_unavailable' and not result['data']['signedIn'];fail_save=False
  call('begin');lib.dc_deepseek_account_cancel(handle);assert call('poll')['data']['phase']=='cancelled';assert key not in vault
  mode='expiry';r=call('begin');time.sleep(.02);assert call('poll')['data']['phase']=='expired'
  mode='block-exchange';blocked.clear();release.clear();call('begin');thread,reply=cb();out=[]
  worker=threading.Thread(target=lambda:out.append(finish_callback(thread)));worker.start();assert blocked.wait(3);lib.dc_deepseek_account_cancel(handle);release.set();worker.join(5);assert not worker.is_alive() and not out[0]['data']['signedIn'] and out[0]['data']['phase']=='cancelled'
  mode='normal';call('begin',browserCompletion='local');thread,reply=cb();assert finish_callback(thread)['data']['signedIn']
  assert reply[0][0]==200 and reply[0][1] is None,'Local native completion must not redirect into the official DSH app scheme'
  assert 'OWNED_ACCOUNT_TOKEN' not in reply[0][2] and '<script' not in reply[0][2] and 'http' not in reply[0][2]
  assert call('begin',browserCompletion=False)['ok'] is False
  assert call('begin',browserCompletion='arbitrary-external')['ok'] is False,'Unknown completion policies must not initiate login'
  call('begin');thread,reply=cb();assert finish_callback(thread)['data']['signedIn']
  mode='logout-fail';r=call('logout');assert not r['data']['signedIn'] and r['data']['error']=='account_remote_logout_unconfirmed'
  fail_load=True;assert call('status')['data']['error']=='account_storage_unavailable';fail_load=False
  other=root/'other';other.mkdir(mode=0o700);other_handle=lib.dc_deepseek_account_open(str(other).encode(),C.byref(v),C.byref(t));assert other_handle
  ptr=lib.dc_deepseek_account_request(other_handle,b'{"op":"status"}');other_state=json.loads(C.string_at(ptr));lib.dc_free(ptr);assert other_state['data']['credentialID']!=key;lib.dc_deepseek_account_close(other_handle)
 finally:lib.dc_deepseek_account_close(handle)
assert not errors,errors
for url in ['https://api.deepseek.com/anthropic','https://api.deepseek.com:443/models']:
 assert lib.dc_deepseek_account_target(url.encode())
for url in ['http://api.deepseek.com/anthropic','https://api.deepseek.com.evil.invalid/a','https://api.deepseek.com@evil.invalid/a','https://api.deepseek.com:444/a','https://api.deepseek.com/a?token=x','https://api.deepseek.com/a#fragment']:
 assert not lib.dc_deepseek_account_target(url.encode()),url
print('PASS C DeepSeek PKCE S256/state, real loopback callback/Host/duplicates, official destinations, vault-before-success, optional local completion without official-app redirect, unknown completion rejection, cancellation/late response/expiry, code/token validation, model gate, local-first logout, old-token rejection and identity isolation; no real account claim')
