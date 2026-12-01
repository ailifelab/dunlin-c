"""Private forwarding settings and the existing provider pipeline."""
from contextlib import contextmanager
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import threading

from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p
MODELS = {'owned-chat','owned-second'}
ANSWER = 'Owned upstream gateway reply'


def fixture_key():
    return 'ofm-'+secrets.token_urlsafe(24)


def write_settings(path, value):
    fd = os.open(str(path), os.O_WRONLY|os.O_CREAT|os.O_TRUNC, 0o600)
    with os.fdopen(fd,'wb') as stream:
        stream.write(wire(value) if isinstance(value,dict) else value)


class Proxy(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass
    def do_GET(self):
        self.server.calls += 1
        self.send_error(502)
    do_POST = do_GET


class Gateway(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass
    def reply(self, value, status=200):
        data = wire(value)
        self.send_response(status)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def authorize(self):
        if self.headers.get('Authorization')=='Bearer '+self.server.key:
            return True
        self.reply(dict(error=dict(message='invalid credential')),401)
        return False
    def do_GET(self):
        assert self.path=='/v1/models',self.path
        if self.authorize():
            self.reply(dict(object='list',data=[dict(id=model,object='model') for model in sorted(MODELS)]))
    def do_POST(self):
        assert self.path=='/v1/chat/completions',self.path
        if self.authorize():
            call = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert call['model'] in MODELS and call['messages'][-1]==dict(role='user',content='Owned fixture text'),call
            assert 'ofm-' not in json.dumps(call)
            self.server.completions += 1
            self.reply(dict(choices=[dict(index=0,finish_reason='stop',message=dict(role='assistant',content=ANSWER))]))


@contextmanager
def server(handler):
    with http.server.HTTPServer(('127.0.0.1',0),handler) as peer:
        thread = threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        try:
            yield peer
        finally:
            peer.shutdown()
            thread.join()


@contextmanager
def proxy_environment(peer):
    current = {name:os.environ.get(name) for name in ('http_proxy','HTTP_PROXY','no_proxy','NO_PROXY')}
    os.environ.update(http_proxy='http://127.0.0.1:{}'.format(peer.server_port),
                      HTTP_PROXY='http://127.0.0.1:{}'.format(peer.server_port),no_proxy='',NO_PROXY='')
    try:
        yield
    finally:
        for name,value in current.items():
            if value is None:
                os.environ.pop(name,None)
            else:
                os.environ[name]=value


@contextmanager
def endpoint_fixture(root, upstream, dsh_ipv6=False):
    settings = root/'settings.json'
    if upstream:
        command = ['node',str(Path(__file__).with_name('our_free_model_upstream.mjs')),str(upstream),str(root)]
        if dsh_ipv6:
            command.append('--dsh-ipv6')
        child = subprocess.Popen(command,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                                 universal_newlines=True)
        try:
            assert child.stdout.readline().strip()=='ready'
            def rotate():
                child.stdin.write('rotate\n');child.stdin.flush()
                assert child.stdout.readline().strip()=='rotated'
            yield settings,rotate
            child.stdin.write('stop\n');child.stdin.close()
            assert child.wait(timeout=12)==0,child.stderr.read()
        finally:
            if child.poll() is None:
                child.terminate();child.wait(timeout=12)
    else:
        with server(Gateway) as peer:
            peer.completions = 0
            def rotate():
                peer.key = fixture_key()
                write_settings(settings,dict(standalonePort=peer.server_port,forwardKey=peer.key,
                                              managementKey=fixture_key(),standaloneLanKey=fixture_key()))
            rotate()
            yield settings,rotate
            assert peer.completions==2


def wire_sdk(sdk):
    for name,args,result in (
        ('dc_ofm_read_settings',[S,S,C.POINTER(P),C.POINTER(P)],C.c_int),
        ('dc_ofm_free_key',[P],None),('dc_list_models',[S,S,P],P),
        ('dc_run_with_secret',[P,S,S,S,P,S],P),
    ):
        fn=getattr(sdk.lib,name)
        fn.argtypes,fn.restype=args,result


def read(sdk, path, override=None):
    endpoint, key = P(),P()
    code = sdk.lib.dc_ofm_read_settings(os.fsencode(path),override,C.byref(endpoint),C.byref(key))
    try:
        return code,C.string_at(endpoint) if endpoint else None,C.string_at(key) if key else None
    finally:
        sdk.lib.dc_free(endpoint)
        sdk.lib.dc_ofm_free_key(key)


def negative_files(sdk,root):
    settings = root/'settings.json'
    key = fixture_key()
    value = dict(forwardKey=key,standalonePort=34567)
    write_settings(settings,value)
    link = root/'link'
    link.symlink_to(settings)
    assert read(sdk,link)==(1,None,None)
    hard = root/'hard'
    os.link(str(settings),str(hard))
    assert read(sdk,settings)==(1,None,None)
    hard.unlink()
    settings.chmod(0o644)
    assert read(sdk,settings)==(1,None,None)
    settings.chmod(0o600)
    for content,expected in (
        (dict(standalonePort=34567,managementKey=key,standaloneLanKey=key),3),
        (dict(value,forwardKey='ofm-short'),3),
        (dict(value,enabled=False),4),
        (dict(value,standalonePort=65536),2),
        (dict(value,standalonePort=True),2),
        (dict(value,standalonePort=0),5),
        (dict(forwardKey=key,forward=dict(enabled=True,host='0.0.0.0',port=12)),6),
        (dict(forwardKey=key,forward=dict(enabled=False,host='127.0.0.1',port=12)),4),
        (b'{"forwardKey": "duplicate", "forwardKey": "second"}',2),
        (b'[]',2),
    ):
        write_settings(settings,content)
        assert read(sdk,settings)==(expected,None,None),expected
    write_settings(settings,dict(forwardKey=key,forward=dict(enabled=True,host='::1',port=18900)))
    assert read(sdk,settings)==(0,b'http://[::1]:18900/v1',key.encode())
    write_settings(settings,dict(forwardKey=key,forward=dict(enabled=True,host='localhost',port=18900)))
    assert read(sdk,settings)==(5,None,None), 'localhost binding needs the actual numeric address'
    for address in (b'http://127.0.0.1:18900/v1', b'http://[::1]:18900/v1'):
        assert read(sdk,settings,address)==(0,address,key.encode())
    write_settings(settings,dict(forwardKey=key,forward=dict(enabled=True,host='127.0.0.1',port=0)))
    assert read(sdk,settings)==(5,None,None)
    actual=b'http://127.0.0.1:34568/v1'
    assert read(sdk,settings,actual)==(0,actual,key.encode())
    for address in (b'https://other.example/v1',b'http://127.0.0.1.example:1/v1',
                    b'http://localhost:1/v1',b'http://127.0.0.1:1/v1?redirect=1',
                    b'http://127.0.0.1:1/v1/other',b'http://127.0.0.1:0/v1',
                    b'http://127.0.0.1:1@outside.example/v1'):
        assert read(sdk,settings,address)==(6,None,None)


def verify(sdk,settings,rotate,root,proxy):
    status, address, secret = read(sdk,settings)
    assert status == 0 and address and secret, 'Gateway settings import status {}'.format(status)
    configuration = dict(base_url=address.decode(),protocol='chat',desktop_auth='bearer')
    def inventory(key, settings=configuration):
        return sdk.take(sdk.lib.dc_list_models(wire(settings),key,None))
    state, work = root/'state',root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    def run(turn,model,key,endpoint=configuration):
        assert sdk.lib.dc_add_chat(db,turn.encode(),turn.encode(),os.fsencode(work))
        config=wire(dict(endpoint,model=model,stream=False,desktop_tools='noTools'))
        return sdk.take(sdk.lib.dc_run_with_secret(db,turn.encode(),config,b'Owned fixture text',None,key))
    try:
        listed = inventory(secret)
        assert listed['ok'] and {row['id'] for row in listed['models']}==MODELS,listed
        for endpoint in ('http://127.0.0.1.external.test:80/v1','https://example.invalid/v1'):
            blocked = dict(configuration,base_url=endpoint)
            assert not inventory(secret,blocked)['ok']
            assert run('blocked-'+str(len(endpoint)),'owned-chat',secret,blocked)['status']=='failed'
        assert run('first','owned-chat',secret)['text']==ANSWER
        rotate()
        assert inventory(secret)['httpStatus']==401
        _, updated, fresh = read(sdk,settings)
        assert updated==address and secret!=fresh
        assert inventory(fresh)['ok']
        assert run('second','owned-second',fresh)['text']==ANSWER
        assert not proxy.calls
        database = (state/'conversations.sqlite').read_bytes()
        assert secret not in database and fresh not in database
    finally:
        sdk.lib.dc_close(db)


def verify_explicit_selection(sdk_path):
    from desktop_our_free_model_live import KILO_MODELS, PROMPT

    selected = KILO_MODELS[:3]
    probe = Path(__file__).with_name('desktop_our_free_model_live.py')

    class SelectionGateway(Gateway):
        def do_GET(self):
            assert self.path == '/v1/models'
            if self.authorize():
                self.reply(dict(object='list', data=[dict(id=model, object='model')
                                                    for model in self.server.offered]))

        def do_POST(self):
            assert self.path == '/v1/chat/completions'
            if self.authorize():
                call = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                model = call['model']
                assert model in self.server.offered
                assert call['messages'][-1] == dict(role='user', content=PROMPT)
                self.server.dispatched.append(model)
                content = 'unexpected answer' if model == self.server.mismatch else 'OFM_OK'
                self.reply(dict(choices=[dict(index=0, finish_reason='stop',
                                             message=dict(role='assistant', content=content))]))

    for offered, mismatch, expected in ((selected, None, 0),
                                         (selected, selected[-1], 1),
                                         (selected[:-1], None, 1)):
        with tempfile.TemporaryDirectory(prefix='owned-ofm-selection-') as folder, server(SelectionGateway) as peer:
            scratch = Path(folder)
            settings = scratch / 'settings.json'
            peer.key, peer.offered, peer.mismatch = fixture_key(), offered, mismatch
            peer.dispatched = []
            write_settings(settings, dict(forwardKey=peer.key, standalonePort=peer.server_port))
            command = [sys.executable, '-B', str(probe), sdk_path, str(settings), folder]
            for model in selected:
                command.extend(('--model', model))
            result = subprocess.run(command, capture_output=True, text=True, timeout=65)
            assert peer.key not in result.stdout and peer.key not in result.stderr
            assert peer.dispatched == list(offered), peer.dispatched
            assert result.returncode == expected, (result.returncode, result.stdout, result.stderr)
            completions = {row['model']: row for row in map(json.loads, result.stdout.splitlines())
                           if row['check'] == 'completion'}
            assert tuple(completions) == selected
            final = completions[selected[-1]]
            assert final['matched'] == (expected == 0), final
            if len(offered) < len(selected):
                assert not final['completed'] and final['reason'] == 'not_in_catalog', final
    print('PASS selected models all ran or reported catalog absence; a failed third inference fails the probe')


def main():
    if '--live-model-selection' in sys.argv:
        verify_explicit_selection(sys.argv[1])
        return
    sdk=SDK(sys.argv[1]);wire_sdk(sdk)
    upstream=Path(sys.argv[2]).resolve() if len(sys.argv)>2 else None
    dsh_ipv6 = '--dsh-ipv6' in sys.argv[3:]
    with tempfile.TemporaryDirectory(prefix='dunlin-ofm-') as tmp:
        root=Path(tmp)
        negative_files(sdk,root)
        with server(Proxy) as proxy:
            proxy.calls=0
            with proxy_environment(proxy), endpoint_fixture(root,upstream,dsh_ipv6) as (settings,rotate):
                if dsh_ipv6:
                    status, address, _ = read(sdk,settings)
                    assert status == 0, 'Bracketed IPv6 gateway settings import status {}'.format(status)
                    assert address.startswith(b'http://[::1]:')
                native = os.environ.get('DUNLIN_TEST_OFM_NATIVE')
                if native:
                    result = subprocess.run([native,str(settings)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                                            universal_newlines=True,timeout=18)
                    assert result.returncode==0,result.stderr
                    assert 'PASS native Swift import' in result.stdout and not proxy.calls
                    print(result.stdout.strip())
                verify(sdk,settings,rotate,root,proxy)
    print('PASS private local gateway settings, two model routes, rotation and refusal before remote or proxy transport')
    print('Peer: '+('actual pinned upstream forward listener and owned completion lane' if upstream else 'owned compatible HTTP fixture'))


if __name__=='__main__':
    main()
