"""Owned test signatures through system OpenSSL's Ed25519 API (1.1.1+).

No production credential use, no dependency on the OpenSSL 3 CLI -rawin flag.
"""
import ctypes as C,ctypes.util,sys
name='/opt/homebrew/opt/openssl@3/lib/libcrypto.dylib' if sys.platform=='darwin' else ctypes.util.find_library('crypto')
crypto=C.CDLL(name);P=C.c_void_p
for n,a,r in [('EVP_PKEY_new_raw_private_key',[C.c_int,P,P,C.c_size_t],P),('EVP_PKEY_get_raw_public_key',[P,P,C.POINTER(C.c_size_t)],C.c_int),('EVP_MD_CTX_new',[],P),('EVP_DigestSignInit',[P,P,P,P,P],C.c_int),('EVP_DigestSign',[P,P,C.POINTER(C.c_size_t),P,C.c_size_t],C.c_int),('EVP_MD_CTX_free',[P],None),('EVP_PKEY_free',[P],None)]:f=getattr(crypto,n);f.argtypes=a;f.restype=r
class Signer:
 def __init__(self,seed):
  assert len(seed)==32;self.key=crypto.EVP_PKEY_new_raw_private_key(1087,None,seed,len(seed));assert self.key
  buf=C.create_string_buffer(32);size=C.c_size_t(32);assert crypto.EVP_PKEY_get_raw_public_key(self.key,buf,C.byref(size))==1 and size.value==32;self.public=buf.raw.hex()
 def sign(self,payload):
  ctx=crypto.EVP_MD_CTX_new();assert ctx
  try:
   assert crypto.EVP_DigestSignInit(ctx,None,None,None,self.key)==1
   buf=C.create_string_buffer(64);size=C.c_size_t(64);assert crypto.EVP_DigestSign(ctx,buf,C.byref(size),payload,len(payload))==1 and size.value==64;return buf.raw.hex()
  finally:crypto.EVP_MD_CTX_free(ctx)
 def __del__(self):
  if getattr(self,'key',None):crypto.EVP_PKEY_free(self.key);self.key=None
if __name__=='__main__':
 # RFC8032 test vector 1, independent of the DUNLIN verifier.
 s=Signer(bytes.fromhex('9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60'))
 assert s.public=='d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a'
 assert s.sign(b'')=='e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b'
 print('PASS RFC8032 independent fixed signature vector')
