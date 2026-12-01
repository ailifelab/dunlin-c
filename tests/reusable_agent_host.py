"""Run a standalone Compact host against an owned HTTP model and private effects."""
import http.server
import json
import os
from pathlib import Path
import signal
import socketserver
import subprocess
import sys
import tempfile
import threading

KEY = 'fixture-only-transport-secret'
RECORD_LINE = 'owned observation\n'
FINAL = 'The observed result was recorded once.'
AH_DONE, AH_CANCELLED, AH_DENIED, AH_UNKNOWN, AH_BUSY, AH_ROUND_PAUSED = 0, 2, 3, 5, 6, 11


class Model(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        server = self.server
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert self.path == '/v1/chat/completions', self.path
            assert self.headers.get('Authorization') == 'Bearer '+KEY
            assert request['model'] == 'owned-model' and KEY not in json.dumps(request), request
            schema, = request['tools']
            assert schema['function']['name']=='record', schema
            messages = request['messages']
            origin, = [message['content'] for message in messages if message['role']=='user']
            outputs = [message for message in messages if message['role']=='tool']
            with server.access:
                server.seen.append((origin, request))
            if origin in server.releases and not outputs:
                server.arrivals[origin].set()
                assert server.releases[origin].wait(15), origin
            if outputs:
                output, = outputs
                assert output['tool_call_id']=='fixture-effect-'+origin, output
                assert output['content']=='owned effect committed',output
                message = dict(role='assistant', content=FINAL)
                reason = 'stop'
            else:
                message = dict(role='assistant', content=None,tool_calls=[
                    dict(id='fixture-effect-'+origin,type='function',
                         function=dict(name='record',arguments='{"value":"owned observation"}'))])
                reason = 'tool_calls'
            envelope = dict(choices=[dict(index=0,finish_reason=reason,message=message)])
            raw = json.dumps(envelope).encode()
            self.send_response(200)
            self.send_header('Content-Type','application/json')
            self.send_header('Content-Length',str(len(raw)))
            self.end_headers()
            try:
                self.wfile.write(raw)
            except (BrokenPipeError,ConnectionResetError):
                pass
        except Exception as error:
            server.errors.append(repr(error))
            self.close_connection = True


class Fixture:
    def __init__(self, binary, root, server):
        self.binary, self.root, self.server = str(binary), root, server
        self.endpoint = 'http://127.0.0.1:{}/v1'.format(server.server_port)
        self.data, self.effects = root/'private', root/'effects'
        self.data.mkdir(mode=0o700)
        self.effects.mkdir(mode=0o700)

    def command(self, session, mode, owner):
        return [self.binary,str(self.data),owner,session,mode,
                self.endpoint,str(self.effects/(owner+'-'+session)),KEY]

    def run(self, session, mode, owner='host-x', exit_code=0):
        process = subprocess.run(self.command(session,mode,owner),stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                                 universal_newlines=True,timeout=20)
        assert process.returncode==exit_code,(process.returncode,process.stderr,process.stdout)
        if exit_code==0:
            data = json.loads(process.stdout)
            if mode!='inspect':
                assert data['vaultReads']==1 and KEY not in process.stdout, data
            return data

    def asynchronous(self, session, mode):
        return subprocess.Popen(self.command(session,mode,'host-x'),stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                                universal_newlines=True)

    def count(self, mode):
        with self.server.access:
            return sum(origin==mode for origin,_ in self.server.seen)

    def effect(self, session, owner='host-x'):
        path = self.effects/(owner+'-'+session)
        return path.read_text() if path.is_file() else ''

    def state(self, session, owner='host-x'):
        state = self.run(session,'inspect',owner)
        assert KEY not in json.dumps(state)
        return state


def verify(f):
    result = f.run('normal','slice')
    assert result['status']==AH_ROUND_PAUSED and result['approvals']==1 and result['posts']==1,result
    assert result['clockReads']>0 and f.effect('normal')==RECORD_LINE
    checkpoint = f.state('normal')
    assert checkpoint['active'] and not checkpoint.get('pending'),checkpoint
    assert [row['role'] for row in checkpoint['messages']][-3:]==['user','assistant','tool'],checkpoint
    restarted = f.run('normal','continue')
    assert restarted['status']==AH_DONE and restarted['text']==FINAL,restarted
    assert restarted['posts']==1 and restarted['approvals']==0 and f.effect('normal')==RECORD_LINE
    assert not f.state('normal')['active'] and f.count('slice')==2

    denied = f.run('denied','deny')
    assert denied['status']==AH_DENIED and denied['approvals']==1 and denied['posts']==1,denied
    assert not f.effect('denied') and f.count('deny')==1

    f.run('crashed','crash',exit_code=73)
    assert f.effect('crashed')==RECORD_LINE and f.count('crash')==1
    uncertain = f.state('crashed')
    assert uncertain.get('pending') and uncertain['active'],uncertain
    for operation in ('continue','new input after unknown'):
        resumed = f.run('crashed',operation)
        assert resumed['status']==AH_UNKNOWN and resumed['approvals']==0 and resumed['posts']==0,resumed
        assert f.effect('crashed')==RECORD_LINE and f.state('crashed')==uncertain
    assert f.count('crash')==1

    occupied = f.asynchronous('held','busy')
    try:
        assert f.server.arrivals['busy'].wait(12)
        competing = f.run('held','continue')
        assert competing['status']==AH_BUSY and competing['posts']==0 and competing['approvals']==0,competing
        assert not f.effect('held')
    finally:
        f.server.releases['busy'].set()
        stdout, stderr = occupied.communicate(timeout=18)
    assert occupied.returncode==0,stderr
    finished = json.loads(stdout)
    assert finished['status']==AH_DONE and finished['text']==FINAL and f.effect('held')==RECORD_LINE,finished
    assert f.count('busy')==2

    cancelling = f.asynchronous('cancelled','cancel')
    try:
        assert f.server.arrivals['cancel'].wait(12)
        cancelling.send_signal(signal.SIGUSR1)
        stdout, stderr = cancelling.communicate(timeout=14)
    finally:
        f.server.releases['cancel'].set()
        if cancelling.poll() is None:
            cancelling.kill()
            cancelling.wait(timeout=5)
    assert cancelling.returncode==0,stderr
    cancelled = json.loads(stdout)
    assert cancelled['status']==AH_CANCELLED and cancelled['posts']==1 and cancelled['approvals']==0,cancelled
    snapshot = f.state('cancelled')
    assert not snapshot.get('pending') and not f.effect('cancelled') and f.count('cancel')==1,snapshot

    independent = f.run('normal','fresh',owner='host-y')
    assert independent['status']==AH_DONE and independent['text']==FINAL,independent
    assert f.effect('normal','host-y')==f.effect('normal')==RECORD_LINE
    assert f.count('fresh')==2 and len(f.server.seen)==9
    assert not f.server.errors,f.server.errors
    print('PASS selected model, injected vault/transport and clock, per-effect approval and observed write')
    print('PASS durable paused turn resumes once after process exit, single writer, isolated namespace and cancellation')
    print('PASS forced exit after real effect leaves pending audit and refuses restart replay')


def main():
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix='dunlin-independent-agent-') as tmp, Model(('127.0.0.1',0),Handler) as server:
        gates = ('busy','cancel')
        server.arrivals = {name:threading.Event() for name in gates}
        server.releases = {name:threading.Event() for name in gates}
        server.access = threading.Lock()
        server.seen,server.errors = [],[]
        worker = threading.Thread(target=server.serve_forever,daemon=True)
        worker.start()
        try:
            verify(Fixture(binary,Path(tmp),server))
        finally:
            for event in server.releases.values():
                event.set()
            server.shutdown()
            worker.join()


if __name__=='__main__':
    main()
