#!/usr/bin/env python3
"""Signed local host, loopback model, and owned approvals only."""
import http.server
import json
import os
from pathlib import Path
import socket as sockets
import sqlite3
import subprocess
import sys
import threading
import time

from desktop_skill_draft_management import SDK, wire


sdk_path, host, root = (Path(p).resolve() for p in sys.argv[1:4])
baseline = '--baseline' in sys.argv[4:]
volume_regression = '--volumes' in sys.argv[4:]
project_regression = '--project-scope' in sys.argv[4:]
node_regression = '--node-arguments' in sys.argv[4:]
root.mkdir()
sdk = SDK(sdk_path)
docker = '/usr/local/bin/docker'
socket = Path.home() / '.docker/run/docker.sock'
engine = [docker, '--host', 'unix://' + str(socket)]
image = 'ubuntu:24.04'
real_engine = not node_regression and not baseline and socket.is_socket() and subprocess.run(
    [*engine, 'image', 'inspect', image], stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL, timeout=10).returncode == 0


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert not body['messages'][0].get('content', '').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2')
            peer = self.server
            action = None
            if peer.steps == 0:
                action = peer.action
            elif peer.poll:
                last = next(row for row in reversed(body['messages']) if row['role'] == 'tool')
                if last['content'].startswith('{'):
                    receipt = json.loads(last['content'])
                    if receipt.get('state') == 'submitted' and receipt.get('job_id'):
                        peer.job_id = receipt['job_id']
                    if receipt.get('state') in {'completed','failed','cancelled','unknown'}:
                        peer.job_status = receipt
                    if peer.job_id and not peer.job_status:
                        time.sleep(.06)
                        action = ('job_status', {'job_id': peer.job_id})
            peer.steps += 1
            reply = dict(role='assistant', content='Owned fixture complete')
            if action:
                reply = dict(role='assistant', tool_calls=[dict(id=f'owned-{peer.steps}', type='function',
                             function=dict(name=action[0], arguments=json.dumps(action[1])))])
            payload = wire(dict(choices=[dict(index=0,message=reply,finish_reason='tool_calls' if action else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Type','application/json')
            self.send_header('Content-Length',str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            self.server.errors.append(repr(error))
            self.send_error(500)


def run(peer, label, action, mode, expected_prompt, expected_risk=None, poll=False):
    case = root / label
    case.mkdir()
    data = case / 'data'
    data.mkdir(mode=0o700)
    work = root / 'work'
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store and sdk.lib.dc_add_chat(store,b'owned',b'Owned run',os.fsencode(work))
    sdk.get(store,'permissions.set',chat='owned',mode=mode)
    sdk.lib.dc_close(store)
    settings = case / 'settings.json'
    settings.write_bytes(wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',
        model='owned',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',
        max_rounds=120,max_calls=128,tool_timeout_ms=12000,max_output_bytes=131072)))
    task = case / 'input.txt'
    task.write_text('Run the owned bounded fixture action.')
    peer.action,peer.steps,peer.errors=action,0,[]
    peer.poll,peer.job_id,peer.job_status=poll,None,None
    env = dict(os.environ, DYLD_LIBRARY_PATH=str(sdk_path.parent))
    result = subprocess.run([host,data,settings,task,'deny'],env=env,capture_output=True,text=True,timeout=40)
    assert result.returncode==0,result.stderr
    reply=json.loads(result.stdout)
    assert not peer.errors,peer.errors
    assert reply['prompts']==([action[0]] if expected_prompt else []),reply
    with sqlite3.connect(data/'conversations.sqlite') as db:
        has_risk=db.execute("SELECT 1 FROM sqlite_master WHERE name='grant_risk_v2'").fetchone()
        rows=db.execute('SELECT risk,rule,via FROM grant_risk_v2').fetchall() if has_risk else []
        if expected_risk:
            assert len(rows)==1 and rows[0][0]==expected_risk and rows[0][2]=='host_policy',rows
    print(label,reply['result']['status'],rows,flush=True)
    return reply,peer.job_status


work=root/'work'
work.mkdir()
(work/'hello.js').write_text("require('node:fs').writeFileSync('owned-snapshot.txt','discard'); console.log('OWNED-NODE-OK');")
(work/'compose.yml').write_text(f'services:\n  owned:\n    image: {image}\n    command: ["/bin/sleep", "30"]\n    read_only: true\n')
(work/'ports.yml').write_text(f'services:\n  owned:\n    image: {image}\n    ports: ["0.0.0.0:48149:80"]\n')
(work/'volumes.yml').write_text(f'''services:
  owned:
    image: {image}
    command: ["/bin/sleep", "60"]
    restart: unless-stopped
    volumes: ["data:/owned"]
volumes:
  data: {{}}
''')
(work/'bind.yml').write_text(f'''services:
  owned:
    image: {image}
    volumes: ["./bind:/owned"]
''')
(work/'bind').mkdir()
os.mkfifo(work/'bind/control-pipe')  # A special file in a directory bind requires review.
(work/'Dockerfile').write_text(f'FROM {image}\n')
(work/'build.yml').write_text(f'services:\n  owned:\n    image: {image}\n    build: .\n')
project=f'{work.stat().st_dev}:{work.stat().st_ino}'
import hashlib
derived='dunlin-'+hashlib.sha256(project.encode()).hexdigest()[:32]
with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
    threading.Thread(target=peer.serve_forever,daemon=True).start()
    try:
        node=('shell',{'command':'node hello.js'})
        docker_up=('docker_compose_up',{'compose_file':'compose.yml'})
        if node_regression:
            (work/'deploy').mkdir()
            script = work/'deploy/pack-deploy.mjs'
            script.write_text("""
import { existsSync, readFileSync, writeFileSync } from 'node:fs';
if (existsSync('.env') || existsSync('deploy/.git') || existsSync('alias')) process.exit(42);
writeFileSync('discard.txt', 'private');
console.log(readFileSync('server.js','utf8') + ':' + process.argv.slice(2).join(','));
""")
            project_input = 'X' * 11998
            (work/'server.js').write_text(project_input)
            (work/'.env').write_text('PRIVATE')
            (work/'deploy/.git').mkdir()
            (work/'alias').symlink_to('server.js')
            executable = '/opt/homebrew/bin/node'
            command = ('exec',dict(executable=executable,argv=['deploy/pack-deploy.mjs','2']))
            cases = [
                ('relative',command,'2'),
                ('absolute',('exec',dict(executable=executable,argv=[str(script),'--meta'])),'--meta'),
                ('shell',('shell',dict(command=executable+' deploy/pack-deploy.mjs 2')),'2'),
            ]
            for label,action,expected in cases:
                reply,_=run(peer,label,action,'agent',False,'workspace-command')
                receipt=json.loads(next(m['content'] for m in reply['messages'] if m['role']=='tool'))
                assert receipt['inputSnapshot'] and receipt['exit_code']==0,receipt
                assert not receipt['outputLimitReached'] and receipt['output'].strip()==project_input+':'+expected
                assert not (work/'discard.txt').exists()
            run(peer,'request',command,'request',True)
            (work/'sample.test.js').write_text("console.log('OWNED-TEST-OK')")
            reply,_=run(peer,'tests',('exec',dict(executable=executable,argv=['--test'])),
                        'agent',False,'workspace-command')
            receipt=json.loads(next(m['content'] for m in reply['messages'] if m['role']=='tool'))
            assert receipt['inputSnapshot'] and receipt['exit_code']==0 and 'OWNED-TEST-OK' in receipt['output'],receipt
            for label,argv in [('inline',['-e','1']),('outside',['../outside.js','2']),
                               ('credential',[str(script),'.env']),('traversal',[str(script),'../other']),
                               ('preload',['--require','abc',str(script)])]:
                run(peer,label,('exec',dict(executable=executable,argv=argv)),'agent',True)
            reply,_=run(peer,'single',node,'agent',False,'workspace-command')
            assert 'OWNED-NODE-OK' in json.dumps(reply) and not (work/'owned-snapshot.txt').exists()
        elif project_regression:
            assert real_engine, 'requires Docker Desktop and a cached ubuntu:24.04'
            context=work/'src'
            context.mkdir()
            (context/'Dockerfile').write_text(f'FROM {image}\nCOPY marker /build-marker\n')
            (context/'marker').write_text('owned')
            output=work/'results'
            output.mkdir()
            with sockets.socket() as sock:
                sock.bind(('127.0.0.1',0))
                port=sock.getsockname()[1]
            file=work/'local.yml'
            file.write_text(f"""services:
  owned:
    build: ./src
    command: ["/bin/sh", "-c", "cat /build-marker /input/marker > /output/proof && sleep 120"]
    volumes: ["./src:/input:ro", "./results:/output:rw"]
    ports: ["127.0.0.1:{port}:8080"]
""")
            up=('docker_compose_up',{'compose_file':file.name})
            run(peer,'project-request',up,'request',True)
            for invalid in ['ports.yml','bind.yml','build.yml']:
                run(peer,'review-'+invalid,('docker_compose_up',{'compose_file':invalid}),'agent',True)
            try:
                _,status=run(peer,'project-agent',up,'agent',False,'workspace-container',poll=True)
                assert status and status['exit_code']==0,status
                assert (output/'proof').read_text()=='ownedowned'
                container=subprocess.check_output([*engine,'compose','-f',str(file),'-p',derived,'ps','-q','owned'],text=True).strip()
                inspect,=json.loads(subprocess.check_output([*engine,'inspect',container]))
                assert inspect['NetworkSettings']['Ports']['8080/tcp']==[{'HostIp':'127.0.0.1','HostPort':str(port)}]
                _,logs=run(peer,'project-logs',('docker_compose_logs',{'compose_file':file.name}),
                           'agent',False,poll=True)
                assert logs and logs['exit_code']==0,logs
                print('PASS built project image, read input, wrote project file and published only on loopback',flush=True)
            finally:
                subprocess.run([*engine,'compose','-f',str(file),'-p',derived,'down','--rmi','local'],check=True,timeout=30)
        elif volume_regression:
            volume_up=('docker_compose_up',{'compose_file':'volumes.yml'})
            if baseline:
                run(peer,'compose-volume-baseline',volume_up,'agent',True)
                raise SystemExit(0)
            assert real_engine, 'A local Docker Desktop engine with the cached fixture image is required'
            run(peer,'compose-volume-request',volume_up,'request',True)
            run(peer,'compose-volume-bind',('docker_compose_up',{'compose_file':'bind.yml'}),'agent',True)
            run(peer,'compose-volume-build',('docker_compose_up',{'compose_file':'build.yml'}),'agent',True)
            run(peer,'compose-volume-ports',('docker_compose_up',{'compose_file':'ports.yml'}),'agent',True)
            volume=derived+'_data'
            for phase in ('fresh','existing'):
                _,status=run(peer,'compose-volume-'+phase,volume_up,'agent',False,'workspace-container',poll=True)
                assert status and status['state']=='completed' and status['exit_code']==0,status
                detail,=json.loads(subprocess.check_output([*engine,'volume','inspect',volume],timeout=10))
                assert detail['Driver']=='local' and detail['Scope']=='local' and not detail['Options']
                assert detail['Labels']['com.docker.compose.project']==derived
                assert detail['Labels']['com.docker.compose.volume']=='data'
            found=subprocess.check_output([*engine,'ps','-aq','--filter','label=com.docker.compose.project='+derived],
                                           text=True,timeout=10)
            assert found.strip()
            subprocess.run([*engine,'compose','-f',str(work/'volumes.yml'),'-p',derived,'down','--volumes'],
                           check=True,capture_output=True,timeout=25)
            subprocess.run([*engine,'volume','create','--label','com.docker.compose.project=other-fixture',volume],
                           check=True,capture_output=True,timeout=10)
            try:
                _,status=run(peer,'compose-volume-foreign',volume_up,'agent',False,'workspace-container',poll=True)
                assert status and status['state']=='completed' and status['exit_code']==126,status
                assert not subprocess.check_output([*engine,'ps','-aq','--filter',
                    'label=com.docker.compose.project='+derived],timeout=10).strip()
            finally:
                subprocess.run([*engine,'volume','rm',volume],check=True,capture_output=True,timeout=10)
            print('PASS actual Docker project-local volume created and reused; foreign volume cannot start a container',flush=True)
        elif baseline:
            run(peer,'node-baseline',node,'agent',True)
            run(peer,'compose-baseline',docker_up,'agent',True)
        else:
            run(peer,'node-request',node,'request',True)
            run(peer,'node-inline',('shell',{'command':'node -e "console.log(1)"'}),'agent',True)
            reply,_=run(peer,'node-agent',node,'agent',False,'workspace-command')
            assert reply['result']['status']=='completed' and 'OWNED-NODE-OK' in json.dumps(reply)
            assert not (work/'owned-snapshot.txt').exists()
            run(peer,'compose-request',docker_up,'request',True)
            run(peer,'compose-ports',('docker_compose_up',{'compose_file':'ports.yml'}),'agent',True)
            broker=host.parents[1]/'Helpers/dunlin-docker-broker'
            for spec in ('compose.yml','ports.yml'):
                refused=subprocess.run([broker,work,'docker_compose_up',spec,str(work.stat().st_dev),
                    str(work.stat().st_ino),'0'*64],capture_output=True,text=True,timeout=5)
                assert refused.returncode==126 and 'approved-compose-plan-changed' in refused.stderr,refused
            print('Signed broker rejects a changed digest and a port-publishing plan before dispatch',flush=True)
            _,status=run(peer,'compose-agent',docker_up,'agent',False,'workspace-container',poll=True)
            assert status, 'Docker job must reach a terminal state'
            if real_engine:
                assert status['state']=='completed' and status['exit_code']==0,status
                found=subprocess.check_output([*engine,'ps','-aq','--filter','label=com.docker.compose.project='+derived],text=True,timeout=10)
                assert found.strip()
            print('Docker engine and owned container verified:',real_engine,flush=True)
    finally:
        try:
            if real_engine:
                compose_file='volumes.yml' if volume_regression else 'compose.yml'
                cleanup=['down','--volumes'] if volume_regression else ['down']
                subprocess.run([*engine,'compose','-f',str(work/compose_file),'-p',derived,*cleanup],
                    stdout=subprocess.DEVNULL,stderr=subprocess.PIPE,timeout=25,check=True)
        finally:
            peer.shutdown()
