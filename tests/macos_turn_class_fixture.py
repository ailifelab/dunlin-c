#!/usr/bin/env python3
"""Manual native approval fixture: finite benign SSH proposals, own sshd/data.

No AX driver and no approval callback: the operator must choose in the real App.
Keeps the launcher alive so the task runtime does not reap its native child.
Parent owns archival/cleanup; generated private keys are removed on exit.
"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import pwd
import shlex
import socket
import subprocess
import sys
from threading import Thread
import time
from desktop_skill_draft_management import SDK
from macos_native_chat_steer import seed, CHAT

p = argparse.ArgumentParser(__doc__)
p.add_argument('--sdk', required=True, type=Path)
p.add_argument('--app', required=True, type=Path)
p.add_argument('--output', required=True, type=Path)
p.add_argument('--report', required=True, type=Path)
args = p.parse_args()
root, report = args.output.resolve(), args.report.resolve()
root.mkdir(mode=0o700, parents=True, exist_ok=False); report.mkdir(parents=True, exist_ok=True)
for name in ['data', 'home', 'tmp', 'work', 'ssh']: (root/name).mkdir(mode=0o700)
requests, errors = [], []
app = sshd = server = None
keys = [root/'ssh/host-key', root/'ssh/client-key']
def save(name, value): (report/name).write_text(json.dumps(value, ensure_ascii=False, indent=2)+'\n')
def port():
    with socket.socket() as sock: sock.bind(('127.0.0.1', 0)); return sock.getsockname()[1]
ssh_port = port()
base = ['ssh', '-i', str(keys[1]), '-oUserKnownHostsFile='+str(root/'ssh/known_hosts'),
        '-oBatchMode=yes', '-o', 'ConnectTimeout=8', '-p', str(ssh_port)]
def call(host, label):
    command = shlex.join([*base, pwd.getpwuid(os.getuid()).pw_name+'@'+host])+' echo '+label+'; hostname'
    return dict(id=label, type='function', function=dict(name='shell', arguments=json.dumps(dict(command=command))))
def chunk(delta, finish=None):
    return b'data: '+json.dumps(dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])).encode()+b'\n\n'
class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_): pass
    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert not self.headers.get('Authorization')
            requests.append(body); save('native-requests.json', requests)
            users = [m['content'] for m in body['messages'] if m['role']=='user']
            prompt = users[-1]
            last = body['messages'][-1]
            if last['role']=='user':
                if prompt=='TURN_CLASS_PRIMARY': calls = [call('127.0.0.1', 'FIRST'), call('127.0.0.1', 'SECOND'), call('localhost', 'OTHER_HOST')]
                else: calls = [call('127.0.0.1', prompt.replace('TURN_CLASS_', ''))]
                for index, row in enumerate(calls): row['index'] = index
                raw = chunk(dict(role='assistant', tool_calls=calls))+chunk({}, 'tool_calls')+b'data: [DONE]\n\n'
            else:
                if prompt in ['TURN_CLASS_STOP', 'TURN_CLASS_IDENTITY']:
                    save('native-held.json', dict(prompt=prompt, requests=len(requests)))
                    # Operator uses Stop or identity transition; no tool is dispatched here.
                    deadline = time.monotonic()+240
                    while not (root/'release').exists() and app.poll() is None and time.monotonic()<deadline:
                        time.sleep(.05)
                raw = chunk(dict(role='assistant', content='Owned SSH receipt observed.'))+chunk({}, 'stop')+b'data: [DONE]\n\n'
            self.send_response(200); self.send_header('Content-Type', 'text/event-stream'); self.send_header('Content-Length', str(len(raw))); self.end_headers(); self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError): pass
        except BaseException as error:
            errors.append(repr(error)); save('native-errors.json', errors)
try:
    for key in keys: subprocess.run(['/usr/bin/ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-f', str(key)], check=True)
    account = pwd.getpwuid(os.getuid()).pw_name
    config = root/'ssh/sshd_config'
    config.write_text('\n'.join(['ListenAddress 127.0.0.1', 'Port '+str(ssh_port), 'HostKey '+str(keys[0]),
        'PidFile '+str(root/'ssh/sshd.pid'), 'AuthorizedKeysFile '+str(keys[1])+'.pub', 'StrictModes no',
        'UsePAM no', 'PasswordAuthentication no', 'KbdInteractiveAuthentication no', 'PubkeyAuthentication yes',
        'AllowUsers '+account, 'PermitUserEnvironment no', 'AllowTcpForwarding no', 'AllowAgentForwarding no',
        'X11Forwarding no', 'PermitTunnel no', 'LogLevel VERBOSE', '']))
    (root/'ssh/known_hosts').write_text('[127.0.0.1]:'+str(ssh_port)+' '+keys[0].with_suffix('.pub').read_text())
    with (report/'native-sshd.log').open('wb') as ssh_log:
        sshd = subprocess.Popen(['/usr/sbin/sshd', '-D', '-e', '-f', str(config)], stdout=ssh_log, stderr=ssh_log)
        for _ in range(100):
            assert sshd.poll() is None
            try:
                with socket.create_connection(('127.0.0.1', ssh_port), timeout=.1): break
            except OSError: time.sleep(.02)
        else: raise RuntimeError('owned sshd unavailable')
        server = ThreadingHTTPServer(('127.0.0.1', 0), Peer); server.daemon_threads=True
        Thread(target=server.serve_forever, daemon=True).start()
        identity = seed(args.sdk.resolve(), root/'data', root/'work', server.server_port)
        # Create a second isolated identity, with its own model and chat.
        sdk = SDK(args.sdk.resolve()); catalog = sdk.lib.dc_identity_open(os.fsencode(root/'data')); assert catalog
        created = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"create","id":"owned-turn-second","name":"Turn Second","kind":"person","members":[]}')); assert created['ok'], created
        rows = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))['data']
        other = Path(next(row['directory'] for row in rows if row['id']=='owned-turn-second'))
        sdk.lib.dc_identity_close(catalog)
        db = sdk.lib.dc_open(os.fsencode(other)); assert db
        sdk.get(db, 'config.save', revision=0, providers=[], models=[dict(id='owned-native-steer-model', name='Owned SSH model', model='owned-native-steer-model', protocolName='chat', endpoint=f'http://127.0.0.1:{server.server_port}/v1', authentication='none', maxOutput=256)])
        assert sdk.lib.dc_add_chat(db, CHAT.encode(), b'Owned SSH second identity', os.fsencode(root/'work'))
        sdk.get(db, 'chats.update', id=CHAT, field='model', value='owned-native-steer-model'); sdk.lib.dc_close(db)
        env = dict(os.environ, HOME=str(root/'home'), CFFIXED_USER_HOME=str(root/'home'), TMPDIR=str(root/'tmp'), NO_PROXY='127.0.0.1,localhost', no_proxy='127.0.0.1,localhost')
        for key in ['HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY']: env[key]=env[key.lower()]='http://127.0.0.1:1'
        executable = args.app.resolve()/'Contents/MacOS/Dunlin Copilot'
        with (report/'native-app.log').open('wb') as output:
            app = subprocess.Popen([str(executable), '--data-dir', str(root/'data')], cwd=root, env=env, stdout=output, stderr=output)
            save('native-ready.json', dict(pid=app.pid, app=str(args.app.resolve()), data=str(root/'data'), identity=str(identity), secondIdentity=str(other), project=str(root/'work'), sshPort=ssh_port, modelPort=server.server_port, proposals={key:[call('127.0.0.1', key)] for key in ['FIRST','SECOND','STOP','IDENTITY']}))
            print('READY', app.pid, flush=True)
            while app.poll() is None: time.sleep(.1)
            save('native-exit.json', dict(exit=app.returncode, errors=errors))
finally:
    if app is not None and app.poll() is None: app.terminate(); app.wait(timeout=10)
    if server is not None: server.shutdown(); server.server_close()
    if sshd is not None and sshd.poll() is None: sshd.terminate(); sshd.wait(timeout=5)
    for key in keys: key.unlink(missing_ok=True)
    save('native-key-cleanup.json', dict(privateKeysRemoved=[str(key) for key in keys], allAbsent=all(not key.exists() for key in keys)))
