"""Exercise the signed broker against a private mock socket, never the user's engine."""
import ctypes
import http.server
import json
import socketserver
import subprocess
import sys
import tempfile
import threading
import urllib.parse
from pathlib import Path


class Engine(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, code, obj=None):
        body = json.dumps(obj).encode() if obj is not None else b''
        self.send_response(code)
        self.send_header('Api-Version','1.47')
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(body)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        assert self.path=='/_ping'
        self.reply(200)

    def do_GET(self):
        parsed = urllib.parse.urlsplit(self.path)
        if parsed.path.endswith('/containers/json'):
            params = urllib.parse.parse_qs(parsed.query)
            assert params['all']==['1'] and target in params['filters'][0]
            self.reply(200, [{'Id':'1'*64}] if engine.used else [])
        else:
            assert urllib.parse.unquote(parsed.path).endswith('/images/'+target+'/json')
            self.reply(200,dict(Id=engine.id,RepoTags=engine.tags,Config={}))

    def do_DELETE(self):
        parsed = urllib.parse.urlsplit(self.path)
        assert urllib.parse.unquote(parsed.path).endswith('/images/'+target)
        assert urllib.parse.parse_qs(parsed.query)=={'noprune':['1']}
        engine.deletes += 1
        self.reply(200,[dict(Deleted=target)])


library, broker = map(Path,sys.argv[1:])
sdk = ctypes.CDLL(str(library.resolve()))
sdk.dc_host_program_identity.argtypes=[ctypes.c_char_p,ctypes.POINTER(ctypes.c_char_p)]
sdk.dc_host_program_identity.restype=ctypes.c_void_p
sdk.json_object_to_json_string_ext.argtypes=[ctypes.c_void_p,ctypes.c_int]
sdk.json_object_to_json_string_ext.restype=ctypes.c_char_p
sdk.json_object_put.argtypes=[ctypes.c_void_p]
why=ctypes.c_char_p()
pin=sdk.dc_host_program_identity(b'/usr/local/bin/docker',ctypes.byref(why))
assert pin
identity=json.loads(sdk.json_object_to_json_string_ext(pin,0))
sdk.json_object_put(pin)
target='sha256:'+'0'*64
with tempfile.TemporaryDirectory(dir='/private/tmp',prefix='dunlin-img-') as tmp:
    root=Path(tmp)
    st=root.stat()
    (root/'.docker/run').mkdir(parents=True)
    plan=dict(program=identity['resolvedProgram'],localImage=target,argv=['image','rm','--no-prune',target])
    base=dict(workspace=tmp,device=st.st_dev,inode=st.st_ino,identity=identity,argv=['image','rm',target],plan=plan)
    with socketserver.UnixStreamServer(str(root/'.docker/run/docker.sock'),Engine) as engine:
        engine.deletes=0
        threading.Thread(target=engine.serve_forever,daemon=True).start()
        try:
            def invoke(used=False, changed=False, shared=False, **kw):
                engine.id='sha256:'+'1'*64 if changed else target
                engine.tags=['fixture:1','fixture:2'] if shared else ['fixture:1']
                engine.used=used
                return subprocess.run([broker.resolve(),'--host-exec'],input=json.dumps(dict(base,**kw)),
                    env=dict(HOME=tmp,PATH='/usr/bin:/bin'),text=True,capture_output=True,timeout=15)
            for case,reason in [(dict(used=True),'in-use'),(dict(changed=True),'id-changed'),
                    (dict(shared=True),'multiple-tags'),(dict(argv=['image','rm','-f',target]),'No flags'),
                    (dict(argv=['image','rm',target,target]),'No flags'),
                    (dict(dockerHost='unix:///invalid/docker.sock',dockerHostConfigured=True),'requires-local'),
                    (dict(plan=dict(plan,localImage='wrong')),'approved-plan-changed')]:
                result=invoke(**case)
                assert result.returncode==126 and reason in result.stderr,(case,result.stderr)
            assert not engine.deletes
            result=invoke()
            assert result.returncode==0 and engine.deletes==1,result.stderr
            print('PASS simulated local image removal, references including stopped, tags, ID, override, approval-plan binding, no force or parent pruning')
        finally:
            engine.shutdown()
