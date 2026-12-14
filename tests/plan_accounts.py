#!/usr/bin/env python3
"""Actual native C OAuth, signed OIDC claims, protected vault and refresh.
All HTTPS is intercepted at the trusted native HTTP seam; no user credentials.
"""
import ctypes as C, pathlib,sys,json,tempfile,subprocess,base64,hashlib,time,socket,urllib.parse,os
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
Load=C.CFUNCTYPE(C.c_int,P,S,C.POINTER(P));Save=C.CFUNCTYPE(C.c_int,P,S,S);HTTP=C.CFUNCTYPE(P,P,S,S,S,S,C.POINTER(C.c_long))
class Vault(C.Structure):_fields_=[('user',P),('load',Load),('save',Save)]
class Http(C.Structure):_fields_=[('user',P),('request',HTTP)]
for n,a,r in [('dc_plan_account_open',[S,S,C.POINTER(Vault),C.POINTER(Http)],P),('dc_plan_account_request',[P,S],P),('dc_plan_account_resolve',[P,S],P),('dc_plan_account_resolve_current',[P,S],P),('dc_account_model_credential_current',[S,S,S,C.POINTER(Vault),C.POINTER(C.c_int)],P),('dc_plan_account_cancel',[P],None),('dc_plan_account_close',[P],None),('dc_plan_account_target',[S,S,C.c_int],C.c_int),('dc_free',[P],None)]:f=getattr(lib,n);f.argtypes=a;f.restype=r
alloc=C.CDLL(None);alloc.malloc.argtypes=[C.c_size_t];alloc.malloc.restype=P
def owned(s):
 data=s.encode()+b'\0';p=alloc.malloc(len(data));assert p;C.memmove(p,data,len(data));return p
