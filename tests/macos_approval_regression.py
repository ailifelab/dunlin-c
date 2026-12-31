"""Loopback model and native macOS approval flow, with isolated fixture paths."""
import argparse
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import threading

from desktop_fixture_sqlite import isolated_sqlite as sqlite3
from macos_authorization_v2_flow import AP, CA, EV, Hooks, P, S, Peer, SDK, wire


class RejectReviewPeer(Peer):
    def do_POST(self):
        self.server.answer = 'not a verdict'
        super().do_POST()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('sdk', type=Path)
    parser.add_argument('scratch', type=Path)
    args = parser.parse_args()
    root = args.scratch.resolve()
    root.mkdir()
    home = root / 'home'
    home.mkdir()
    os.environ['HOME'] = str(home)
    sdk = SDK(args.sdk)
    sdk.lib.dc_run_with_secret.argtypes = [P, S, S, S, C.POINTER(Hooks), S]
    sdk.lib.dc_run_with_secret.restype = P

    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), RejectReviewPeer) as peer:
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        try:
            def run(case, mode, actions, manual=False, register_ssh=False):
                work = root / case / 'work'
                work.mkdir(parents=True)
                data = root / case / 'state'
                data.mkdir(mode=0o700)
                store = sdk.lib.dc_open(os.fsencode(data))
                assert store
                try:
                    assert sdk.lib.dc_add_chat(store, b'owned', b'Approval regression', os.fsencode(work))
                    sdk.get(store, 'permissions.set', chat='owned', mode=mode)
                    if register_ssh:
                        key, known = data / 'fixture-key', data / 'fixture-known-hosts'
                        for path in (key, known):
                            path.touch(mode=0o600)
                        sdk.get(store, 'remote_hosts.save', expectedRevision=0,
                                host=dict(name='owned-ssh', host='127.0.0.1', port=1,
                                          user='fixture', identity=str(key), known_hosts=str(known)))
                    peer.case, peer.original = case, 'Write the fixture receipt in this workspace.'
                    peer.actions, peer.steps, peer.reviews = actions, 0, []
                    if case == 'repo-metadata':
                        (work / '.git').mkdir()
                    if case == 'path-race':
                        (work / 'target').mkdir()
                        (work.parent / 'outside').mkdir()
                    if case == 'stale-version':
                        (work / 'receipt.txt').write_text('independent edit')
                    if case == 'audit-failure':
                        with sqlite3.connect(data / 'conversations.sqlite') as db:
                            db.executescript(
                                'CREATE TABLE grant_risk_v2(grant_id INTEGER PRIMARY KEY,risk TEXT NOT NULL,'
                                'rule TEXT NOT NULL,via TEXT NOT NULL,model TEXT NOT NULL,decision TEXT NOT NULL,'
                                'reason TEXT NOT NULL,downgraded INTEGER NOT NULL,at INTEGER NOT NULL);'
                                'CREATE TRIGGER owned_audit_fault BEFORE INSERT ON grant_risk_v2 BEGIN '
                                "SELECT RAISE(ABORT,'owned audit failure'); END;")
                    prompts = []

                    @EV
                    def event(_, name, _raw):
                        if case == 'path-race' and name == b'tool.start':
                            target = work / 'target'
                            target.rename(work / 'held')
                            target.symlink_to(work.parent / 'outside', target_is_directory=True)

                    @AP
                    def approve(_, name, raw):
                        prompts.append([name.decode(), json.loads(raw)])
                        return int(manual)

                    hooks = Hooks(None, event, approve, CA(lambda *_: 0))
                    config = dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',
                                  model='owned-approval', protocol='chat', stream=False,
                                  desktop_auth='none', desktop_tools='ask', max_rounds=12,
                                  max_calls=12, timeout_ms=15000, tool_timeout_ms=3000)
                    result = sdk.take(sdk.lib.dc_run_with_secret(
                        store, b'owned', wire(config), peer.original.encode(), C.byref(hooks), b''))
                    messages = sdk.take(sdk.lib.dc_messages(store, b'owned'))
                    grants = sdk.get(store, 'grants.list', chat='owned')
                    return result, prompts, list(peer.reviews), messages, grants, work
                finally:
                    sdk.lib.dc_close(store)

            for mode in ['request', 'agent', 'full-access']:
                actions = [
                    ('shell', {'command': 'sleep 0'}),
                    ('shell', {'command': 'sleep 1'}),
                    ('exec', {'executable': '/bin/sleep', 'argv': ['0']}),
                    ('shell', {'command': f'lsof -nP -iTCP:{peer.server_port} -sTCP:LISTEN'}),
                ]
                result, prompts, reviews, messages, grants, _ = run(mode, mode, actions)
                assert result['status'] == 'completed' and not prompts and not reviews and not grants, (mode, result, prompts, grants)
                receipts = [json.loads(m['content']) for m in messages if m['role'] == 'tool']
                assert len(receipts) == len(actions) and all(
                    r.get('exit_code') == 0 and not r.get('effectApplied') for r in receipts), receipts
                assert '(LISTEN)' in receipts[-1]['output'], receipts[-1]
            print('PASS sleep durations and exact TCP listener observation: zero prompts or grants in all three modes')

            write = ('write_file', {'path': 'receipt.txt', 'text': 'isolated fixture', 'expected_sha256': 'new'})
            update = ('patch_file', dict(path='receipt.txt', old_text='isolated fixture',
                new_text='updated by host policy', expected_sha256=hashlib.sha256(b'isolated fixture').hexdigest()))
            mkdir = ('mkdir_workspace', {'path': 'output'})
            result, prompts, reviews, _, grants, work = run(
                'policy', 'agent', [write, update, mkdir, mkdir])
            assert not prompts and not reviews and result['status'] == 'completed', (result, prompts, reviews)
            assert (work / 'receipt.txt').read_text() == 'updated by host policy' and (work / 'output').is_dir()
            assert len(grants) == 4 and all(
                g['authorization']['via'] == 'host_policy' and g['authorization']['decision'] == 'allow'
                and g['audit']['via'] == 'host_policy' for g in grants), grants
            result, prompts, reviews, _, grants, work = run('request-write', 'request', [write])
            assert result['status'] == 'denied' and prompts == [list(write)] and not reviews, (result, prompts, reviews)
            assert not (work / 'receipt.txt').exists() and grants[0]['authorization']['via'] == 'host_envelope'
            print('PASS agent creates, patches and makes directories without model or UI; request still asks')

            def ssh(command):
                return ('ssh_exec', dict(target='owned-ssh', command=command, timeout_ms=1000))

            for i, command in enumerate([
                    'fixture-' + os.urandom(8).hex() + ' --format=json',
                    'for item in one two; do printf "%s" "$item"; done | tr a-z A-Z',
                    'value=$(printf fresh) && printf "%s" "$value"']):
                _, prompts, reviews, messages, grants, _ = run(
                    f'new-syntax-{i}', 'agent', [ssh(command)], register_ssh=True)
                assert not prompts and not reviews and len(grants) == 1, (command, prompts, grants)
                assert grants[0]['authorization']['via'] == 'host_policy'
                assert grants[0]['authorization']['rule'] == 'ordinary-action'
                assert 'Signed dunlin-ssh-broker unavailable' in json.dumps(messages)

            inspection = ssh('cd /srv/project && docker compose ps && ls -l --time-style=long-iso server.js')
            _, prompts, reviews, messages, grants, _ = run(
                'ssh-inspection', 'agent', [inspection], register_ssh=True)
            assert not prompts and not reviews and len(grants) == 1, (prompts, reviews, grants, messages)
            assert grants[0]['authorization']['via'] == 'host_policy', grants
            assert grants[0]['authorization']['rule'] == 'registered-ssh-inspection', grants
            assert 'Signed dunlin-ssh-broker unavailable' in json.dumps(messages), messages
            for i, command in enumerate([
                    "hostname && cd /home/fixture/project && docker compose ps --quiet",
                    "wc -c /tmp/fixture.b64 && stat /tmp/fixture.b64",
                    "printf '%s' 'literal' | wc -c",
                    "cat README.md | grep -i title | head -n 2",
                    "mkdir -p /home/fixture/project/output && ls -la /home/fixture/project/output",
                    "docker container ls -a && docker volume ls && docker system df",
                    "cd /srv/project && sha256sum archive.tar && test -f archive.tar"]):
                _, prompts, reviews, messages, grants, _ = run(
                    f"ssh-ordinary-{i}", "agent", [ssh(command)], register_ssh=True)
                assert not prompts and not reviews and len(grants) == 1, (command, prompts, grants)
                assert grants[0]["authorization"]["via"] == "host_policy", grants
                assert "Signed dunlin-ssh-broker unavailable" in json.dumps(messages), messages
            for mode in ("request", "agent", "full-access"):
                for i, command in enumerate(("hostname && sudo true", "docker ps; rm -rf /",
                                              "if true; then sudo true; fi", "for i in a; do sudo true; done",
                                              "env sh -c 'mkfs.ext4 /dev/disk1'", "dd of=/dev/disk0")):
                    _, prompts, reviews, messages, grants, _ = run(
                        f"ssh-blocked-{mode}-{i}", mode, [ssh(command)], register_ssh=True)
                    assert not prompts and not reviews and not grants, (command, prompts, grants)
                    assert "hard-refusal" in json.dumps(messages), messages
            print("PASS ordinary remote effects auto-approved, hard refusals before grants in all modes")
            append = ssh("printf '%s' 'chunk-data' >> /tmp/owned-deploy.b64")
            structured = ('ssh_exec', dict(target='owned-ssh', timeout_ms=1000,
                                          write=dict(path='/tmp/owned-notes.txt', offset=0, text='hello')))
            upload = '/tmp/sale_goods-upload/public/photo-viewer.js'
            create = f"cat > {upload} <<'DUNLIN_CHUNK_EOF'\nconst label = '库存批次';\nDUNLIN_CHUNK_EOF"
            tail = f"cat >> {upload} <<'END'\n}}\nEND\n\nwc -c {upload} && sha256sum {upload}"
            for case, action in [('ssh-append', append), ('ssh-write', structured),
                                 ('ssh-create-document', ssh(create)), ('ssh-verify-document', ssh(tail)),
                                 ('ssh-create', ssh('echo hello > /var/tmp/owned.txt'))]:
                _, prompts, reviews, messages, grants, _ = run(case, 'agent', [action], register_ssh=True)
                assert not prompts and not reviews and len(grants)==1, (case, prompts, grants)
                authorization = grants[0]['authorization']
                assert authorization['via']=='host_policy' and authorization['rule']=='registered-ssh-write'
                assert 'Signed dunlin-ssh-broker unavailable' in json.dumps(messages), messages
            for case, mode, action in [
                ('document-expand', 'agent', ssh(create.replace("'DUNLIN_CHUNK_EOF'", 'DUNLIN_CHUNK_EOF'))),
                ('document-extra', 'agent', ssh(tail + ' && echo more')),
                ('document-target', 'agent', ssh(tail.replace('sha256sum ' + upload, 'sha256sum /tmp/other'))),
                ('document-header', 'agent', ssh(create.replace(" <<", "; id <<"))),
                ('document-unclosed', 'agent', ssh(create[:-1])),
                ('write-mixed', 'agent', ssh('echo hello > /tmp/owned.txt && rm -f other')),
                ('write-expansion', 'agent', ssh('echo $(id) > /tmp/owned.txt')),
                ('ssh-program', 'agent', ssh('hostname changed')),
                ('ssh-piped-write', 'agent', ssh('echo x | mkdir /tmp/fixture')),
                ('ssh-unknown', 'agent', ssh('unknown --version')),
                ('ssh-rewrite', 'agent', ssh('printf -v PATH /tmp')),
                ('ssh-mixed', 'agent', ssh('docker ps && rm -f owned-fixture-only')),
            ]:
                _, prompts, reviews, messages, grants, _ = run(case, mode, [action], register_ssh=True)
                assert not prompts and not reviews and len(grants) == 1, (case, prompts, grants)
                assert grants[0]['authorization']['rule'] == 'ordinary-action', grants
                assert grants[0]['authorization']['via'] == 'host_policy', grants
                assert 'Signed dunlin-ssh-broker unavailable' in json.dumps(messages)
            for case, mode, action in [
                ('document-manual', 'request', ssh(create)),
                ('document-hidden', 'agent', ssh(create.replace('public/', '.ssh/'))),
                ('document-parent', 'agent', ssh(create.replace('public/', '../'))),
                ('document-control', 'agent', ssh(create.replace('photo-viewer.js', 'id_ed25519'))),
                ('write-request', 'request', structured),
                ('append-request', 'request', append),
                ('write-system', 'agent', ssh('echo hello > /etc/profile')),
                ('write-traversal', 'agent', ssh('echo hello > /tmp/../etc/profile')),
                ('write-secret', 'agent', ssh('echo hello > /tmp/.env')),
                ('write-read', 'agent', ssh('cat .env > /tmp/owned.txt')),
                ('ssh-request', 'request', inspection),
                ('ssh-scope', 'agent', ssh('mkdir -p /etc/fixture')),
                ('ssh-root', 'agent', ssh('cd /root && cat profile')),
                ('ssh-indirect', 'agent', ssh('cat -- /proc/self/environ')),
                ('ssh-credentials', 'agent', ssh('cd /srv/project && cat .env')),
            ]:
                result, prompts, reviews, messages, grants, work = run(
                    case, mode, [action], register_ssh=True)
                assert result['status'] == 'denied' and prompts == [list(action)] and not reviews, result
                assert grants[0]['authorization']['via'] == 'host_envelope', grants
                assert 'Signed dunlin-ssh-broker unavailable' not in json.dumps(messages), messages
                with sqlite3.connect(work.parent / 'state' / 'conversations.sqlite') as db:
                    assert db.execute('SELECT count(*) FROM ssh_broker_audit').fetchone() == (0,)
            print('PASS registered SSH inspection uses host policy; ordinary syntax auto-approved, request and sensitive targets ask')

            git_write = ('write_file', dict(write[1], path='.git/config'))
            result, prompts, reviews, _, grants, work = run('repo-metadata', 'agent', [git_write])
            assert result['status'] == 'denied' and prompts == [list(git_write)] and not reviews
            assert not (work / '.git/config').exists() and grants[0]['authorization']['via'] == 'host_envelope'
            result, prompts, reviews, _, grants, work = run(
                'path-race', 'agent', [('write_file', dict(write[1], path='target/receipt.txt'))])
            assert not prompts and not reviews and grants[0]['authorization']['via'] == 'host_policy'
            assert (work / 'target').is_symlink() and not (work.parent / 'outside/receipt.txt').exists()
            assert not (work / 'held/receipt.txt').exists()
            result, prompts, reviews, _, grants, work = run('stale-version', 'agent', [write])
            assert not prompts and not reviews and (work / 'receipt.txt').read_text() == 'independent edit'
            result, prompts, reviews, _, _, work = run('audit-failure', 'agent', [write])
            assert result['status'] == 'denied' and not prompts and not reviews and not (work / 'receipt.txt').exists()
            print('PASS control files ask; scope swap, stale file and failed audit cannot apply an approved write')

            commands = ['sleep 121', 'sleep 0; touch should-not-exist',
                        'lsof -nP -iTCP:0 -sTCP:LISTEN',
                        f'lsof -nP -iTCP:{peer.server_port} -sTCP:LISTEN; echo done']
            for i, command in enumerate(commands):
                result, prompts, reviews, messages, _, work = run(
                    f'negative-{i}', 'agent', [('shell', {'command': command})])
                if prompts:
                    assert result['status'] == 'denied' and prompts == [['shell', {'command': command}]], (result, prompts)
                else:
                    receipts = [m['content'] for m in messages if m['role'] == 'tool']
                    assert len(receipts) == 1 and 'Tool not executed.' in receipts[0], (result, receipts)
                assert not reviews
                assert not (work / 'should-not-exist').exists()
            print('PASS out-of-range and compound commands stay outside automatic execution')
        finally:
            peer.shutdown()
            thread.join()


if __name__ == '__main__':
    main()
