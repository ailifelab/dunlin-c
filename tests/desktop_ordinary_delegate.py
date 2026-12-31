"""Diagnose ordinary model-driven delegation through one desktop store."""
import ctypes as C
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import sys
import tempfile
import threading


def wire(value):
    return json.dumps(value).encode()


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
snapshots = []
event_fn = C.CFUNCTYPE(None, P, S, S)


@event_fn
def observe(_, name, data):
    if name == b'agent.children':
        snapshots.append(json.loads(data))


approve_fn = C.CFUNCTYPE(C.c_int, P, S, S)
load_fn = C.CFUNCTYPE(C.c_int, P, S, C.POINTER(P))


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', event_fn), ('approve', approve_fn), ('cancelled', P)]


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', load_fn), ('save', P)]


def bind(name, args, result):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result
    return fn


open_store = bind('dc_open', [S], P)
close_store = bind('dc_close', [P], None)
free = bind('dc_free', [P], None)
add_chat = bind('dc_add_chat', [P, S, S, S], C.c_int)
request = bind('dc_workspace_request', [P, S], P)
messages = bind('dc_messages', [P, S], P)
execute = bind('dc_agent_execute', [P, S, S, S, C.POINTER(Hooks)], P)
run_args = [P, S, S, S, C.POINTER(Hooks), S, S, C.POINTER(C.c_int)]
legacy_run = bind('dc_run_message_with_secret', run_args, P)
native_run = bind('dc_run_message_with_vault', run_args+[C.POINTER(Vault)], P) if hasattr(
    sdk, 'dc_run_message_with_vault') else None


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        free(raw)


def call(name, args, id):
    return dict(role='assistant', content=None, tool_calls=[dict(id=id, type='function',
        function=dict(name=name,arguments=json.dumps(args)))])


observed, decisions, lookups = [], [], []
held, release = threading.Event(), threading.Event()
libc = C.CDLL(None)
libc.strdup.argtypes, libc.strdup.restype = [S], P


@load_fn
def load(_, reference, answer):
    lookups.append(reference.decode())
    answer[0] = libc.strdup(b'loopback-child-key')
    return int(bool(answer[0]))


@approve_fn
def approve(_, name, args):
    fields = json.loads(args)
    decisions.append((name.decode(),fields.get('task')))
    return int(name == b'delegate_agent' and fields.get('task') in {
        'held child','fresh child','stale child','second child','pair left','pair right'})


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        value = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        msgs = value['messages']
        user = next(item['content'] for item in reversed(msgs) if item['role']=='user')
        last = msgs[-1]
        tools = {t['function']['name'] for t in value.get('tools', [])}
        route = value['model']
        bearer_ok = self.headers.get('Authorization') == 'Bearer loopback-child-key'
        observed.append((route,user,tools,msgs,bearer_ok))
        text = 'parent replied'
        if user=='parallel cancel' and last['role']=='user':
            answer = call('delegate_parallel',dict(tasks=['pair left','pair right']),'cancel')
        elif user in ('parallel please','parallel deny') and last['role']=='user':
            assert 'delegate_parallel' in tools
            answer = call('delegate_parallel',dict(tasks=['pair left',
                'pair right' if user=='parallel please' else 'denied child']),'pair')
        elif user in ('pair left','pair right'):
            assert not tools,tools
            self.server.barrier.wait(timeout=5)
            if getattr(self.server,'fail_right',False) and user=='pair right':
                self.send_error(400)
                return
            if getattr(self.server,'hold_pair',False):
                self.server.arrived.set()
                assert self.server.release_pair.wait(8)
            text = user+' finished'
        elif last.get('tool_call_id')=='pair':
            self.server.receipt = last['content']
        elif route == 'fixture-b':
            if user == 'held child':
                held.set()
                if not release.wait(34):
                    self.send_error(503)
                    return
            text = 'Independent child answer'
        elif user == 'fork please' and last['role']=='user' and 'delegate_agent' in tools:
            answer = call('list_agent_models',{},'list')
        elif user == 'fork please' and last.get('tool_call_id')=='list':
            answer = call('delegate_agent',dict(task='held child',context='fork',profile='b',
                                               revision=self.server.revision),'fork')
        elif last['role']=='user' and user in ('fresh please','deny please','stale please'):
            task = dict(fresh='fresh child',deny='denied child',stale='stale child')[user.split()[0]]
            args = dict(task=task)
            if user == 'stale please':
                args.update(profile='b',revision=self.server.revision-1)
            answer = call('delegate_agent',args,user.split()[0])
        elif user == '请启用多 Agent 分工处理两项任务' and last.get('tool_call_id') != 'second':
            description = next(t['function']['description'] for t in value['tools'] if t['function']['name']=='delegate_agent')
            self.server.guidance = description
            answer = call('delegate_agent',dict(task='fresh child' if last['role']=='user' else 'second child'),
                          'first' if last['role']=='user' else 'second')
        elif user == 'fresh child':
            text = 'Fresh same-model child answer'
        elif last.get('tool_call_id')=='fork':
            text = 'Original parent received the child answer'
        if 'answer' not in locals():
            answer = dict(role='assistant',content=text)
        finish = 'tool_calls' if answer.get('tool_calls') else 'stop'
        body = wire(dict(choices=[dict(index=0,message=answer,finish_reason=finish)]))
        self.send_response(200)
        self.send_header('Content-Length',str(len(body)))
        self.end_headers()
        self.wfile.write(body)


