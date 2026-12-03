#!/usr/bin/env python3
"""Request-aware refusal evidence; loopback transport is not real-model acceptance."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [('dc_open', [S], P), ('dc_close', [P], None),
                           ('dc_free', [P], None), ('dc_add_chat', [P,S,S,S], C.c_int),
                           ('dc_run', [P,S,S,S,P], P), ('dc_messages', [P,S], P)]:
    f = getattr(lib, name); f.argtypes = args; f.restype = result

def value(p):
    assert p
    try: return json.loads(C.string_at(p))
    finally: lib.dc_free(p)

requests = []
class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_POST(self):
        requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        body = json.dumps({'choices':[{'message':{'role':'assistant','content':'accepted'},
                                      'finish_reason':'stop'}]}).encode()
        self.send_response(200); self.send_header('Content-Length', str(len(body)))
        self.end_headers(); self.wfile.write(body)

Event = C.CFUNCTYPE(None, P, S, S)
class Hooks(C.Structure):
    _fields_ = [('user',P),('event',Event),('approve',P),('cancelled',P)]

server = http.server.ThreadingHTTPServer(('127.0.0.1',0), Model)
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-protected-budget-') as tmp:
        root = Path(tmp); work = root/'project'; work.mkdir(); (root/'state').mkdir(mode=0o700)
        db = lib.dc_open(str(root/'state').encode()); assert db
        text = '保留当前输入，不要擅自拆分。\n' + 'x'*20000
        observed = {}
        try:
            for name, tools, maximum, selected, input_limit in [
                ('selected','noTools',32768,4096,0),
                ('schemas','readOnly',32768,4096,0),
                ('hard-limit','noTools',4096,4096,0),
                ('input-limit','noTools',32768,32768,2048),
                ('fits','noTools',32768,32768,0)]:
                chat = name.encode(); assert lib.dc_add_chat(db,chat,chat,str(work).encode())
                events=[]
                @Event
                def on_event(_, kind, body):
                    if kind == b'context.budget_unsatisfiable':
                        events.append(json.loads(body))
                hooks=Hooks(None,on_event,None,None)
                policy=dict(modelLimit=maximum,deploymentLimit=0,selectedLimit=selected,
                            outputLimit=512,requestedOutput=512,reserve=128,inputLimit=input_limit,
                            automatic=True,strategy='recent',threshold=.8,retainTurns=1,summaryOutput=128)
                config=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',
                            protocol='chat',stream=False,desktop_tools=tools,desktop_context=policy,
                            max_tokens=512)
                before=len(requests)
                result=value(lib.dc_run(db,chat,json.dumps(config).encode(),text.encode(),C.byref(hooks)))
                canonical=value(lib.dc_messages(db,chat))
                assert any(m['role']=='user' and m['content']==text for m in canonical), result
                if name=='fits':
                    assert result['status']=='completed' and len(requests)==before+1 and not events,result
                    assert requests[-1]['messages'][-1]['content']==text
                else:
                    assert result['status']=='budget' and len(requests)==before,result
                    assert len(events)==1, (name,result,events)
                    e=events[0];assert e['error']=='budget_unsatisfiable'
                    assert e['measure']=='heuristic-token-estimate' and e['scope']=='unchanged-inner-request'
                    assert e['protectedInput']>5000 and e['minimumWindow']==e['protectedInput']+641,e
                    assert e['selectedWindow']==selected and e['maximumWindow']==maximum,e
                    assert e['inputLimit']==input_limit and e['outputReserve']==512 and e['protocolReserve']==128,e
                    assert e['canRaiseWithinLimits']==(name in ('selected','schemas')), e
                    assert '估算' in result['text'] and str(e['minimumWindow']) in result['text'],result
                    observed[name]=e
                print(json.dumps(dict(case=name,status=result['status'],transport=len(requests)-before,
                                      diagnostic=events),ensure_ascii=False),flush=True)
            assert observed['schemas']['protectedInput']>observed['selected']['protectedInput']
            print('PASS actual assembled current input + schemas: estimated floor, hard/input ceilings, zero refusal transport, canonical preservation and unchanged fitting request')
        finally: lib.dc_close(db)
finally:
    server.shutdown(); server.server_close()
