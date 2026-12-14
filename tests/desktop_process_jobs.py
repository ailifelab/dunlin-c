#!/usr/bin/env python3
"""Ordinary Desktop Agent model turns, exact approvals and owned process effects."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite

library = Path(sys.argv[1]).resolve()
lib = C.CDLL(str(library))
P, S = C.c_void_p, C.c_char_p
for name, args, result in [
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_delete_chat', [P, S], C.c_int),
    ('dc_run', [P, S, S, S, P], P), ('dc_workspace_request', [P, S], P),
]:
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result
open_worker = getattr(lib, 'dc_open_agent_worker', None)
if open_worker:
    open_worker.argtypes, open_worker.restype = [P], P
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', Approve), ('cancelled', Cancel)]


crash_child = sys.argv[2:3] in (['--crash-child'],['--crash-during-wait'])
approvals = []
allow = True
rename_on_approval = None
stop_marker = None


@Event
def event(_, name, call):
    if sys.argv[2:3] == ['--crash-child'] and name == b'tool.post_execute' and call == b'owned-job-call':
        Path(sys.argv[5]).write_text('effect returned before result checkpoint')
        time.sleep(30)


@Approve
def approve(_, tool, args):
    approvals.append((tool.decode(), json.loads(args)))
    if rename_on_approval:
        root, held = rename_on_approval
        root.rename(held)
        root.mkdir()
    return int(allow)


@Cancel
def cancelled(_):
    return int(stop_marker is not None and stop_marker.exists())


hooks = Hooks(None, event, approve, cancelled)


def take(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)


if crash_child:
    store = lib.dc_open(os.fsencode(sys.argv[3]))
    assert store
    chat, prompt = (b'crash',b'crash start') if sys.argv[2]=='--crash-child' else (b'wait-crash',b'crash during wait')
    take(lib.dc_run(store, chat, sys.argv[4].encode(), prompt, C.byref(hooks)))
    raise SystemExit('Tool returned without stopping at the intended crash boundary')


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = body['messages']
        index = max(i for i, msg in enumerate(messages) if msg['role'] == 'user')
        prompt = messages[index]['content']
        tail = messages[index+1:]
        if not tail:
            schemas[prompt] = {tool['function']['name'] for tool in body.get('tools', [])}
            tool, args = proposals[prompt]
            call = dict(id='owned-job-call', type='function',
                        function=dict(name=tool, arguments=' '+json.dumps(args)+'\n'))
            message = dict(role='assistant', content=None, tool_calls=[call])
        else:
            observations[prompt] = tail[-1]['content']
            message = dict(role='assistant', content='Observed job tool result.')
        data = json.dumps(dict(choices=[dict(message=message,
            finish_reason='tool_calls' if not tail else 'stop')])).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def wait_for(predicate):
    end = time.monotonic()+8
    while time.monotonic()<end:
        result = predicate()
        if result:
            return result
        time.sleep(.025)
    raise AssertionError('Timed out waiting for fixture result')


def decoded(value):
    assert value['encoding'] in ('hex', 'utf8'), value
    return bytes.fromhex(value['output']) if value['encoding']=='hex' else value['output'].encode()


namespace_refusal = '--namespace-refusal' in sys.argv[2:]
proposals, schemas, observations = {}, {}, {}
server = Server(('127.0.0.1', 0), Model)
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix='dunlin-desktop-process-jobs-') as tmp:
        root = Path(tmp).resolve()
        data, work = root/'state', root/'project'
        data.mkdir(mode=0o700)
        work.mkdir()
        config = dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port),
                      model='fixture', protocol='chat', stream=False, desktop_tools='ask')
        store = lib.dc_open(os.fsencode(data))
        assert store

        def req(op, **kw):
            return take(lib.dc_workspace_request(store,json.dumps(dict(op=op, **kw)).encode()))

        def run(prompt, tool, args, chat='jobs', policy='ask', connection=None):
            proposals[prompt] = tool, args
            observations.pop(prompt, None)
            cfg = json.dumps(dict(config, desktop_tools=policy)).encode()
            return take(lib.dc_run(connection or store,chat.encode(),cfg,prompt.encode(),C.byref(hooks)))

        def query(prompt, tool, args, chat='jobs', policy='ask', connection=None):
            result = run(prompt,tool,args,chat,policy,connection)
            assert result['status']=='completed' and prompt in observations, (prompt,result)
            return json.loads(observations[prompt])

        def state(prompt, job):
            return query(prompt,'job_status',dict(job_id=job))

        def terminal(job):
            def settled():
                value = state('poll terminal job',job)
                return value if value['state'] not in ('running','cancelling') else None
            return wait_for(settled)

        try:
            if '--workflow-receipt-only' in sys.argv[2:]:
                assert lib.dc_add_chat(store,b'jobs',b'Jobs',os.fsencode(work))
                assert lib.dc_add_chat(store,b'other',b'Other',os.fsencode(work))
                broken, missing, orphan, valid, queued, blank, process, hidden = (key*64 for key in '12345678')
                workflow_rows = [
                    (broken,'jobs','succeeded','{"text":'),
                    (missing,'jobs','succeeded',''),
                    (orphan,'jobs',None,''),
                    (valid,'jobs','succeeded',json.dumps(dict(status='completed',text='完成'))),
                    (queued,'jobs','queued',''),
                    (blank,'jobs','succeeded',json.dumps(dict(status='completed',text=''))),
                    (hidden,'other','succeeded',json.dumps(dict(status='completed',text='private'))),
                ]
                db = isolated_sqlite.connect(data/'conversations.sqlite')
                try:
                    for job, chat, job_state, payload in workflow_rows:
                        child = 'workflow-'+job[:32]
                        if job_state is not None:
                            db.execute('INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state)'
                                       ' VALUES(?,?,?,\'\',\'owned\',\'\',0,0,\'Owned fixture\',?)',
                                       (child,'fixture',chat,job_state))
                        db.execute('INSERT INTO agent_workflow_jobs(id,job,owner,chat,registry_revision,engine,deadline,budget,'
                                   'policy,request,receipt,ready,result) VALUES(?,?,\'fixture-owner\',?,0,\'\',0,0,\'ask\',\'{}\',\'{}\',1,?)',
                                   (job,child,chat,payload))
                    db.execute('INSERT INTO process_jobs(scope,id,state,exit_code,next_byte,output) VALUES(?,?,2,7,3,?)',
                               ('jobs',process,b'end'))
                    db.commit()
                finally:
                    db.close()
                accepted = []
                for job in (broken,missing,orphan):
                    for tool in ('job_status','job_output'):
                        prompt = '{} {}'.format(tool,job[0])
                        run(prompt,tool,dict(job_id=job))
                        value = observations.get(prompt,'')
                        if 'Background job storage failed' not in value:
                            accepted.append((prompt,value))
                assert not accepted, accepted
                first = query('page with damaged workflow receipts','job_list',dict(limit=3))
                assert first==dict(jobs=[dict(job_id=job,error='receipt_unavailable')
                                         for job in (broken,missing,orphan)],next_after=orphan), first
                rest = query('page after damaged workflow receipts','job_list',dict(after=first['next_after']))
                assert [row['job_id'] for row in rest['jobs']]==[valid,queued,blank,process], rest
                value = query('valid workflow output','job_output',dict(job_id=valid))
                assert value['state']=='completed' and decoded(value)=='完成'.encode()
                for job,expected in ((queued,'queued'),(blank,'completed')):
                    value = query('read empty workflow '+expected,'job_output',dict(job_id=job))
                    assert value['state']==expected and decoded(value)==b'' and value['next_cursor']==0
                assert [row['job_id'] for row in query('same workflow list scope','job_list',{},chat='other')['jobs']]==[hidden]
                assert not approvals and not list(work.iterdir())
                print('PASS corrupt workflow receipts are discoverable without false completion, lost pages or effects',flush=True)
                raise SystemExit(0)
            if '--list-receipt-only' in sys.argv[2:]:
                assert lib.dc_add_chat(store,b'jobs',b'Jobs',os.fsencode(work))
                assert lib.dc_add_chat(store,b'other',b'Other',os.fsencode(work))
                damaged, healthy, hidden = (digit*64 for digit in 'abc')
                with sqlite3.connect(str(data/'conversations.sqlite')) as db:
                    db.executemany(
                        'INSERT INTO process_jobs(scope,id,state,exit_code,next_byte,output) VALUES(?,?,2,?,?,?)',
                        [('jobs',damaged,7,4,b'one'),('jobs',healthy,0,3,b'two'),('other',hidden,0,5,b'other')])
                run('read damaged receipt','job_status',dict(job_id=damaged))
                assert 'Background job storage failed' in observations.get('read damaged receipt','')
                result = run('list damaged first page','job_list',dict(limit=1))
                raw = observations.get('list damaged first page','')
                assert raw.startswith('{'), (result,raw)
                first = json.loads(raw)
                assert first==dict(jobs=[dict(job_id=damaged,error='receipt_unavailable')],next_after=damaged), first
                second = query('list healthy next page','job_list',dict(limit=1,after=first['next_after']))
                assert second==dict(jobs=[state('read healthy receipt',healthy)]), second
                assert [job['job_id'] for job in query('list both receipts','job_list',{})['jobs']]==[damaged,healthy]
                assert query('list other chat','job_list',{},chat='other')['jobs'][0]['job_id']==hidden
                with db:
                    db.execute('UPDATE process_jobs SET next_byte=3 WHERE scope=? AND id=?',('jobs',damaged))
                    assert db.execute('SELECT count(*) FROM process_jobs').fetchone()==(3,)
                recovered = query('list after repair','job_list',dict(limit=1))
                assert recovered==dict(jobs=[state('read repaired receipt',damaged)],next_after=damaged)
                assert recovered['jobs'][0]['exit_code']==7
                assert decoded(query('read repaired output','job_output',dict(job_id=damaged)))==b'one'
                malformed = {
                    'overflowed state': (2**32+2,7,0,3,b'one'),
                    'text state': ('invalid',-1,0,0,b''),
                    'overflowed exit code': (2,2**32+7,0,3,b'one'),
                    'out of range exit code': (2,256,0,0,b''),
                    'negative exit code': (2,-1,0,0,b''),
                    'text exit code': (2,'invalid',0,0,b''),
                    'text first byte': (2,0,'invalid',3,b'one'),
                    'fractional next byte': (2,0,0,3.5,b'one'),
                    'text output': (2,0,0,3,'one'),
                }
                malformed_ids = {name: str(i)*64 for i,name in enumerate(malformed,1)}
                with db:
                    db.executemany(
                        'INSERT INTO process_jobs(scope,id,state,exit_code,first_byte,next_byte,output) VALUES(?,?,?,?,?,?,?)',
                        [('jobs',malformed_ids[name],*row) for name,row in malformed.items()])
                db.close()
                accepted = []
                for name, job in malformed_ids.items():
                    for tool in ('job_status','job_output'):
                        prompt = f'{tool} for {name}'
                        run(prompt,tool,dict(job_id=job))
                        if 'Background job storage failed' not in observations.get(prompt,''):
                            accepted.append((name,tool,observations.get(prompt)))
                page = query('list malformed before valid','job_list',dict(limit=len(malformed_ids)))
                invalid_receipts = [dict(job_id=job,error='receipt_unavailable') for job in malformed_ids.values()]
                assert not accepted, accepted
                assert page==dict(jobs=invalid_receipts,next_after=invalid_receipts[-1]['job_id']), page
                tail = query('list valid after malformed','job_list',dict(after=page['next_after']))
                assert tail==dict(jobs=[state('read retained repaired receipt',damaged),
                                        state('read retained healthy receipt',healthy)]), tail
                assert not approvals and not list(work.iterdir())
                print('PASS damaged job stays discoverable, neighboring receipts remain readable, and repaired output is preserved',flush=True)
                print('PASS malformed SQLite rows produce no direct receipt or output and preserve list paging',flush=True)
                raise SystemExit(0)
            for chat in ['jobs','other','crash','replacement','foreground','wait-stop','wait-crash']:
                assert lib.dc_add_chat(store,chat.encode(),chat.encode(),os.fsencode(work))
            for chat in ['jobs','replacement']:
                assert req('permissions.set',chat=chat,mode='full-access')['ok']
            allow = False
            denied = dict(command='printf SHOULD_NOT_APPEAR > denied.txt')
            result = run('deny start','job_start',denied)
            if sys.platform == 'darwin' and 'job_start' not in schemas['deny start']:
                # e717a6a's original fixture treated every tool rejection as a
                # terminal denied turn. An unavailable-tool error is now an
                # observation: the model can finish, with zero approvals/jobs.
                # Genuine permission denial of an available tool still stops.
                assert result['status']=='completed', result
                assert observations['deny start'].startswith('Tool not executed.'), observations
                assert not approvals and not (work/'denied.txt').exists()
                assert query('unavailable start created no jobs','job_list',{})=={'jobs':[]}
                refused = dict(path='denied.txt',text='SHOULD_NOT_APPEAR',expected_sha256='new')
                result = run('deny available file effect','write_file',refused,chat='other')
                assert result['status']=='denied', result
                assert approvals==[('write_file',refused)] and not (work/'denied.txt').exists()
                assert query('permission denial created no jobs','job_list',{})=={'jobs':[]}
                print('PASS unavailable job_start error observed and model completed with zero dispatch; available write_file permission denial remains terminal, with no file effect',flush=True)
                from quarantine import announce_quarantine
                announce_quarantine('tests/desktop_process_jobs.py')
                raise SystemExit(0)
            assert result['status']=='denied', result
            assert approvals==[('job_start',denied)] and not (work/'denied.txt').exists()
            allow = True
            assert query('list after denial','job_list',{})=={'jobs':[]}

            invalid = [
                dict(command='printf x', executable='/bin/echo', argv=['x']),
                dict(executable='/bin/echo'),
                dict(command='printf x', timeout_ms=0),
                dict(command='printf x', timeout_ms=None),
                dict(command='printf x', foreground_wait_ms=True),
                dict(command='printf x', foreground_wait_ms=0),
                dict(command='printf x', foreground_wait_ms=60001),
            ]
            for args in invalid:
                run('reject invalid start','job_start',args)
            assert len(approvals)==1
            assert query('list after invalid starts','job_list',{})=={'jobs':[]}

            if namespace_refusal:
                command = dict(command='printf SHOULD_NOT_RUN > marker.txt; exit 7')
            else:
                command = dict(command="printf first; printf err >&2; printf '\\000'; exit 7")
            value = query('start one shot','job_start',command)
            assert approvals[-1]==('job_start',command) and len(approvals)==2
            assert value['state']=='submitted' and len(value['job_id'])==64, value
            job = value['job_id']
            terminal_value = terminal(job)
            assert terminal_value['state']=='completed', terminal_value
            page = query('page one','job_output',dict(job_id=job,max_bytes=4))
            assert page['next_cursor']==4 and not page['lossy']
            repeated = query('page again','job_output',dict(job_id=job,max_bytes=4))
            assert page==repeated
            remainder = query('remainder','job_output',dict(job_id=job,cursor=4))
            output = decoded(page)+decoded(remainder)
            if namespace_refusal:
                assert terminal_value['exit_code']==126 and b'Forbidden: trusted namespace write isolation unavailable' in output, (terminal_value,output)
                assert not (work/'marker.txt').exists()
            else:
                assert terminal_value['exit_code']==7 and output==b'firsterr\x00', (terminal_value,output)
                assert remainder['encoding']=='hex', remainder
            assert remainder['next_cursor']==terminal_value['next_offset']
            assert query('same chat list','job_list',{})['jobs']==[terminal_value]
            assert query('other chat list','job_list',{},chat='other')=={'jobs':[]}
            run('other chat status','job_status',dict(job_id=job),chat='other')
            assert 'Job unavailable in this conversation' in observations.get('other chat status','')
            ro = query('read only status','job_status',dict(job_id=job),policy='readOnly')
            assert ro==terminal_value
            assert {'job_status','job_output','job_list'} <= schemas['read only status']
            assert not {'job_start','job_cancel'} & schemas['read only status']
            run('no tools list','job_list',{},policy='noTools')
            assert not {name for name in schemas['no tools list'] if name.startswith('job_')}
            assert len(approvals)==2
            print('PASS ordinary model tool schemas, full-access one-shot start approval, denied and invalid effects, scoped cross-turn status/list, lossless byte paging and known actual exit {}'.format(terminal_value['exit_code']),flush=True)

            rename_on_approval = work, root/'pinned'
            try:
                rejected = run('replace approved path','job_start',dict(command='printf bad > wrong-root.txt'),chat='replacement')
            finally:
                rename_on_approval = None
                work.rmdir()
                (root/'pinned').rename(work)
            assert rejected == dict(status='failed',text='Invalid command or unavailable workspace'), rejected
            assert query('replacement did not allocate','job_list',{},chat='replacement')=={'jobs':[]}
            assert not (work/'wrong-root.txt').exists()
            print('PASS replacement of approved workspace path fails closed before job admission',flush=True)

            if not namespace_refusal:
                live = query('start live','job_start',dict(command='printf active; sleep 15; printf unexpected > cancelled.txt'))['job_id']
                def live_output():
                    value = query('poll live output','job_output',dict(job_id=live))
                    return value if decoded(value)==b'active' else None
                assert wait_for(live_output)['state']=='running'
                if open_worker:
                    worker = open_worker(store)
                    assert worker
                    try:
                        shared = query('worker observes live','job_output',dict(job_id=live),connection=worker)
                        assert shared['state']=='running' and decoded(shared)==b'active'
                    finally:
                        lib.dc_close(worker)
                    assert state('owner still has job',live)['state']=='running'
                    print('PASS worker connection shares the live owner registry without running recovery',flush=True)
                assert not lib.dc_delete_chat(store,b'jobs')
                allow = False
                assert run('decline cancellation','job_cancel',dict(job_id=live))['status']=='denied'
                assert state('after cancellation denied',live)['state']=='running'
                allow = True
                assert query('approve cancellation','job_cancel',dict(job_id=live))['state']=='cancelling'
                assert approvals[-2:]==[('job_cancel',{'job_id':live})]*2
                assert terminal(live)['state']=='unknown'
                assert not (work/'cancelled.txt').exists()
                first = query('first list page','job_list',dict(limit=1))
                second = query('second list page','job_list',dict(limit=1,after=first['next_after']))
                assert {j['job_id'] for j in first['jobs']+second['jobs']}=={job,live}
                assert lib.dc_delete_chat(store,b'jobs')
                assert lib.dc_add_chat(store,b'jobs',b'New chat',os.fsencode(work))
                assert query('reused scope has no rows','job_list',{})=={'jobs':[]}
                print('PASS background work outlives admitting turn; live output, active chat retention, explicit cancellation and scoped list pagination',flush=True)
                executable = dict(executable='/bin/echo',argv=['one argument','two'],timeout_ms=5000)
                direct = query('direct executable','job_start',executable)['job_id']
                assert approvals[-1]==('job_start',executable)
                assert terminal(direct)['exit_code']==0
                assert decoded(query('direct argv output','job_output',dict(job_id=direct)))==b'one argument two\n'
                print('PASS exact executable argv and timeout approval with observed process output',flush=True)

            waiting = dict(command='printf completed; exit 7',foreground_wait_ms=2000,timeout_ms=4000)
            value = query('inline foreground result','job_start',waiting,chat='foreground')
            assert approvals[-1]==('job_start',waiting)
            assert value['kind']=='foreground' and value['state']=='completed', value
            if namespace_refusal:
                assert value['exit_code']==126 and b'Forbidden: trusted namespace write isolation unavailable' in decoded(value), value
            else:
                assert value['exit_code']==7 and decoded(value)==b'completed', value
            before = len(approvals)
            config['tool_timeout_ms'] = 200
            try:
                rejected = run('wait exceeds tool budget','job_start',
                               dict(command='printf no > budget.txt',foreground_wait_ms=250),chat='foreground')
            finally:
                config.pop('tool_timeout_ms')
            assert rejected['status']=='budget' and 'remaining tool budget' in rejected['text'], rejected
            assert len(approvals)==before+1 and not (work/'budget.txt').exists()
            assert len(query('budget did not admit','job_list',{},chat='foreground')['jobs'])==1
            print('PASS explicit wait returns a bounded terminal result and rejects an oversized wait before dispatch',flush=True)

            if not namespace_refusal:
                before = len(approvals)
                waiting = dict(command='printf once >> promoted.txt; printf head; sleep 1; printf tail; exit 4',
                               foreground_wait_ms=400,timeout_ms=4000)
                value = query('promote after foreground window','job_start',waiting)
                assert value['kind']=='promoted' and value['state']=='running', value
                assert len(approvals)==before+1 and approvals[-1]==('job_start',waiting)
                job = value['job_id']
                assert terminal(job)['exit_code']==4
                rest = query('continue promoted output','job_output',dict(job_id=job,cursor=value['next_cursor']))
                assert decoded(value)+decoded(rest)==b'headtail', (value,rest)
                assert (work/'promoted.txt').read_text()=='once'
                print('PASS deadline hands off the same running job once; cursor continues from the inline observation',flush=True)

                stop_marker = work/'stop-marker.txt'
                before = len(approvals)
                waiting = dict(command='printf once >> stop-marker.txt; sleep 2; printf late > stop-late.txt',
                               foreground_wait_ms=5000,timeout_ms=6000)
                try:
                    stopped = run('cancel before handoff','job_start',waiting,chat='wait-stop')
                finally:
                    stop_marker = None
                assert stopped['status']=='unknown', stopped
                assert len(approvals)==before+1 and approvals[-1]==('job_start',waiting)
                inspected = req('recovery.inspect',chat='wait-stop')
                assert inspected['ok'], inspected
                abandoned = req('recovery.abandon',chat='wait-stop',
                                stateHash=inspected['data']['stateHash'],acknowledgeUnknown=True)
                assert abandoned['ok'], abandoned
                def settle_stop():
                    rows = query('inspect stopped foreground','job_list',{},chat='wait-stop')['jobs']
                    assert len(rows)==1, rows
                    return rows[0] if rows[0]['state']=='unknown' else None
                assert wait_for(settle_stop)['state']=='unknown'
                print('PASS user Stop before handoff cancels supervision with the original approval and keeps uncertain effects discoverable',flush=True)
        finally:
            lib.dc_close(store)

        if not namespace_refusal:
            signalled = root/'boundary'
            started = work/'started.txt'
            proposals['crash start'] = ('job_start',dict(command='printf once >> started.txt; sleep 3; printf late > late.txt',foreground_wait_ms=300))
            child = subprocess.Popen([sys.executable,'-B',__file__,str(library),'--crash-child',str(data),json.dumps(config),str(signalled)])
            try:
                wait_for(lambda: signalled.exists() and started.exists())
                child.kill()
                assert child.wait(timeout=8)<0
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=8)
            store = lib.dc_open(os.fsencode(data))
            assert store
            try:
                inspected = req('recovery.inspect',chat='crash')
                assert inspected['ok'], inspected
                abandoned = req('recovery.abandon',chat='crash',
                                stateHash=inspected['data']['stateHash'],acknowledgeUnknown=True)
                assert abandoned['ok'], abandoned
                rows = query('discover without replay','job_list',{},chat='crash')['jobs']
                assert len(rows)==1 and rows[0]['state']=='unknown', rows
                time.sleep(3.1)
                assert started.read_text()=='once' and not (work/'late.txt').exists()
                assert (work/'stop-marker.txt').read_text()=='once' and not (work/'stop-late.txt').exists()
                assert query('recheck after recovery','job_status',dict(job_id=rows[0]['job_id']),chat='crash')==rows[0]
                print('PASS hard-killed owner before canonical result; discovery without prior job ID, unknown state, stopped child and no replay',flush=True)
            finally:
                lib.dc_close(store)

            started = work/'during-wait.txt'
            proposals['crash during wait'] = ('job_start',dict(
                command='printf once >> during-wait.txt; sleep 3; printf late > during-wait-late.txt',
                foreground_wait_ms=10000))
            child = subprocess.Popen([sys.executable,'-B',__file__,str(library),'--crash-during-wait',str(data),json.dumps(config)])
            try:
                wait_for(started.exists)
                assert child.poll() is None
                child.kill()
                assert child.wait(timeout=8)<0
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=8)
            assert 'crash during wait' not in observations
            store = lib.dc_open(os.fsencode(data))
            assert store
            try:
                inspected = req('recovery.inspect',chat='wait-crash')
                assert inspected['ok'], inspected
                abandoned = req('recovery.abandon',chat='wait-crash',
                                stateHash=inspected['data']['stateHash'],acknowledgeUnknown=True)
                assert abandoned['ok'], abandoned
                rows = query('discover lost foreground','job_list',{},chat='wait-crash')['jobs']
                assert len(rows)==1 and rows[0]['state']=='unknown', rows
                time.sleep(3.1)
                assert started.read_text()=='once' and not (work/'during-wait-late.txt').exists()
                print('PASS hard-killed owner during the foreground window; no handoff receipt, no replay, durable unknown job',flush=True)
            finally:
                lib.dc_close(store)
finally:
    server.shutdown()
    server.server_close()
