#!/usr/bin/env python3
"""Drive the opt-in Desktop persistent shell through ordinary model turns."""
import ctypes as C
import fcntl
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_open_agent_worker', [P], P),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_delete_chat', [P, S], C.c_int),
    ('dc_run', [P, S, S, S, P], P), ('dc_workspace_request', [P, S], P),
]:
    f = getattr(lib, name)
    f.argtypes, f.restype = args, result
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancelled', Cancel)]


approvals = []
observed = {}
schemas = {}
calls = {}
allow = True
stop_marker = None


@Event
def event(*_):
    pass


@Approve
def approve(user, name, args):
    approvals.append((name.decode(), json.loads(args)))
    return int(allow)


@Cancel
def cancelled(_):
    return int(stop_marker is not None and stop_marker.exists())


hooks = Hooks(None, event, approve, cancelled)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = body['messages']
        index = max(i for i, msg in enumerate(messages) if msg['role']=='user')
        prompt = messages[index]['content']
        if index+1==len(messages):
            schemas[prompt] = {t['function']['name'] for t in body.get('tools', [])}
            proposal = calls[prompt]
            if proposal:
                name, args = proposal
                call = dict(id='fixture-call',type='function',
                            function=dict(name=name,arguments=' '+json.dumps(args)+'\n'))
                message = dict(role='assistant',content=None,tool_calls=[call])
            else:
                message = dict(role='assistant',content='No fixture tool needed.')
        else:
            observed[prompt] = json.loads(messages[-1]['content'])
            message = dict(role='assistant',content='Observed fixture tool result.')
        data = json.dumps(dict(choices=[dict(message=message,
            finish_reason='tool_calls' if message.get('tool_calls') else 'stop')])).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def take(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


server = http.server.HTTPServer(('127.0.0.1', 0), Model)
threading.Thread(target=server.serve_forever,daemon=True).start()
RUN, CLOSE, STATUS = 'shell_session_run', 'shell_session_close', 'shell_session_status'
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-persistent-desktop-') as temp:
        root = Path(temp)
        work = root/'work'
        work.mkdir()
        (work/'nested').mkdir()
        domains = [root/name for name in ('first-identity','other-identity')]
        for path in domains:
            path.mkdir(mode=0o700)
        store = lib.dc_open(os.fsencode(domains[0]))
        assert store
        other = lib.dc_open(os.fsencode(domains[1]))
        assert other
        for connection, names in ((store,['main','other-chat']), (other,['main'])):
            for name in names:
                assert lib.dc_add_chat(connection,name.encode(),name.encode(),os.fsencode(work))
                reply = take(lib.dc_workspace_request(connection,json.dumps(
                    dict(op='permissions.set',chat=name,mode='full-access')).encode()))
                assert reply['ok'], reply

        config = dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port),
            model='fixture',protocol='chat',stream=False,desktop_tools='ask',desktop_persistent_shell=True)

        def run(prompt,name=None,args=None,chat='main',connection=None,**settings):
            calls[prompt] = (name,args or {}) if name else None
            cfg = dict(config,**settings)
            return take(lib.dc_run(connection or store,chat.encode(),json.dumps(cfg).encode(),
                                   prompt.encode(),C.byref(hooks)))

        def tool(prompt,name,args=None,**settings):
            value = run(prompt,name,args,**settings)
            assert value['status']=='completed', value
            return observed[prompt]

        def lease_timeout(prompt, args, effect):
            lease = os.open(str(work),os.O_RDONLY | os.O_DIRECTORY)
            try:
                fcntl.flock(lease,fcntl.LOCK_EX | fcntl.LOCK_NB)
                limited = run(prompt,RUN,args,tool_timeout_ms=140)
                assert limited['status']=='timeout', limited
                receipt = json.loads(limited['text'])
                assert receipt['state']=='timeout_before_dispatch' and not receipt['reset'], receipt
                assert receipt.get('session_id')==args.get('session_id'), receipt
            finally:
                os.close(lease)
            assert approvals[-1]==(RUN,args) and not effect.exists()

        try:
            for i,settings in enumerate([dict(desktop_persistent_shell=False),
                dict(desktop_tools='readOnly'),dict(desktop_tools='noTools')]):
                prompt = 'hidden {}'.format(i)
                run(prompt,**settings)
                assert not schemas[prompt] & {RUN,CLOSE,STATUS}
            assert tool('initial shell status',STATUS)=={'state':'absent'}
            assert {RUN,CLOSE,STATUS} <= schemas['initial shell status']
            allow = False
            denied = dict(command='printf denied > denied.txt')
            if sys.argv[2:] == ['--policy-only']:
                for i, settings in enumerate([dict(desktop_persistent_shell=False),
                        dict(desktop_tools='readOnly'),dict(desktop_tools='noTools')]):
                    forged = run(f'forged {i}',RUN,denied,**settings)
                    assert forged['status']=='failed' and forged['text'] in ('unknown or disabled tool','tool disabled by project policy'), (i,forged)
                    assert not approvals and not (work/'denied.txt').exists()
                print('PASS hidden sessions reject forged calls and writable sessions expose status')
                sys.exit(0)
            decision = run('deny launch',RUN,denied)
            assert decision['status']=='denied',(decision,approvals)
            assert approvals==[(RUN,denied)] and not (work/'denied.txt').exists()
            allow = True
            lease_timeout('new shell expires before dispatch',
                          dict(command='printf forbidden > lock-timeout.txt'),work/'lock-timeout.txt')
            assert tool('expired launch leaves no session',STATUS)=={'state':'absent'}
            initial = dict(command="cd nested; export OWNED_STATE='same shell'; printf launched")
            start = tool('start shell',RUN,initial)
            sid = start['session_id']
            assert len(sid)==64 and start['state']=='completed' and start['output']=='launched'
            assert approvals[-1]==(RUN,initial)
            assert tool('status after start',STATUS)==dict(state='ready',session_id=sid)
            lease_timeout('lease wait expires before dispatch',
                          dict(session_id=sid,command='printf forbidden > lock-timeout.txt'),
                          work/'nested'/'lock-timeout.txt')
            next_command = dict(session_id=sid,command='printf "%s:%s" "${PWD##*/}" "$OWNED_STATE"; (exit 9)')
            worker = lib.dc_open_agent_worker(store)
            assert worker
            try:
                value = tool('use same session from worker',RUN,next_command,connection=worker)
            finally:
                lib.dc_close(worker)
            assert value['session_id']==sid and value['exit_code']==9 and value['output']=='nested:same shell'
            assert approvals[-1]==(RUN,next_command)
            for kind,kwargs in [('chat',dict(chat='other-chat')),('identity',dict(connection=other))]:
                assert tool(kind+' has no session',STATUS,**kwargs)=={'state':'absent'}
                rejected = run(kind+' cannot reuse',RUN,dict(session_id=sid,command='printf no > elsewhere'),**kwargs)
                assert rejected['status']=='failed' and 'unavailable in this conversation' in rejected['text']
            assert not (work/'nested'/'elsewhere').exists()
            allow = False
            assert run('deny close',CLOSE,dict(session_id=sid))['status']=='denied'
            assert tool('denied close leaves state',STATUS)['session_id']==sid
            allow = True
            assert tool('close approved',CLOSE,dict(session_id=sid))==dict(state='closed',session_id=sid)
            assert approvals[-1]==(CLOSE,dict(session_id=sid))
            assert tool('closed status',STATUS)=={'state':'absent'}
            assert run('closed ID cannot restart',RUN,dict(session_id=sid,command=':'))['status']=='failed'
            fresh = tool('fresh after close',RUN,dict(command='printf %s "${OWNED_STATE-new}"'))
            assert fresh['session_id']!=sid and fresh['output']=='new'
            stopped = tool('exit resets shell',RUN,dict(session_id=fresh['session_id'],command='printf end; exit 12'))
            assert stopped['reset'] and stopped['state']=='exited' and stopped['exit_code']==12
            assert tool('exited status',STATUS)=={'state':'absent'}
            again = tool('new before owner restart',RUN,dict(command='export OWNED_STATE=old'))
            lib.dc_close(store)
            store = lib.dc_open(os.fsencode(domains[0]))
            assert store
            assert tool('owner restart has no process',STATUS)=={'state':'absent'}
            assert run('owner restart rejects old ID',RUN,dict(session_id=again['session_id'],command=':'))['status']=='failed'
            active = tool('fresh before deletion',RUN,dict(command='export OWNED_STATE=delete'))
            assert active['session_id']!=again['session_id']
            assert lib.dc_delete_chat(store,b'main')
            assert lib.dc_add_chat(store,b'main',b'Recreated',os.fsencode(work))
            assert tool('recreated chat has no session',STATUS)=={'state':'absent'}

            stop_marker = work/'pending.txt'
            try:
                uncertain = run('cancel after real shell effect',RUN,dict(
                    command='printf once >> pending.txt; sleep 2; printf late > late.txt'))
            finally:
                stop_marker = None
            assert uncertain['status']=='unknown', uncertain
            def recovery(op, **kwargs):
                return take(lib.dc_workspace_request(store,json.dumps(dict(op=op,chat='main',**kwargs)).encode()))
            frozen = recovery('permissions.shell.set',enabled=True)
            assert not frozen['ok'] and frozen['error']=='active_turn', frozen
            inspected = recovery('recovery.inspect')
            assert inspected['ok'], inspected
            abandoned = recovery('recovery.abandon',stateHash=inspected['data']['stateHash'],acknowledgeUnknown=True)
            assert abandoned['ok'], abandoned
            assert tool('cancelled session reset',STATUS)=={'state':'absent'}
            checked = tool('actual result after cancellation',RUN,dict(command='cat pending.txt; test ! -e late.txt'))
            assert checked['output']=='once' and checked['exit_code']==0
            assert recovery('permissions.shell.set',enabled=True)['data']['enabled']
            config.pop('desktop_persistent_shell')
            assert tool('stored opt-in sees existing session',STATUS)['session_id']==checked['session_id']
            assert not recovery('permissions.shell.set',enabled=False)['data']['enabled']
            assert tool('revocation closed old process',STATUS,desktop_persistent_shell=True)=={'state':'absent'}
            assert run('revoked shell excluded')['status']=='completed'
            assert not schemas['revoked shell excluded'] & {RUN,CLOSE,STATUS}
            print('PASS Linux normal model entry: opt-in and policies, exact approvals, shared worker state, chat and identity isolation, close/exit/restart/deletion, actual cancelled effect without replay')
            print('PASS active checkpoint prevents preference mutation; revocation closes the idle interpreter and hides the tools')
        finally:
            lib.dc_close(store)
            lib.dc_close(other)
finally:
    server.shutdown()
    server.server_close()