with tempfile.TemporaryDirectory(prefix='dunlin-ordinary-delegate-') as temporary, \
        ThreadingHTTPServer(('127.0.0.1',0),Peer) as server:
    root = Path(temporary)
    store_path, workspace = root/'data',root/'files'
    for directory in (store_path,workspace):
        directory.mkdir(mode=0o700)
    private_file = workspace/'private.txt'
    private_file.write_text('PRIVATE_NOT_DELEGATED')
    owner = open_store(os.fsencode(store_path))
    assert owner
    http = threading.Thread(target=server.serve_forever,daemon=True)
    http.start()
    hooks = Hooks(None,observe,approve,None)
    vault = Vault(None,load,None)
    task = None

    def rpc(op, **fields):
        reply = take(request(owner,wire(dict(op=op,**fields))))
        assert reply['ok'],reply
        return reply.get('data')

    def profile(id,auth):
        return dict(id=id,name=id,model='fixture-'+id,protocolName='chat',authentication=auth,
                    endpoint=f'http://127.0.0.1:{server.server_port}/v1',maxOutput=256)

    def turn(prompt, cfg, enabled=True, chat=b'source'):
        args = (owner,chat,wire(cfg),prompt.encode(),C.byref(hooks),b'',None,None)
        return take(native_run(*args,C.byref(vault)) if enabled and native_run else legacy_run(*args))

    try:
        assert add_chat(owner,b'source',b'Ordinary source',os.fsencode(workspace))
        server.revision = rpc('config.save',revision=0,models=[profile('a','none'), profile('b','bearer')],
                              providers=[])['revision']
        parent = rpc('config.model',id='a',revision=server.revision)
        parent.update(stream=False,desktop_tools='ask')
        assert turn('Closed earlier history',parent)['status']=='completed'
        names = observed[-1][2]
        assert {'delegate_agent','list_agent_models'}<=names, 'ordinary owner lacks collaboration tools'
        assert not names & {'workflow','send_agent_message','interrupt_agent','send_parent_message','send_child_message'}
        outcomes = []
        task = threading.Thread(target=lambda:outcomes.append(turn('fork please',parent)))
        task.start()
        assert held.wait(14), 'child did not start'
        assert len(outcomes)==0 and observed[-1][0]=='fixture-b'
        assert decisions==[('delegate_agent','held child')] and lookups==['b']
        assert [x['running'] for x in snapshots]==[0,1],snapshots
        assert snapshots[0]['queued']==1
        branch = observed[-1]
        assert not branch[2] and branch[4]
        assert [m['content'] for m in branch[3] if m['role']=='user']==['Closed earlier history','held child']
        release.set()
        task.join(15)
        assert not task.is_alive()
        assert [x['text'] for x in outcomes]==['Original parent received the child answer']
        assert snapshots[-1]['succeeded']==1 and snapshots[-1]['running']==0
        parent_result = json.loads(observed[-1][3][-1]['content'])
        assert parent_result['status']=='completed' and parent_result['text']=='Independent child answer'
        children = rpc('agents.list')
        [child] = children
        assert child['id']==parent_result['child'] and child['forkSource']=='source'
        assert child['state']=='succeeded' and child['policy']=='noTools' and child['ordinary']
        assert private_file.read_text()=='PRIVATE_NOT_DELEGATED'
        for name, expected in (('fresh','completed'),('deny','denied'),('stale','failed')):
            chat = name.encode()
            assert add_chat(owner,chat,chat,os.fsencode(workspace))
            snapshots.clear()
            result = turn(name+' please',parent,chat=chat)
            assert result['status']==expected, (name,result)
            if name != 'fresh':
                assert not snapshots
        [fresh] = [x for x in observed if x[1]=='fresh child']
        assert [m['content'] for m in fresh[3] if m['role']=='user']==['fresh child'] and not fresh[2]
        assert len(rpc('agents.list'))==2
        assert not {x[1] for x in observed}&{'denied child','stale child'}
        assert lookups==['b']
        assert turn('no tools',dict(parent,desktop_tools='noTools'))['status']=='completed'
        assert not observed[-1][2]
        assert turn('legacy owner',parent,enabled=False)['status']=='completed'
        assert not observed[-1][2]&{'delegate_agent','list_agent_models'}
        assert not any('PRIVATE_NOT_DELEGATED' in json.dumps(x[3]) for x in observed)
        assert take(messages(owner,b'source'))[-1]['content']=='parent replied'
        assert add_chat(owner,b'multi',b'Multi',os.fsencode(workspace))
        snapshots.clear()
        assert turn('请启用多 Agent 分工处理两项任务',parent,chat=b'multi')['status']=='completed'
        assert '多 Agent' in server.guidance and 'sequentially' in server.guidance
        assert decisions[-2:]==[('delegate_agent','fresh child'),('delegate_agent','second child')]
        assert [(x['queued'],x['running'],x['succeeded']) for x in snapshots]==[
            (1,0,0),(0,1,0),(0,0,1),(1,0,1),(0,1,1),(0,0,2)],snapshots
        assert all(set(x)=={'running','waiting','queued','succeeded','failed','cancelled','interrupted','unknown'}
                   for x in snapshots)
        server.barrier = threading.Barrier(2)
        snapshots.clear()
        assert turn('parallel please',parent,chat=b'multi')['status']=='completed'
        assert decisions[-2:]==[('delegate_agent','pair left'),('delegate_agent','pair right')],decisions
        assert any(x['running']==2 for x in snapshots),snapshots
        assert snapshots[-1]['succeeded']==2,snapshots
        assert server.receipt.index('pair left finished') < server.receipt.index('pair right finished')
        assert turn('parallel deny',parent,chat=b'multi')['status']=='denied'
        assert sum(x[1]=='pair left' for x in observed)==1
        assert not any(x[1]=='denied child' for x in observed)
        print('parallel barrier=2 ordered=2 denied batch dispatched=0')
        assert add_chat(owner,b'partialpair',b'Partial pair',os.fsencode(workspace))
        server.fail_right=True
        snapshots.clear()
        assert turn('parallel please',parent,chat=b'partialpair')['status']=='completed'
        server.fail_right=False
        assert snapshots[-1]['failed']==1 and snapshots[-1]['succeeded']==1,snapshots
        entries=json.loads(server.receipt)
        assert entries[0]['text']=='pair left finished' and entries[1]['status']=='failed',entries
        assert sum(x[1]=='pair left' for x in observed)==2
        print('parallel partial failure=1 sibling completed=1 no replay')
        assert add_chat(owner,b'cancelpair',b'Cancel pair',os.fsencode(workspace))
        server.hold_pair=True
        server.arrived,server.release_pair=threading.Event(),threading.Event()
        cancel=threading.Event()
        is_cancelled=C.CFUNCTYPE(C.c_int,P)(lambda _:int(cancel.is_set()))
        hooks.cancelled=C.cast(is_cancelled,P)
        outcomes=[]
        snapshots.clear()
        task=threading.Thread(target=lambda:outcomes.append(turn('parallel cancel',parent,chat=b'cancelpair')))
        task.start()
        try:
            assert server.arrived.wait(7)
            cancel.set()
            task.join(5)
            assert not task.is_alive() and outcomes[0]['status']=='cancelled',outcomes
            assert snapshots[-1]['cancelled']==2,snapshots
        finally:
            server.release_pair.set()
            task.join(10)
            hooks.cancelled=None
        print('parallel active cancellation=2')
        count = len(observed)
        close_store(owner)
        owner = None
        with closing(sqlite3.connect(store_path/'conversations.sqlite')) as conn:
            with conn:
                # Fixture for loss of the issuing owner between admission and claim.
                conn.execute("UPDATE agent_jobs SET state='queued',generation=0 WHERE id=?",(child['id'],))
        owner = open_store(os.fsencode(store_path))
        assert owner
        assert next(j for j in rpc('agents.list') if j['id']==child['id'])['state']=='cancelled'
        other = rpc('config.model',id='b',revision=server.revision)
        assert take(execute(owner,child['id'].encode(),wire(other),b'loopback-child-key',C.byref(hooks)))['status']=='failed'
        assert len(observed)==count
    finally:
        release.set()
        if task is not None:
            task.join()
        if owner:
            close_store(owner)
        server.shutdown()
        http.join()
print('PASS approved ordinary delegation waits, isolates current context and credentials, and refuses cold replay')
