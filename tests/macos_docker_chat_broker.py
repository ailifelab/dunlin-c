"""Only a temporary Unix socket. No real Docker mutation or tool approval."""
import http.server
import json
import os
from pathlib import Path
import re
import socketserver
import subprocess
import sys
import tempfile
import threading
import urllib.parse


class Engine(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, code, data=b''):
        self.send_response(code)
        self.send_header('Api-Version','1.47')
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(data)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(data)

    def do_HEAD(self):
        assert self.path == '/_ping'
        self.respond(200,b'OK')

    def do_GET(self):
        assert self.path.endswith('/containers/'+target+'/json'), self.path
        self.server.inspected += 1
        self.respond(200,json.dumps(dict(Id=self.server.id, Name=self.server.name,
            State=dict(Status=self.server.state), Config={})).encode())

    def do_DELETE(self):
        path = urllib.parse.urlsplit(self.path)
        assert re.fullmatch(r'/v[0-9.]+/containers/'+target, path.path), self.path
        assert not path.query, self.path
        self.server.deleted += 1
        self.respond(self.server.status)


broker = Path(sys.argv[1]).resolve()
target = '0'*64
with tempfile.TemporaryDirectory(dir='/private/tmp',prefix='dunlin-ctr-') as tmp:
    home = Path(tmp)
    (home/'.docker/run').mkdir(parents=True)
    endpoint = home/'.docker/run/docker.sock'
    with socketserver.UnixStreamServer(str(endpoint), Engine) as engine:
        engine.deleted = engine.inspected = 0
        threading.Thread(target=engine.serve_forever, daemon=True).start()
        try:
            st = home.stat()
            def check(state, name='/test', cid=target, arg=target+':test', status=204, proof=False):
                engine.state, engine.name, engine.id, engine.status = state, name, cid, status
                command = [broker, home, 'docker_remove_stopped', arg, str(st.st_dev), str(st.st_ino)]
                if proof:
                    command.append('1'*64)
                result = subprocess.run(command, env={'HOME':tmp,'PATH':'/usr/bin:/bin'},
                                        capture_output=True,timeout=10)
                return result.returncode
            for state in ('running','paused','created','restarting','dead'):
                assert check(state)==126
            assert check('exited',name='/renamed')==126
            assert check('exited',cid='a'*64)==126
            assert engine.inspected==7 and engine.deleted==0
            assert check('exited',arg='short:test')==126
            assert check('exited',proof=True)==126
            assert engine.inspected==7 and engine.deleted==0
            assert check('exited')==0 and engine.deleted==1
            assert check('exited',status=409)!=0 and engine.deleted==2
            print('PASS fake local engine: exact ID/name, exited only, no force, no volumes, refusal on conflict')
        finally:
            engine.shutdown()