def decode(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
def b64(b):return base64.urlsafe_b64encode(b).decode().rstrip('=')
with tempfile.TemporaryDirectory(prefix='dunlin-plan-accounts-') as tmp:
 root=pathlib.Path(tmp);root.chmod(0o700);key=root/'fixture-rsa.pem'
 subprocess.run(['openssl','genrsa','-out',str(key),'2048'],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL);key.chmod(0o600)
 modulus=subprocess.check_output(['openssl','rsa','-in',str(key),'-noout','-modulus'],stderr=subprocess.DEVNULL).decode().strip().split('=')[1]
 jwk=dict(kid='owned-rsa',kty='RSA',alg='RS256',use='sig',n=b64(bytes.fromhex(modulus)),e='AQAB')
 class Peer:
  def __init__(self,kind):
   self.kind=kind;self.saved={};self.requests=[];self.errors=[];self.authorize={};self.mode='normal';self.storage_fail=False;self.deny_host_metadata=False;self.rotations=0
   self.load_cb=Load(self.load);self.save_cb=Save(self.save);self.http_cb=HTTP(self.http);self.vault=Vault(None,self.load_cb,self.save_cb);self.transport=Http(None,self.http_cb)
   self.directory=root/kind;self.directory.mkdir(mode=0o700,exist_ok=True);self.handle=lib.dc_plan_account_open(str(self.directory).encode(),kind.encode(),C.byref(self.vault),C.byref(self.transport));assert self.handle
  def load(self,_,key,out):
   out[0]=None
   if self.storage_fail or (self.deny_host_metadata and key.decode().endswith("-host")):return 0
   value=self.saved.get(key.decode());out[0]=owned(value) if value is not None else None;return 1
  def save(self,_,key,value):
   if self.storage_fail:return 0
   if value is None:self.saved.pop(key.decode(),None)
   else:self.saved[key.decode()]=value.decode()
   return 1
  def jwt(self,client,refresh=False):
   claims=dict(iss='https://auth.openai.com',aud=client,sub='owned-subject',exp=int(time.time())+3600)
   if not refresh:claims['nonce']=self.authorize['nonce'][0]
   if self.mode=='bad-nonce':claims['nonce']='unrelated'
   if self.mode=='bad-audience':claims['aud']='another-client'
   h=b64(json.dumps(dict(alg='RS256',kid='owned-rsa')).encode());p=b64(json.dumps(claims).encode());message=(h+'.'+p).encode();signature=subprocess.check_output(['openssl','dgst','-sha256','-sign',str(key)],input=message)
   if self.mode=='bad-signature':signature=signature[:-1]+bytes([signature[-1]^1])
   return h+'.'+p+'.'+b64(signature)
  def http(self,_,method,url,bearer,body,status):
   try:
    method=method.decode();url=url.decode();body=urllib.parse.parse_qs(body.decode()) if body else {};self.requests.append((method,url,body));status[0]=200
    if url.endswith('/device_authorization'):
     assert self.kind=='kimi' and body['client_id']==['17e5f671-d194-4dfb-9706-5516cb48c098']
     r=dict(device_code='owned-device-secret',user_code='OWNED-CODE',verification_uri_complete='https://www.kimi.com/code/login?user_code=OWNED-CODE',expires_in=600,interval=1)
     if self.mode=='missing-timing':r.pop('expires_in');r.pop('interval')
     if self.mode=='null-timing':r.update(expires_in=None,interval=None)
     if self.mode=='zero-timing':r.update(expires_in=0,interval=0)
     if self.mode=='bad-timing':r['interval']=-1
     if self.mode=='transport-down':status[0]=0;return None
     if self.mode=='auth-rejected':status[0]=403;r=dict(error='access_denied')
     if self.mode=='bad-browser':r['verification_uri_complete']='https://evil.invalid/login'
    elif url.endswith('/token'):
     grant=body['grant_type'][0];refresh=grant=='refresh_token';self.rotations+=1
     if self.kind=='chatgpt':
      assert body['client_id']==['oaiapp_owned'] and body['resource']==['https://api.openai.com/v1']
      if not refresh:
       verifier=body['code_verifier'][0];assert b64(hashlib.sha256(verifier.encode()).digest())==self.authorize['code_challenge'][0];assert body['redirect_uri']==self.authorize['redirect_uri']
     if self.mode=='invalid-grant':status[0]=400;r=dict(error='invalid_grant')
     else:
      r=dict(access_token='owned-access-'+str(self.rotations),refresh_token='owned-refresh-'+str(self.rotations),expires_in=3600,token_type='Bearer',scope='openid profile offline_access resource.invoke chatgpt.tokens.use.direct')
      if self.kind=='chatgpt':r['id_token']=self.jwt('oaiapp_owned',refresh)
      if self.mode=='no-permission':r['scope']='openid profile'
    elif url.endswith('/.well-known/openid-configuration'):r=dict(issuer='https://auth.openai.com',jwks_uri='https://auth.openai.com/owned-jwks')
    elif url.endswith('/owned-jwks'):r=dict(keys=[jwk])
    elif url.endswith('/models'):
     assert bearer and bearer.decode().startswith('owned-access-')
     if self.mode=='model-token-capabilities':
      rows={
       'distinct':dict(context_window=16384,input_token_limit=8192,max_output_tokens=1024),
       'bounds':dict(context_length=4194304,max_input_tokens=4194304,output_token_limit=65536),
       'alternate':dict(inputTokenLimit=True,input_token_limit=0,max_input_tokens=4096,
                        max_output_tokens=65537,output_token_limit='256',outputTokenLimit=256),
       'invalid':dict(inputTokenLimit=4194305,input_token_limit=-1,max_input_tokens=128.5,
                      max_output_tokens=0,output_token_limit=False,outputTokenLimit=None),
       'absent':dict(context_window=8192),
      }
      if self.kind=='kimi':r=dict(data=[dict(id=name,**caps) for name,caps in rows.items()])
      else:r=dict(models=[dict(slug=name,visibility='list',**caps) for name,caps in rows.items()])
     else:r=dict(data=[dict(id='k3.1-pro',name='Owned Kimi')]) if self.kind=='kimi' else dict(models=[dict(slug='owned-visible',display_name='Owned visible',visibility='list',supported_reasoning_levels=[dict(effort='low'),dict(effort='max')]),dict(slug='owned-hidden',visibility='hidden')])
    else:raise AssertionError(url)
    return owned(json.dumps(r))
   except BaseException as e:self.errors.append(repr(e));status[0]=500;return owned('{}')
  def request(self,op):
   r=decode(lib.dc_plan_account_request(self.handle,json.dumps(dict(op=op)).encode()));assert 'owned-access-' not in json.dumps(r) and 'owned-refresh-' not in json.dumps(r) and 'owned-device-secret' not in json.dumps(r),'Secret escaped JSON';return r
  def start(self):
   r=self.request('begin');self.authorize=urllib.parse.parse_qs(urllib.parse.urlsplit(r['data'].get('browserURL','')).query);return r
  def callback(self,wrong=False):
   uri=urllib.parse.urlsplit(self.authorize['redirect_uri'][0]);q=urllib.parse.urlencode(dict(state='wrong' if wrong else self.authorize['state'][0],code='owned-code',client_id='oaiapp_owned'))
   s=socket.create_connection((uri.hostname,uri.port),timeout=2);s.sendall(('GET /auth/callback?'+q+' HTTP/1.1\r\nHost: 127.0.0.1:'+str(uri.port)+'\r\n\r\n').encode());result=self.request('poll');response=s.recv(4096);s.close();assert (b'400' if wrong else b'200') in response,(response.split(b'\r\n')[0],result,len(self.requests));return result
  def resolve(self,ref):
   p=lib.dc_plan_account_resolve(self.handle,ref.encode())
   if not p:return None
   try:return C.string_at(p).decode()
   finally:lib.dc_free(p)
  def reopen(self):
   lib.dc_plan_account_close(self.handle);self.handle=lib.dc_plan_account_open(str(self.directory).encode(),self.kind.encode(),C.byref(self.vault),C.byref(self.transport));assert self.handle
  def close(self):lib.dc_plan_account_close(self.handle);assert not self.errors,self.errors
 # Host metadata belongs to ChatGPT's dynamic client flow only.
 for kind in ['kimi','chatgpt']:
  peer=Peer(kind);peer.deny_host_metadata=True
  try:
   data=peer.start()['data']
   assert data['phase']==('waiting-browser' if kind=='kimi' else 'failed'),data
  finally:peer.close()
 print('PASS Kimi device authorization independent of denied ChatGPT host metadata')
 for mode,expected in [('missing-timing','waiting-browser'),('null-timing','waiting-browser'),('zero-timing','waiting-browser'),('bad-timing','failed'),('bad-browser','failed'),('transport-down','failed'),('auth-rejected','failed')]:
  peer=Peer('kimi');peer.mode=mode
  try:
   result=peer.start()['data'];assert result['phase']==expected,(mode,result)
   if mode=='transport-down':assert result['error']=='plan_authorization_transport_failed'
   if mode=='auth-rejected':assert result['error']=='plan_authorization_rejected'
  finally:peer.close()
 print('PASS optional timing, malformed timing/foreign URL refusal and transport/rejection diagnostics')
 for kind in ['kimi','chatgpt']:
  p=Peer(kind)
  try:
   missing=p.request('state')['data'];assert not missing['signedIn'] and 'credentialExpiresAt' not in missing
   pending=p.start()['data'];assert pending['phase']=='waiting-browser'
   if kind=='chatgpt':
    host=p.authorize['ext_agent_host_id'];assert p.authorize['client_id']==['dynamic_agent_client'] and p.authorize['agent_name_hint']==['Dunlin C']
    assert p.callback(wrong=True)['data']['phase']=='waiting-browser';assert not any(u.endswith('/token') for _,u,_ in p.requests)
    ready=p.callback()['data']
   else:
    before=len(p.requests);assert p.request('poll')['data']['phase']=='waiting-browser' and len(p.requests)==before;time.sleep(1.05);ready=p.request('poll')['data']
   assert ready['signedIn'] and ready['planEnabled'] and ready['phase']=='succeeded',ready
   ref=ready['credentialID'];catalog=p.request('models');assert catalog['ok'] and [m['id'] for m in catalog['models']]==(['k3.1-pro'] if kind=='kimi' else ['owned-visible']),catalog;assert catalog['models'][0]['reasoningCapabilities']==(['low','high','max'] if kind=='kimi' else ['low','max']);old=p.resolve(ref);assert old.startswith('owned-access-');p.reopen();assert p.resolve(ref)==old
   if kind=='kimi' and sys.platform=='darwin':
    import fcntl,threading
    with (p.directory/'.dunlin-plan-kimi.lock').open('r+') as lock:
     fcntl.flock(lock,fcntl.LOCK_EX)
     release=threading.Timer(0.08,lambda:fcntl.flock(lock,fcntl.LOCK_UN))
     release.start()
     try: assert p.resolve(ref)==old,'short account read lock misreported as signed out'
     finally: release.join()
    p.start();time.sleep(1.05);new=p.request('poll')['data']['credentialID']
    assert new!=ref and p.resolve(ref) is None
    ref=new;old=p.resolve(ref);assert old
    print('PASS short account lock and new Kimi login rejects stale generation',flush=True)
   p.mode='model-token-capabilities'
   catalog=p.request('models')
   assert catalog['ok'],catalog
   capabilities=('contextLimit','inputLimit','outputLimit')
   observed={row['id']:{field:row[field] for field in capabilities if field in row}
             for row in catalog['models']}
   assert observed=={
    'distinct':dict(contextLimit=16384,inputLimit=8192,outputLimit=1024),
    'bounds':dict(contextLimit=4194304,inputLimit=4194304,outputLimit=65536),
    'alternate':dict(inputLimit=4096,outputLimit=256),
    'invalid':{},
    'absent':dict(contextLimit=8192),
   },(kind,observed)
   p.mode='normal'
   print(f'PASS {kind} model inventory preserves distinct and bounded token declarations')
   keyname=next(k for k,v in p.saved.items() if 'access_token' in json.loads(v));bundle=json.loads(p.saved[keyname]);bundle['expires_at']=int(time.time())+45;p.saved[keyname]=json.dumps(bundle)
   queue=len(p.requests);before=dict(p.saved)
   local=p.request('state')['data']
   assert local['credentialID']==ref and local['credentialExpiresAt']==bundle['expires_at']
   credential=lib.dc_plan_account_resolve_current(p.handle,ref.encode());assert credential
   try:assert C.string_at(credential).decode()==old
   finally:lib.dc_free(credential)
   assert not lib.dc_plan_account_resolve_current(p.handle,(ref+'-stale').encode())
   read_vault=Vault(None,p.load_cb,Save())
   current=lambda:lib.dc_account_model_credential_current(str(p.directory).encode(),(kind+'-account').encode(),ref.encode(),C.byref(read_vault),None)
   credential=current();assert credential
   try:assert C.string_at(credential).decode()==old
   finally:lib.dc_free(credential)
   assert len(p.requests)==queue and p.saved==before,'Read-only credential resolution refreshed a valid token'
   bundle['expires_at']=0;p.saved[keyname]=json.dumps(bundle);expired=dict(p.saved)
   local=p.request('state')['data']
   assert local['signedIn'] and local['planEnabled'] and local['credentialID']==ref and local['credentialExpiresAt']==0
   assert not lib.dc_plan_account_resolve_current(p.handle,ref.encode()) and not current()
   assert len(p.requests)==queue and p.saved==expired,'Read-only credential resolution refreshed an expired token'
   assert p.resolve(ref)!=old and p.request('state')['data']['credentialID']==ref,'Refresh changed reference generation'
   active=dict(p.saved);p.start();p.request('cancel');assert json.loads(p.saved[keyname])==json.loads(active[keyname]),'Cancel replaced active connection'
   if kind=='chatgpt':
    p.start();assert p.authorize['client_id']==['oaiapp_owned'] and p.authorize['ext_agent_host_id']==host
    p.mode='bad-nonce';assert p.callback()['data']['error']=='plan_token_validation_failed';assert json.loads(p.saved[keyname])==json.loads(active[keyname])
    p.mode='normal';p.start();new=p.callback()['data']['credentialID'];assert new!=ref and p.resolve(ref) is None
   assert not p.request('logout')['data']['signedIn'];assert p.resolve(ref) is None
   p.storage_fail=True;local=p.request('state')['data']
   assert local['error']=='plan_storage_unavailable' and not local['signedIn'] and 'credentialExpiresAt' not in local
   before=len(p.requests)
   if kind=='chatgpt':
    assert p.start()['data']['phase']=='failed' and len(p.requests)==before
   else:
    assert p.start()['data']['phase']=='waiting-browser' and len(p.requests)==before+1
    time.sleep(1.05);assert not p.request('poll')['data']['signedIn']
  finally:p.close()
 p=Peer('chatgpt')
 try:
  p.mode='no-permission';p.start();state=p.callback()['data'];assert state['signedIn'] and not state['planEnabled'] and 'credentialID' not in state
  assert not p.request('models')['ok'];assert not any(u.endswith('/models') for _,u,_ in p.requests)
 finally:p.close()
 for mode in ['bad-signature','bad-audience']:
  p=Peer('chatgpt');p.directory.rmdir() if False else None
  try:p.mode=mode;p.start();assert not p.callback()['data']['signedIn']
  finally:p.close()
for mode,base in [('chatgpt-account','https://api.openai.com/v1'),('kimi-account','https://api.kimi.com/coding/v1')]:
 assert lib.dc_plan_account_target(mode.encode(),base.encode(),1)
 for invalid in [base+'/evil',base+'?x=1',base+'#f',base.replace('https:','http:'),base.replace('api.','api.evil.'),base.replace('https://','https://user:pass@')]:assert not lib.dc_plan_account_target(mode.encode(),invalid.encode(),1),invalid
print('PASS native C Kimi device OAuth + OpenAI dynamic PKCE/JWKS-signed OIDC, state/nonce/audience/signature, permission, generation/restart/refresh/cancel/logout/locked-vault/target isolation; controlled HTTPS seam only, no live plan usage claimed')
print('PASS read-only credential resolver accepts still-valid plan credentials and rejects expired or stale-generation credentials without refresh or vault writes')
