"""Ordinary chat with a loopback provider and signed production C host. All prompts denied."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from desktop_skill_draft_management import SDK, wire


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        s = self.server
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        names = {t['function']['name'] for t in body.get('tools', [])}
        if s.names is None:
            s.names = names
        tools = [m for m in body['messages'] if m['role']=='tool']
        name = None
        if not tools:
            name, args = 'capabilities', dict(query=s.query)
        elif len(tools)==1 and s.argv is not None:
            name, args = 'host_exec', dict(program=s.program, argv=s.argv)
        elif len(tools)>=2:
            try:
                receipt = json.loads(tools[-1]['content'])
            except ValueError:
                receipt = {}
            if len(tools)==2 and receipt.get('job_id'):
                s.job = receipt['job_id']
            if s.job and len(tools)<9:
                if receipt.get('state') in ('submitted','running','queued'):
                    time.sleep(.2)
                    name, args = 'job_status', dict(job_id=s.job)
                elif receipt.get('state')=='completed' and 'output' not in receipt:
                    name, args = 'job_output', dict(job_id=s.job,max_bytes=4096)
        if name:
            msg = dict(role='assistant',content=None,tool_calls=[dict(id='call-'+str(len(tools)),
                type='function',function=dict(name=name,arguments=json.dumps(args)))])
        else:
            msg = dict(role='assistant',content='Finished')
        raw = wire(dict(choices=[dict(index=0,message=msg,finish_reason='tool_calls' if name else 'stop')]))
        self.send_response(200)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def run(program, argv, query, mode='agent'):
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        home = Path(tmp)
        state = home/'state'
        state.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        try:
            assert sdk.lib.dc_add_chat(db,b'owned',b'General broker',b'')
            sdk.get(db,'permissions.set',chat='owned',mode=mode)
        finally:
            sdk.lib.dc_close(db)
        peer.names, peer.job, peer.query, peer.program, peer.argv = None,None,query,program,argv
        (home/'cfg').write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',
            protocol='chat',model='fixture',stream=False,desktop_auth='none',desktop_tools='ask',
            max_rounds=12,max_calls=12,tool_timeout_ms=10000,max_output_bytes=65536)))
        (home/'input').write_text('Inspect host capabilities')
        p = subprocess.run([host,state,home/'cfg',home/'input','deny'],capture_output=True,
                           timeout=40,check=True,env=dict(os.environ,HOME=str(home)))
        result = json.loads(p.stdout)
        assert peer.names and {'host_exec','capabilities','job_status','job_output'}<=peer.names, sorted(peer.names or [])
        assert not {'shell','job_start','docker_compose_up','probe_readonly'} & peer.names
        tools = [x['content'] for x in result['messages'] if x['role']=='tool']
        print(query,mode,len(tools),result['prompts'],bool(peer.job),flush=True)
        return result['prompts'],tools


if __name__=='__main__':
    library,host,output = map(lambda x:Path(x).resolve(),sys.argv[1:])
    sdk = SDK(library)
    with http.server.ThreadingHTTPServer(('127.0.0.1',0),Model) as peer:
        threading.Thread(target=peer.serve_forever,daemon=True).start()
        try:
            prompts,tools = run('/usr/bin/uname',[],'program:uname')
            assert not prompts and 'Darwin' in tools[-1],tools
            prompts,tools = run('/usr/bin/basename',['/tmp/fixture'],'program:/usr/bin/basename')
            assert prompts==['host_exec'] and not peer.job,tools
            for name in ['sh','env','../bin/ls','/tmp/fixture','not-a-real-local-cli-123']:
                prompts,tools = run(None,None,'program:'+name)
                assert json.loads(tools[0])['state']!='ok'
            docker = '/usr/local/bin/docker'
            image = 'sha256:'+'0'*64
            for mode in ['agent','full-access','request']:
                prompts,tools = run(docker,['image','rm',image],'program:docker',mode)
                assert prompts==['host_exec'] and not peer.job,tools
            for bad in [['image','rm','-f',image],['rmi',image,image],['image','prune'],['rmi','latest'],['container','rm','x'],['system','prune']]:
                prompts,tools = run(docker,bad,'program:docker')
                assert not prompts and not peer.job,tools
            print('PASS general CLI, identity discovery, host job output, unsafe inputs and image review')
        finally:
            peer.shutdown()
