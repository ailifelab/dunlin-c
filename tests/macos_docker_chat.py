"""Native desktop loopback. Only Docker reads ever dispatch. Every approval is denied."""
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
from pathlib import Path
from desktop_skill_draft_management import SDK, wire


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        test = self.server
        if not test.requests:
            message = dict(role='assistant', content=None, tool_calls=[
                dict(id='owned-call', type='function',
                     function=dict(name=test.tool, arguments=json.dumps(test.args)))])
            finish = 'tool_calls'
        else:
            message = dict(role='assistant', content='done')
            finish = 'stop'
        test.requests.append(body)
        raw = wire(dict(choices=[dict(index=0, message=message, finish_reason=finish)]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def exercise(peer, sdk, host, output, tool, args, mode='agent', policy='ask', bound=False):
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        root = Path(tmp)
        state = root / 'state'
        state.mkdir(mode=0o700)
        (root / 'work').mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        try:
            assert sdk.lib.dc_add_chat(db, b'owned', b'Docker', os.fsencode(root / 'work') if bound else b'')
            sdk.get(db, 'permissions.set', chat='owned', mode=mode)
        finally:
            sdk.lib.dc_close(db)
        peer.requests, peer.tool, peer.args = [], tool, args
        cfg = dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1', model='owned-docker',
                   protocol='chat', stream=False, desktop_auth='none', desktop_tools=policy,
                   max_rounds=4, max_calls=4, max_output_bytes=65536, tool_timeout_ms=10000)
        (root/'config').write_bytes(wire(cfg))
        (root/'input').write_text('列出本机所有 Docker 容器，包括已停止的容器。')
        run = subprocess.run([host, state, root/'config', root/'input', 'deny'],
                             capture_output=True, timeout=40, check=True)
        data = json.loads(run.stdout)
        assert peer.requests, str(data['result'])[:165]
        names = {x['function']['name'] for x in peer.requests[0].get('tools', [])}
        print(mode, policy, bound, tool, sorted(n for n in names if n.startswith('docker_')),
              data['prompts'], flush=True)
        if policy == 'noTools':
            assert not any(n.startswith('docker_') for n in names)
        else:
            assert 'docker_ps' in names
            assert ('docker_remove_stopped' in names) == (policy == 'ask')
            if not bound:
                assert not {'shell','job_start','docker_compose_ps','docker_compose_up'} & names
                assert {'capabilities','docker_images'} <= names
                assert ('host_exec' in names) == (policy == 'ask')
            else:
                assert 'docker_compose_ps' in names
        if tool == 'docker_ps' and policy != 'noTools':
            assert not data['prompts']
            receipt = json.loads(next(m['content'] for m in data['messages'] if m['role']=='tool'))
            assert receipt['action']=='docker_ps' and receipt['exit_code']==0
            rows = [json.loads(line) for line in receipt['output'].splitlines() if line]
            assert all(set(x)=={'ID','Names','Image','State','Status','CreatedAt'} and len(x['ID'])==64 for x in rows)
            print('PASS local signed broker rows', len(rows), 'exited', sum(x['State']=='exited' for x in rows))
        if tool == 'docker_images':
            assert not data['prompts']
            receipt = json.loads(next(m['content'] for m in data['messages'] if m['role']=='tool'))
            assert receipt['action']=='docker_images' and receipt['exit_code']==0
            rows = [json.loads(line) for line in receipt['output'].splitlines() if line]
            assert all(set(x)=={'ID','Repository','Tag','Size','CreatedAt'} and
                       x['ID'].startswith('sha256:') and len(x['ID'])==71 for x in rows)
            print('PASS actual image list rows',len(rows))
        return data['prompts']


if __name__ == '__main__':
    sdk_path, host, output = [Path(x).resolve() for x in sys.argv[1:]]
    sdk = SDK(sdk_path)
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Peer) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            def run(*args, **kw):
                return exercise(peer, sdk, host, output, *args, **kw)
            run('docker_ps', {})
            run('docker_images', {})
            run('docker_ps', {}, policy='readOnly')
            run('docker_ps', {}, policy='noTools')
            run('docker_ps', {}, bound=True)
            remove = 'docker_remove_stopped'
            target = dict(container_id='0'*64, name='owned-never-delete')
            for mode in ['agent','full-access','request']:
                assert run(remove, target, mode=mode)==[remove]
            for invalid in [dict(target, force=True), dict(target, container_id='short'),
                            dict(target, name='-v'), dict(target, name='a/b')]:
                assert not run(remove, invalid)
            assert not run(remove, target, policy='readOnly')
            assert not run('docker_compose_ps', dict(compose_file='compose.yml'))
            print('PASS tools, policy, per-container denial and input validation')
        finally:
            peer.shutdown()
