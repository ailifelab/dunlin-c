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
            def run(case, mode, actions, manual=False):
                work = root / case / 'work'
                work.mkdir(parents=True)
                data = root / case / 'state'
                data.mkdir(mode=0o700)
                store = sdk.lib.dc_open(os.fsencode(data))
                assert store
                try:
                    assert sdk.lib.dc_add_chat(store, b'owned', b'Approval regression', os.fsencode(work))
                    sdk.get(store, 'permissions.set', chat='owned', mode=mode)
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
