#!/usr/bin/env python3
"""Actual bounded C inventory HTTP/auth/pagination, no real accounts."""
import ctypes as C,json,pathlib,sys,threading,http.server,urllib.parse,socketserver
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));lib.dc_list_models.argtypes=[C.c_char_p,C.c_char_p,C.c_void_p];lib.dc_list_models.restype=C.c_void_p;lib.dc_free.argtypes=[C.c_void_p]
mode='chat';seen=[]
class Server(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_GET(self):
  seen.append((self.path,dict(self.headers)));query=urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
  status=200
  if mode=='http':status=401;body={'error':'owned-secret-fixture'}
  elif mode=='invalid':body={'not_models':[]}
  elif mode=='large':body={'data':[{'id':'x'*513}]*1001}
  elif mode=='scalar':body=[1,2]
  elif mode=='omlx':body={'models':[{'id':'local-think','reasoning_levels':['off','low','high','max'],'model_type':'vlm','thinking_default':True,'model_path':'not-exported'}]} if self.path.endswith('/models/status') else {'data':[{'id':'local-think','owned_by':'omlx'}]}
  elif mode=='effort':body={'data':[{'id':'ds','effort':{'supported_levels':['low','high','max']}},{'id':'oa','supported_reasoning_levels':[{'effort':'minimal'},{'effort':'xhigh'},{'effort':'ultra'},{'effort':'unknown'}]},{'id':'exact','reasoning_capabilities':['low','low','high']}]}
  elif mode=='ollama':body={'models':[{'name':'owned:latest','details':{'parameter_size':'1B'}}]}
  elif mode=='gemini':body={'models':[{'name':'models/owned-'+('2' if query else '1'),'displayName':'Owned Gemini','inputTokenLimit':8192,'outputTokenLimit':256}],**({} if query else {'nextPageToken':'page /2'})}
  elif mode=='pagination':body={'data':[{'id':'owned-'+('2' if query else '1'),'display_name':'Owned model'}],**({} if query else {'has_more':True,'last_id':'owned-1'})}
  elif mode=='loop':body={'data':[{'id':'owned-loop'}],'has_more':True,'last_id':'same'}
  else:body={'data':[{'id':'owned-1','name':'Owned 1','context_window':8192,'max_output_tokens':512,'reasoning_capabilities':['levels']},{'id':'owned-2'},{'id':'owned-1'},{'id':'owned-secret-fixture'},{'id':'owned-3','name':'owned-secret-fixture','reasoning_capabilities':['invalid']} ]}
  raw=json.dumps(body).encode();self.send_response(status);self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
class ThreadServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
 daemon_threads=True
server=ThreadServer(('127.0.0.1',0),Server);threading.Thread(target=server.serve_forever,daemon=True).start()
def call(protocol='chat',auth='bearer',secret='owned-secret-fixture',url=None):
 raw=lib.dc_list_models(json.dumps(dict(base_url=url or 'http://127.0.0.1:%d/v1'%server.server_port,protocol=protocol,desktop_auth=auth)).encode(),secret.encode(),None);assert raw
 try:return json.loads(C.string_at(raw))
 finally:lib.dc_free(raw)
v=call();assert v['ok'] and [m['id'] for m in v['models']]==['owned-1','owned-2','owned-3'],v
assert v['models'][0]['reasoningCapabilities']==['levels'];assert 'reasoningCapabilities' not in v['models'][1] and 'reasoningCapabilities' not in v['models'][2];assert 'owned-secret-fixture' not in json.dumps(v);assert seen[-1][1]['Authorization']=='Bearer owned-secret-fixture'
v=call(url='http://127.0.0.1:%d/v1/chat/completions'%server.server_port);assert v['ok'] and seen[-1][0]=='/v1/models',seen[-1][0]
mode='effort';v=call();assert [m['reasoningCapabilities'] for m in v['models']]==[['low','high','max'],['minimal','xhigh','ultra'],['low','high']],v
mode='omlx';v=call();assert v['models'][0]['reasoningCapabilities']==['low','high','max'] and seen[-1][0]=='/v1/models/status' and 'not-exported' not in json.dumps(v),v
assert v['models'][0]['inputModalities']==['text','image'] and v['models'][0]['thinkingToggleSupported'] is True,v
mode='pagination';v=call('anthropic',auth='auto');assert v['ok'] and len(v['models'])==2;assert 'after_id=owned-1' in seen[-1][0];assert seen[-1][1]['x-api-key']=='owned-secret-fixture'
mode='gemini';v=call('gemini',auth='auto');assert v['ok'] and [m['id'] for m in v['models']]==['owned-1','owned-2'];assert 'pageToken=page%20%2F2' in seen[-1][0];assert seen[-1][1]['x-goog-api-key']=='owned-secret-fixture'
mode='ollama';v=call('ollama',auth='none',secret='');assert v['ok'] and v['models'][0]['id']=='owned:latest' and seen[-1][0].endswith('/tags')
for mode in ['http','invalid','large','scalar','loop']:
 v=call();assert not v['ok'] and 'owned-secret-fixture' not in json.dumps(v),(mode,v)
assert not call(url='http://u:pass@127.0.0.1')['ok'];assert not call(secret='bad\nheader')['ok']
print('PASS actual C public inventory auth protocols, pagination, dedup, unknown effort, credential reflection filtering, malformed/error/limit/loop rejection')
server.shutdown();server.server_close()
