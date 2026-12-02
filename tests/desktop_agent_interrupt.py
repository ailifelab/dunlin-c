"""Run an approved, directed interrupt against a live Desktop worker."""
import ctypes as C
import http.server
import json
from pathlib import Path
import socketserver
import sys
import tempfile
import threading

from desktop_fixture_sqlite import connect as connect_test_writer, isolated_sqlite

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
Ptr, Str = C.c_void_p, C.c_char_p
for symbol, args, result in (
    ('dc_open', [Str], Ptr),
    ('dc_open_agent_worker', [Ptr], Ptr),
    ('dc_close', [Ptr], None),
    ('dc_free', [Ptr], None),
    ('dc_workspace_request', [Ptr, Str], Ptr),
    ('dc_agent_mail_request', [Ptr, Str], Ptr),
    ('dc_run_with_secret', [Ptr, Str, Str, Str, Ptr, Str], Ptr),
    ('dc_messages', [Ptr, Str], Ptr),
    ('dc_retry_chat_turn_with_vault', [Ptr, Str, Str, Str, Ptr, Str, Ptr], Ptr),
    ('dc_agent_execute', [Ptr, Str, Str, Str, Ptr], Ptr),
):
    function = getattr(lib, symbol)
    function.argtypes, function.restype = args, result


def read(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)


Approve = C.CFUNCTYPE(C.c_int, Ptr, Str, Str)


class Hooks(C.Structure):
    _fields_ = [('user', Ptr), ('event', Ptr), ('approve', Approve), ('cancelled', Ptr)]


reached_approval = threading.Event()
release_approval = threading.Event()
reached_network = threading.Event()
release_network = threading.Event()
network_answered = threading.Event()
calls = []
errors = []
wake_history = []
wake_mail = 'owned directed wake asking for a write'
human_retry = 'owned human retry after a settled collaboration task'
wake_send = {'agent_id': 'wake-child', 'id': 'wake-write', 'message': wake_mail}


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        tail = request['messages'][-1]
        first_human_attempt = tail['role'] == 'user' and tail['content'] == human_retry and not any(
            message['role'] == 'user' and message['content'] == human_retry for message in calls)
        calls.append(tail)
        if first_human_attempt:
            self.send_error(503)
            return
        tool = action = None
        if tail['role'] == 'user':
            if tail['content'] == 'interrupt target':
                reached_approval.wait(8)
                tool, action = 'interrupt_agent', {'agent_id': 'target'}
            elif tail['content'] == 'interrupt held network':
                reached_network.wait(8)
                tool, action = 'interrupt_agent', {'agent_id': 'target-network'}
            elif tail['content'].endswith('interrupt original child'):
                tool, action = 'interrupt_agent', {'agent_id': 'stable-child'}
            elif tail['content'].endswith('send directed wake'):
                tool, action = 'send_child_message', wake_send
            elif tail['content'].endswith('interrupt directed wake'):
                tool, action = 'interrupt_agent', {'agent_id': 'wake-child'}
            elif tail['content'] == 'held network':
                reached_network.set()
                release_network.wait(12)
                network_answered.set()
            elif tail['content'] == 'held write' or wake_mail in tail['content']:
                if wake_mail in tail['content']:
                    wake_history.extend(request['messages'])
                tool = 'write_file'
                action = {'path': 'must-remain-absent.txt', 'text': 'denied by interruption', 'expected_sha256': 'new'}
        message = {'role': 'assistant', 'content': 'owned completion'}
        if tool:
            message = {'role': 'assistant', 'content': None, 'tool_calls': [
                {'id': tool, 'type': 'function', 'function': {'name': tool, 'arguments': json.dumps(action)}}]}
        raw = json.dumps({'choices': [{'message': message, 'finish_reason': 'tool_calls' if tool else 'stop'}]}).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        try:
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError):
            if tail.get('content') != 'held network':
                raise


class ModelServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with ModelServer(('127.0.0.1', 0), Peer) as peer, tempfile.TemporaryDirectory() as tmp:
    serving = threading.Thread(target=peer.serve_forever, daemon=True)
    serving.start()
    root = Path(tmp)
    state, workspace = root / 'state', root / 'workspace'
    state.mkdir(mode=0o700)
    workspace.mkdir()
    owner = lib.dc_open(str(state).encode())
    assert owner
    workers, threads = [], []

    def request(op, **arguments):
        result = read(lib.dc_workspace_request(owner, json.dumps(dict(op=op, **arguments)).encode()))
        assert result['ok'], result
        return result.get('data')

    def jobs():
        return {item['id']: item for item in request('agents.list')}

    @Approve
    def allow_parent(_, tool, arguments):
        if tool != b'interrupt_agent' or json.loads(arguments) not in (
            {'agent_id': 'target'}, {'agent_id': 'target-network'}, {'agent_id': 'stable-child'},
            {'agent_id': 'wake-child'}
        ):
            errors.append((tool, arguments))
            return 0
        return 1

    @Approve
    def held_approval(_, tool, _arguments):
        if tool != b'write_file':
            errors.append(tool)
            return 0
        reached_approval.set()
        return int(release_approval.wait(12))

    try:
        model = dict(id='m', name='Owned', endpoint=f'http://127.0.0.1:{peer.server_port}/v1',
                     model='owned', protocolName='chat', authentication='none', maxOutput=256)
        revision = request('config.save', revision=0, models=[model], providers=[])['revision']
        request('projects.create', id='p', name='Project', path=str(workspace), model='m',
                instructions='', policy='ask', context=[])
        for job, task, parent in (('ancestor', 'interrupt target', ''), ('target', 'held write', 'ancestor'),
                                  ('grandchild', 'grandchild survives', 'target')):
            request('agents.create', id=job, project='p', task=task, model='m', revision=revision, parent=parent)
        # Admit two synthetic workers on the same fixture resource. This only
        # adjusts scheduler load, not file authority or the approval callbacks.
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id IN ('ancestor','target')")
        config = request('config.model', id='m', revision=revision)
        config.update(stream=False, desktop_tools='ask')
        config = json.dumps(config).encode()
        results = {}

        def execute(worker, job, approve):
            hooks = Hooks(None, None, approve, None)
            results[job] = read(lib.dc_agent_execute(worker, job.encode(), config, b'', C.byref(hooks)))

        for job, approve in (('target', held_approval), ('ancestor', allow_parent)):
            workers.append(lib.dc_open_agent_worker(owner))
            assert workers[-1]
            t = threading.Thread(target=execute, args=(workers[-1], job, approve), daemon=True)
            threads.append(t)
            t.start()
            if job == 'target':
                assert reached_approval.wait(8), 'child did not reach the real tool approval boundary'
        threads[1].join(8)
        assert not threads[1].is_alive() and results['ancestor']['status'] == 'completed', results
        response = next(m for m in calls if m.get('tool_call_id') == 'interrupt_agent')
        assert json.loads(response['content']) == {'accepted': True}, response
        assert threads[0].is_alive(), 'interrupt returned only after the target finished'
        assert jobs()['grandchild']['state'] == 'queued'
        request('agents.send', project='p', sender='agent-ancestor', receiver='agent-target',
                id='retained-inbox', text='retain pending mail', target='next-turn')
        release_approval.set()
        threads[0].join(8)
        assert not threads[0].is_alive() and results['target']['status'] == 'cancelled', results
        assert not (workspace / 'must-remain-absent.txt').exists()
        assert jobs()['target']['state'] == 'cancelled' and jobs()['grandchild']['state'] == 'queued'
        assert request('agents.messages', project='p')[0]['state'] == 'pending'
        grandchild = read(lib.dc_agent_execute(workers[0], b'grandchild', config, b'', None))
        assert grandchild['status'] == 'completed', grandchild
        for job, task, parent in (('ancestor-network', 'interrupt held network', ''),
                                  ('target-network', 'held network', 'ancestor-network')):
            request('agents.create', id=job, project='p', task=task, model='m', revision=revision, parent=parent)
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id IN ('ancestor-network','target-network')")
        waiting = threading.Thread(target=execute, args=(workers[0], 'target-network', held_approval), daemon=True)
        controlling = threading.Thread(target=execute, args=(workers[1], 'ancestor-network', allow_parent), daemon=True)
        threads.extend((waiting, controlling))
        waiting.start()
        assert reached_network.wait(8)
        controlling.start()
        controlling.join(8)
        waiting.join(8)
        assert not waiting.is_alive() and not controlling.is_alive()
        assert not network_answered.is_set(), 'target did not stop before the model answered'
        assert results['target-network']['status'] == 'cancelled', results
        assert results['ancestor-network']['status'] == 'completed', results
        assert jobs()['target-network']['state'] == 'cancelled'
        assert not errors, errors
        print('PASS live ancestor interrupts a held HTTP request and blocks a late approval; mailbox and grandchild remain usable')
        if '--comparison' in sys.argv:
            print(json.dumps(dict(id='live-target', accepted=True, targetStopped=True, grandchildUnaffected=True),
                             separators=(',', ':')))
        for job, task, parent in (('owner-parent', 'parent seed', ''),
                                  ('owner-target', 'held write', 'owner-parent'),
                                  ('owner-grandchild', 'untouched', 'owner-target')):
            request('agents.create', id=job, project='p', task=task, model='m', revision=revision, parent=parent)
        assert read(lib.dc_agent_execute(workers[0], b'owner-parent', config, b'', None))['status'] == 'completed'
        reached_approval.clear()
        release_approval.clear()
        held = threading.Thread(target=execute, args=(workers[0], 'owner-target', held_approval), daemon=True)
        threads.append(held)
        held.start()
        assert reached_approval.wait(8)
        active = jobs()['owner-target']
        generation = active['generation']
        assert active['state'] == 'running' and generation > 0

        def native_stop(project, observed):
            payload = dict(op='agents.interruptRun', id='owner-target', project=project, generation=observed)
            return read(lib.dc_agent_mail_request(owner, json.dumps(payload).encode()))

        assert native_stop('wrong-project', generation)['error'] == 'agent_interrupt_stale'
        assert native_stop('p', generation+1)['error'] == 'agent_interrupt_stale'
        assert not jobs()['owner-target']['interruptPending']
        assert native_stop('p', generation)['data'] == dict(id='owner-target', accepted=True, generation=generation)
        assert native_stop('p', generation)['ok'] and jobs()['owner-target']['interruptPending']
        request('agents.send', project='p', sender='agent-owner-parent', receiver='agent-owner-target',
                id='owner-retained-mail', text='retain after native control', target='next-turn')
        release_approval.set()
        held.join(8)
        assert not held.is_alive() and results['owner-target']['status'] == 'cancelled'
        assert native_stop('p', generation)['error'] == 'agent_interrupt_stale'
        assert jobs()['owner-grandchild']['state'] == 'queued'
        assert any(row['receiver']=='agent-owner-target' and row['state']=='pending'
                   for row in request('agents.messages', project='p'))
        assert not (workspace / 'must-remain-absent.txt').exists() and not errors
        print('PASS native owner narrow route checks project and generation, persists interrupt and retains mail')
        if '--comparison' in sys.argv:
            print(json.dumps(dict(id='owner-live-target', accepted=True, targetStopped=True, grandchildUnaffected=True),
                             separators=(',', ':')))

        request('agents.create', id='stable-parent', project='p', task='parent seed',
                model='m', revision=revision)
        request('agents.create', id='stable-child', project='p', task='child seed',
                model='m', revision=revision, parent='stable-parent')
        for job in ('stable-parent', 'stable-child'):
            assert read(lib.dc_agent_execute(workers[0], job.encode(), config, b'', None))['status'] == 'completed'

        def continue_job(job, source, task):
            request('agents.continue', id=job, sourceJob=source, project='p', task=task, revision=revision)

        continue_job('child-live-again', 'stable-child', 'held write')
        request('agents.create', id='stable-peer', project='p', task='interrupt original child',
                model='m', revision=revision)
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id IN "
                        "('child-live-again','stable-peer')")
        reached_approval.clear()
        release_approval.clear()
        child = threading.Thread(target=execute, args=(workers[0], 'child-live-again', held_approval), daemon=True)
        threads.append(child)
        child.start()
        assert reached_approval.wait(8)
        execute(workers[1], 'stable-peer', allow_parent)
        rejected = 'Target is not an eligible live descendant.'
        assert results['stable-peer'] == dict(status='failed', text=rejected)
        assert not jobs()['child-live-again']['interruptPending'], 'a peer interrupted someone else’s child'
        assert child.is_alive() and jobs()['stable-child']['state'] == 'succeeded'

        approvals_rejected = []

        @Approve
        def deny_parent(_, tool, arguments):
            approvals_rejected.append((tool, json.loads(arguments)))
            return 0

        def control_from_parent(job, approval):
            continue_job(job, 'stable-parent', 'interrupt original child')
            with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
                sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id=?", (job,))
            execute(workers[1], job, approval)

        control_from_parent('parent-denied', deny_parent)
        assert approvals_rejected == [(b'interrupt_agent', {'agent_id': 'stable-child'})]
        assert not jobs()['child-live-again']['interruptPending']

        # Model a parked generation alongside the live worker. The resolver
        # must reject an ambiguous stable ID without interrupting either run.
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state,generation)"
                        " SELECT 'child-parked',project,chat,parent,model,resource,0,depth,task,'waiting',generation-1"
                        " FROM agent_jobs WHERE id='child-live-again'")
            sql.execute("INSERT INTO agent_project_continuations(job,basis,revision)"
                        " SELECT 'child-parked',basis,revision FROM agent_project_continuations WHERE job='child-live-again'")
        control_from_parent('parent-ambiguous', allow_parent)
        assert results['parent-ambiguous'] == dict(status='failed', text=rejected)
        assert not any(jobs()[job]['interruptPending'] for job in ('child-live-again', 'child-parked'))
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("DELETE FROM agent_project_continuations WHERE job='child-parked'")
            sql.execute("DELETE FROM agent_jobs WHERE id='child-parked'")

        start = len(calls)
        control_from_parent('parent-live-again', allow_parent)
        assert results['parent-live-again']['status'] == 'completed', results['parent-live-again']
        responses = [m for m in calls[start:] if m.get('tool_call_id') == 'interrupt_agent']
        assert responses, (results['parent-live-again'], calls[start:])
        [response] = responses
        assert response['content'] == '{"accepted":true}', response
        assert jobs()['child-live-again']['interruptPending']
        assert jobs()['stable-child']['state'] == 'succeeded' and not jobs()['stable-child']['interruptPending']
        release_approval.set()
        child.join(8)
        assert not child.is_alive() and results['child-live-again']['status'] == 'cancelled'
        assert not (workspace / 'must-remain-absent.txt').exists() and not errors

        continue_job('parent-after-child', 'stable-parent', 'interrupt original child')
        execute(workers[1], 'parent-after-child', allow_parent)
        assert results['parent-after-child'] == dict(status='failed', text=rejected)
        assert jobs()['child-live-again']['state'] == 'cancelled'
        print('PASS a resumed parent interrupts the current child generation by its original ID; peer, denied, ambiguous and idle controls are rejected')

        request('agents.create', id='wake-parent', project='p', task='mail parent seed',
                model='m', revision=revision)
        request('agents.create', id='wake-child', project='p', task='mail child seed',
                model='m', revision=revision, parent='wake-parent')
        for job in ('wake-parent', 'wake-child'):
            assert read(lib.dc_agent_execute(workers[0], job.encode(), config, b'', None))['status'] == 'completed'

        approved = []

        @Approve
        def approve_wake(_, tool, arguments):
            proposal = (tool, json.loads(arguments))
            approved.append(proposal)
            return int(proposal in ((b'send_child_message', wake_send),
                                    (b'interrupt_agent', {'agent_id': 'wake-child'})))

        receiver = 'agent-wake-child'
        later = 'leave the later message for a future turn'

        def mail_state(body):
            [entry] = [row for row in request('agents.messages', project='p')
                       if row['receiver'] == receiver and row['text'] == body]
            return entry['state']

        continue_job('wake-sender', 'wake-parent', 'send directed wake')
        execute(workers[1], 'wake-sender', approve_wake)
        assert results['wake-sender']['status'] == 'completed', results['wake-sender']
        [wake] = [job for job in request('agents.dispatchPending') if job['chat'] == receiver]
        assert wake['parent'] == 'wake-sender' and mail_state(wake_mail) == 'pending'
        request('chats.update', id=receiver, field='draft', value='keep the unsent child draft')
        request('agents.send', project='p', sender='agent-wake-parent', receiver=receiver,
                id='later-mail', text=later, target='next-turn')
        continue_job('wake-controller', 'wake-parent', 'interrupt directed wake')
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            sql.execute("UPDATE agent_jobs SET write_access=0 WHERE id IN (?,?)", (wake['id'], 'wake-controller'))
        reached_approval.clear()
        release_approval.clear()
        running = threading.Thread(target=execute, args=(workers[0], wake['id'], held_approval), daemon=True)
        threads.append(running)
        running.start()
        assert reached_approval.wait(8)
        running_job = jobs()[wake['id']]
        assert running_job['state'] == 'running' and running_job['generation'] > 0
        assert any(message['content'] == 'mail child seed' for message in wake_history if message['role'] == 'user')
        assert wake_mail in wake_history[-1]['content'] and later not in wake_history[-1]['content']
        assert mail_state(wake_mail) == 'consumed' and mail_state(later) == 'pending'
        execute(workers[1], 'wake-controller', approve_wake)
        assert results['wake-controller']['status'] == 'completed', results['wake-controller']
        assert approved == [(b'send_child_message', wake_send),
                            (b'interrupt_agent', {'agent_id': 'wake-child'})]
        stopped = jobs()[wake['id']]
        assert stopped['interruptPending'] and stopped['generation'] == running_job['generation']
        release_approval.set()
        running.join(8)
        assert not running.is_alive() and results[wake['id']]['status'] == 'cancelled'
        assert jobs()['wake-child']['state'] == 'succeeded' and jobs()[wake['id']]['state'] == 'cancelled'
        assert mail_state(wake_mail) == 'consumed' and mail_state(later) == 'pending'
        assert request('chats.metadata', id=receiver)['draft'] == 'keep the unsent child draft'
        with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
            [chat_state] = sql.execute("SELECT state FROM chats WHERE id=?", (receiver,)).fetchone()
        history = json.loads(chat_state)['messages']
        assert sum(wake_mail in (message.get('content') or '') for message in history) == 1
        before = len(calls)
        execute(workers[0], wake['id'], held_approval)
        assert results[wake['id']]['status'] == 'failed' and len(calls) == before
        assert not (workspace / 'must-remain-absent.txt').exists() and not errors
        print('PASS approved stable-ID interrupt stops an actual directed-mail wake with no late write or replay')

        request('agents.create', id='retry-parent', project='p', task='parent seed',
                model='m', revision=revision)
        request('agents.create', id='retry-child', project='p', task='interrupt original child',
                model='m', revision=revision, parent='retry-parent')
        assert read(lib.dc_agent_execute(workers[0], b'retry-parent', config, b'', None))['status'] == 'completed'
        execute(workers[0], 'retry-child', allow_parent)
        assert results['retry-child'] == dict(status='failed', text=rejected), results['retry-child']

        def no_foreground_retry(job_id):
            job = jobs()[job_id]
            chat = job['chat']
            with isolated_sqlite.connect(state / 'conversations.sqlite') as sql:
                [checkpoint] = sql.execute('SELECT state FROM chats WHERE id=?', (chat,)).fetchone()
            token = json.loads(checkpoint)['_dunlin_run']
            outcome = request('chat.outcomes', chat=chat)[-1]
            assert outcome['detail'] == rejected, outcome
            assert 'retryRun' not in outcome and not outcome['canContinue'], outcome
            history = read(lib.dc_messages(owner, chat.encode()))
            before = len(calls)
            blocked = read(lib.dc_retry_chat_turn_with_vault(
                owner, chat.encode(), config, token.encode(), None, b'', None))
            assert blocked['status'] == 'busy', blocked
            assert len(calls) == before and read(lib.dc_messages(owner, chat.encode())) == history
            assert jobs()[job_id] == job and job['state'] == 'failed'

        no_foreground_retry('retry-child')

        # Match pre-fix checkpoints by removing only the new source metadata.
        # Reopen from disk so the owner cannot rely on a worker delivery context.
        with connect_test_writer(state / 'conversations.sqlite') as sql:
            sql.execute("UPDATE chats SET state=json_remove(state,'$._dunlin_job_turn') "
                        "WHERE id='agent-stable-peer'")
        for worker in workers:
            lib.dc_close(worker)
        workers.clear()
        lib.dc_close(owner)
        owner = lib.dc_open(str(state).encode())
        assert owner
        no_foreground_retry('retry-child')
        no_foreground_retry('stable-peer')
        print('PASS failed collaboration roots and children cannot retry via the foreground owner, including legacy checkpoints after reopen')

        chat = jobs()['retry-child']['chat']
        before_job = jobs()['retry-child']
        failed = read(lib.dc_run_with_secret(owner, chat.encode(), config, human_retry.encode(), None, b''))
        assert failed['status'] == 'failed' and failed['retryRun'], failed
        feedback = request('chat.outcomes', chat=chat)[-1]
        assert feedback['canContinue'] and feedback['retryRun'] == failed['retryRun'], feedback
        history = read(lib.dc_messages(owner, chat.encode()))
        before = len(calls)
        resumed = read(lib.dc_retry_chat_turn_with_vault(
            owner, chat.encode(), config, failed['retryRun'].encode(), None, b'', None))
        assert resumed['status'] == 'completed' and len(calls) == before + 1, resumed
        updated = read(lib.dc_messages(owner, chat.encode()))
        assert updated[:-1] == history and updated[-1]['content'] == 'owned completion'
        assert jobs()['retry-child'] == before_job
        print('PASS an explicit human turn can still retry in a chat with a settled collaboration job')


    finally:
        release_approval.set()
        release_network.set()
        for t in threads:
            t.join(15)
        for worker in workers:
            lib.dc_close(worker)
        lib.dc_close(owner)
        peer.shutdown()
