#!/usr/bin/env python3
"""Actual C Agent argument correction with a controlled peer; no live model."""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import tempfile
import threading

lib=C.CDLL(str(Path(sys.argv[1]).resolve()))
P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),
                        ('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),
                        ('dc_run_with_secret',[P,S,S,S,P,S],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
def decode(p):
    assert p
    try:return json.loads(C.string_at(p))
    finally:lib.dc_free(p)
Event=C.CFUNCTYPE(None,P,S,S)
Approve=C.CFUNCTYPE(C.c_int,P,S,S)
Cancel=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):
    _fields_=[('user',P),('event',Event),('approve',Approve),('cancelled',Cancel)]
approvals=[]
@Event
def event(*_):pass
@Approve
def approve(_,name,args):
    approvals.append(name.decode());return 0
@Cancel
def cancel(_):return 0
hooks=Hooks(None,event,approve,cancel)
requests=[];errors=[];observations=[];schema=None
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_):pass
    def do_POST(self):
        global schema
        try:
            q=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            requests.append(q)
            if len(requests)==1:
                schema=next(x['function'] for x in q['tools'] if x['function']['name']=='inspect_environment')
                name,args='invalid-program',{'programs':['node','Google Chrome']}
            elif len(requests)==2:
                receipt=next(m for m in q['messages'] if m.get('tool_call_id')=='invalid-program')
                assert receipt['role']=='tool'
                error=receipt['content'];observations.append(error)
                assert 'noTools' not in error and 'disabled' not in error, error
                assert 'program' in error.lower() and 'name' in error.lower(), error
                assert any(s in error.lower() for s in ('space','basename','executable')),error
                name,args='corrected-program',{'programs':['sh','dunlin-owned-missing']}
            else:
                assert len(requests)==3
                receipt=next(m for m in q['messages'] if m.get('tool_call_id')=='corrected-program')
                inventory=json.loads(receipt['content']);observations.append(inventory)
                assert inventory['programs'][0]['name']=='sh' and inventory['programs'][0]['available']
                assert inventory['programs'][0]['path'].endswith('/sh')
                assert inventory['programs'][1]['available'] is False
                message={'role':'assistant','content':'Actual corrected inventory observed.'}
                name=None
            if name:
                message={'role':'assistant','content':None,'tool_calls':[{'id':name,'type':'function',
                    'function':{'name':'inspect_environment','arguments':json.dumps(args)}}]}
            body=json.dumps({'choices':[{'index':0,'message':message,'finish_reason':'tool_calls' if name else 'stop'}]}).encode()
            self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
        except BaseException as e:
            errors.append(repr(e));self.send_error(500)

server=http.server.HTTPServer(('127.0.0.1',0),Peer)
thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
evidence={}
try:
    with tempfile.TemporaryDirectory(prefix='environment-correction-',dir=None) as tmp:
        root=Path(tmp);root.chmod(0o700);work=root/'work';work.mkdir();(root/'state').mkdir(mode=0o700)
        store=lib.dc_open(str(root/'state').encode());assert store
        try:
            assert lib.dc_add_chat(store,b'owned',b'Owned correction',str(work).encode())
            cfg={'base_url':'http://127.0.0.1:%d/v1'%server.server_port,'model':'owned','stream':False,
                 'max_tokens':512,'desktop_tools':'readOnly','protocol':'chat'}
            result=decode(lib.dc_run_with_secret(store,b'owned',json.dumps(cfg).encode(),b'Check requested executable availability.',C.byref(hooks),b''))
            evidence={'result':result,'requests':len(requests),'errors':errors,'approvals':approvals,'observations':observations,'schema':schema}
            assert not errors,errors
            assert result['status']=='completed' and result['text']=='Actual corrected inventory observed.',result
            assert len(requests)==3 and not approvals
            records=decode(lib.dc_workspace_request(store,b'{"op":"tools.list","chat":"owned"}'))['data']['items']
            assert len(records)==2
            bad=next(x for x in records if x['callID']=='invalid-program')
            good=next(x for x in records if x['callID']=='corrected-program')
            assert bad['stage']=='not_executed' and good['stage']=='committed' and good['outcome']=='completed'
            evidence['records']=records
            assert not list(work.iterdir()),'Inventory must not write project files'
            params=schema['parameters']['properties']['programs']
            assert params['uniqueItems'] is True
            import re
            for valid in ('sh','node','python3','google-chrome','g++','_tool','+tool','a.b'):
                assert re.fullmatch(params['items']['pattern'],valid)
            for invalid in ('Google Chrome','../sh','/bin/sh','-v','.hidden','a\x00b'):
                assert re.fullmatch(params['items']['pattern'],invalid) is None
        finally:lib.dc_close(store)
finally:
    server.shutdown();server.server_close();thread.join(3)
    if len(sys.argv)>2:Path(sys.argv[2]).write_text(json.dumps(evidence,ensure_ascii=False,indent=2)+'\n')
print('PASS actual C Agent: invalid program name gives actionable role=tool receipt; corrected actual inventory continues completed in3HTTP/0approval/0writes; declared names/uniqueness contract matches.')
