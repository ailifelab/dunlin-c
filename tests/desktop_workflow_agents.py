#!/usr/bin/env python3
"""Exercise approved C Agent scheduling through the fixed DSH Workflow process."""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
from socketserver import ThreadingMixIn
import subprocess
import sys
import tempfile
import threading
import traceback

from desktop_skill_draft_management import SDK, wire

sdk = SDK(sys.argv[1])
assets, node = (Path(arg).resolve() for arg in sys.argv[2:4])
P, S = C.c_void_p, C.c_char_p
EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)
CANCEL = C.CFUNCTYPE(C.c_int, P)
LOAD = C.CFUNCTYPE(C.c_int, P, S, C.POINTER(P))
SAVE = C.CFUNCTYPE(C.c_int, P, S, S)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', EVENT), ('approve', APPROVE), ('cancelled', CANCEL)]

class Vault(C.Structure):
    _fields_ = [('user', P), ('load', LOAD), ('save', SAVE)]

sdk.lib.dc_agent_execute.argtypes = [P, S, S, S, C.POINTER(Hooks)]
sdk.lib.dc_agent_execute.restype = P
sdk.lib.dc_agent_execute_with_vault.argtypes = [*sdk.lib.dc_agent_execute.argtypes, C.POINTER(Vault)]
sdk.lib.dc_agent_execute_with_vault.restype = P
sdk.lib.dc_open_agent_worker.argtypes = [P]
sdk.lib.dc_open_agent_worker.restype = P
allocator = C.CDLL(None)
allocator.strdup.argtypes, allocator.strdup.restype = [S], P
fixture_key = b'workflow-owned-loopback-fixture'
schema = {
    'type': 'object',
    'properties': {
        'count': {'type': 'integer', 'enum': [1, 2]},
        'items': {'type': 'array', 'items': {'oneOf': [{'type': 'string'}, {'type': 'null'}]}},
        'ok': {'type': 'boolean', 'const': True},
    },
    'required': ['count', 'items', 'ok'],
    'additionalProperties': False,
}
structured = dict(count=2, items=['one', None], ok=True)
scripts = {
    'success': "phase('Collect'); log('start'); return await parallel([() => agent('write fixture'), () => agent(args.next)])",
    'partial': "return await parallel([() => agent('one'), () => agent('failed')])",
    'deny-child': "try { await agent('denied fixture'); } catch { return 'denied'; }",
    'deny-effect': "return await agent('write fixture')",
    'deny-outer': "return await agent('never permitted')",
    'override': "try { await agent('never permitted', {model:'other'}); } catch { return 'refused'; }",
    'background': "return await agent('background child')",
    'background-cancel': "return await agent('never permitted')",
    'background-model-cancel': "return await agent('never permitted')",
    'background-crash': "return await agent('background crash child')",
    'background-unpublished': "return await agent('never permitted')",
    'background-live-cancel': "return await agent('never permitted')",
    'background-readonly': "return await agent('check inherited policy')",
    'background-stale': "return await agent('never permitted')",
    'bad-meta': "return await agent('never permitted')",
    'cancel': "return await agent('never permitted')",
    'timeout': "await agent('write fixture'); return await new Promise(() => {})",
    'budget': "const all = []; for (let i=0; i<8; i++) all.push(await agent('count '+i)); try { await agent('never permitted'); } catch { return all; }",
    'structured': "return await parallel(['structured retry child', 'structured prose child', 'structured terminal child'].map(prompt => () => agent(prompt, {schema:args.schema})))",
    'invalid-schema': "try { await agent('never permitted',{schema:{type:'object',minProperties:1}}); } catch { return 'schema refused'; }",
    'routes': "return await parallel([() => agent('select model', {model:'local-other'}), () => agent('select provider', {provider:'remote-router'}), () => agent('select both', {provider:'remote',model:'remote-other'}), () => agent('same route')])",
    'ambiguous-route': "try { await agent('never permitted',{model:'duplicate-wire'}); } catch { return 'refused'; }",
    'deny-route': "try { await agent('never permitted',{provider:'remote-router'}); } catch { return 'refused'; }",
    'changed-route': "try { await agent('never permitted',{provider:'remote-router'}); } catch { return 'refused'; }",
    'missing-key': "return await agent('never permitted',{provider:'missing'})",
    'changed-in-vault': "return await agent('never permitted',{provider:'remote-router'})",
    'route-without-vault': "return await agent('never permitted',{provider:'remote-router'})",
    'independent-route': "return await agent('select independent model',{model:'standalone-other'})",
}
structured_catalog = {}
child_counts = []
requests, projections, approvals, events, progress, errors = [], {}, [], [], [], []
lookups = []
notices = []
origin = None
scenario = None
cancel = False
job_reference = None
handoff_checked = False
active_anchor = None


@EVENT
def event(_, name, payload):
    global origin, handoff_checked
    name = name.decode()
    events.append(name)
    if name == 'agent.children':
        child_counts.append(json.loads(payload))
    if name == 'agent.approval':
        origin = json.loads(payload)
    if name == 'agent.workflow.progress':
        progress.extend(json.loads(payload)['events'])
    if name == 'tool.post_execute' and scenario == 'background':
        try:
            rows = sdk.get(writer, 'agents.list')
            anchor = next(j for j in rows if j['parent']=='background')
            assert anchor['state']=='queued' and anchor['native']
            assert anchor['id'] not in {j['id'] for j in sdk.get(writer,'agents.nativePending')}
            handoff_checked = True
        except Exception:
            errors.append(traceback.format_exc())

def change_route():
    snapshot = sdk.get(writer, 'config.list')
    target = next(m for m in snapshot['models'] if m['id']=='remote-same')
    target['maxOutput'] = 128 if target['maxOutput']==256 else 256
    sdk.get(writer, 'config.save', **snapshot)

@APPROVE
def approve(_, name, payload):
    global cancel
    name, args = name.decode(), json.loads(payload)
    approvals.append((name, args, origin))
    if sys.platform == 'darwin':
        # 夹具只允许预先列出的固定脚本、子任务和两次明确的本地写入。
        if name == 'workflow':
            allowed = (args.get('script') == scripts.get(scenario) and scenario in scripts and
                       bool(args.get('run_in_background')) == scenario.startswith('background'))
        elif name == 'delegate_agent':
            task = args.get('task')
            allowed = args.get('context') == 'fresh' and (
                task in ('two', 'write fixture', 'one', 'failed', 'denied fixture', 'never permitted',
                         'background child', 'background crash child', 'check inherited policy',
                         'structured retry child', 'structured prose child', 'structured terminal child',
                         'select model', 'select provider', 'select both', 'same route', 'select independent model')
                or task in {'count '+str(n) for n in range(8)})
        elif name == 'write_file':
            allowed = ((scenario in ('success', 'timeout', 'deny-effect') and args ==
                        dict(path='workflow.txt', text='approved fixture effect', expected_sha256='new')) or
                       (scenario == 'background-crash' and args ==
                        dict(path='background-crash.txt', text='settled before interruption', expected_sha256='new')))
        else:
            allowed = (scenario == 'ask-workflow-cancel' and name == 'job_cancel' and
                       job_reference and args == {'job_id': job_reference})
        if not allowed:
            errors.append('unexpected approval '+name)
            return 0
    if scenario == 'cancel' and name == 'delegate_agent':
        cancel = True
    if scenario == 'changed-route' and name == 'delegate_agent':
        try:
            change_route()
        except Exception:
            errors.append(traceback.format_exc())
            return 0
    if scenario == 'cancel-active-anchor' and name == 'delegate_agent':
        try:
            sdk.get(writer,'agents.cancel',id=active_anchor)
        except Exception:
            errors.append(traceback.format_exc())
            return 0
    return int((scenario, name) not in {
        ('deny-outer', 'workflow'), ('deny-child', 'delegate_agent'), ('deny-effect', 'write_file'),
        ('deny-route', 'delegate_agent'),
    })


@CANCEL
def cancelled(_):
    return int(cancel)


hooks = Hooks(None, event, approve, cancelled)

@LOAD
def load(_, reference, value):
    lookups.append(reference.decode())
    if scenario == 'changed-in-vault':
        try:
            change_route()
        except Exception:
            errors.append(traceback.format_exc())
            return 0
    value[0] = allocator.strdup(fixture_key) if reference == b'credential-remote' else None
    return 1

@SAVE
def save(*_):
    errors.append('unexpected vault write')
    return 0

vault = Vault(None, load, save)


def tool(name, args):
    return dict(role='assistant', content=None, tool_calls=[dict(id='owned-'+name, type='function',
        function=dict(name=name, arguments=json.dumps(args)))])


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            requests.append(request)
            messages = request['messages']
            last = messages[-1]
            content = last.get('content')
            if last['role']=='user' and content and '[后台 Workflow · ' in content:
                notices.append(content)
            if last['role']=='user' and content:
                content = content.split('\n\n[项目协作消息 · ',1)[0]
            names = {t['function']['name'] for t in request.get('tools', [])}
            first_user = next(m['content'] for m in reversed(messages) if m['role']=='user')
            first_user = first_user.split('\n\n[项目协作消息 · ',1)[0]
            if first_user=='check inherited policy':
                assert 'read_file' in names and 'write_file' not in names, names
            selected = {
                'select model': ('/local/v1/chat/completions','workflow-local-other',False),
                'select provider': ('/remote/v1/chat/completions','workflow-fixture',True),
                'select both': ('/remote/v1/chat/completions','workflow-remote-other',True),
                'select independent model': ('/independent/v1/chat/completions','workflow-standalone-other',False),
            }
            path, model_name, authenticated = selected.get(first_user, ('/local/v1/chat/completions','workflow-fixture',False))
            assert self.path == path and request['model'] == model_name, (self.path, request['model'], first_user)
            header = self.headers.get('Authorization')
            assert header == ('Bearer '+fixture_key.decode() if authenticated else None), 'Unexpected credential routing'
            structured_child = first_user.startswith('structured ') and first_user.endswith(' child')
            correcting = last['role'] == 'tool' and last.get('tool_call_id') == 'owned-structured_output'
            if correcting and sys.platform=='darwin':
                assert last['content'].startswith('Invalid arguments.') and 'This tool did not run.' in last['content']
                assert names == structured_catalog[first_user], names
            elif correcting:
                assert names == {'structured_output'}, names
            else:
                assert ('workflow' in names) == (not scenario.startswith('disabled')), names
            assert ('structured_output' in names) == structured_child
            if structured_child:
                if not correcting:
                    structured_catalog[first_user] = names
                step = next(t['function'] for t in request['tools'] if t['function']['name']=='structured_output')
                assert step['parameters'] == schema
                instruction = 'corrected arguments' if correcting and sys.platform!='darwin' else 'Only a successful call to that tool'
                assert any(instruction in m.get('content','') for m in messages if m['role']=='system')
            if last['role'] == 'user' and content in scripts:
                args = dict(script=scripts[content], meta=dict(name='fixture-flow', description='fixture'))
                if content == 'success':
                    args['meta']['phases'] = [dict(title='Collect')]
                    args['args'] = dict(next='two')
                elif content.startswith('background'):
                    args['run_in_background'] = True
                elif content == 'bad-meta':
                    args['meta']['phases'] = None
                elif content == 'structured':
                    args['args'] = dict(schema=schema)
                message = tool('workflow', args)
            elif last['role'] == 'user' and content == 'structured retry child':
                message = tool('structured_output', dict(structured, count="2"))
            elif last['role'] == 'user' and content == 'structured prose child':
                message = dict(role='assistant', content='{"recorded":true}')
            elif correcting:
                assert 'must match' in content, content
                message = tool('structured_output', structured)
                message['tool_calls'][0]['id'] = 'structured-corrected'
            elif last['role'] == 'user' and content == 'structured terminal child':
                message = tool('structured_output', structured)
                message['tool_calls'] += tool('write_file', dict(path='after-structured.txt', text='must stay absent',
                    expected_sha256='new'))['tool_calls']
            elif last['role'] == 'user' and content == 'write fixture':
                message = tool('write_file', dict(path='workflow.txt', text='approved fixture effect',
                                                   expected_sha256='new'))
            elif last['role'] == 'user' and content == 'background crash child':
                message = tool('write_file', dict(path='background-crash.txt', text='settled before interruption',
                                                   expected_sha256='new'))
            elif last['role']=='user' and content in ('ask-workflow-status','ask-workflow-output',
                    'ask-workflow-list','ask-workflow-cancel'):
                selected = {'ask-workflow-status':'job_status','ask-workflow-output':'job_output',
                    'ask-workflow-list':'job_list','ask-workflow-cancel':'job_cancel'}[content]
                message = tool(selected, {} if selected=='job_list' else {'job_id':job_reference})
            elif last['role'] == 'user' and content == 'failed':
                self.send_error(400, 'owned model rejection')
                return
            else:
                if last['role'] == 'tool' and (last['tool_call_id'] == 'owned-workflow' or
                        last['tool_call_id'].startswith('owned-job_')):
                    projections[scenario] = content
                message = dict(role='assistant', content='reply '+content if last['role']=='user' else 'turn settled')
            response = wire(dict(choices=[dict(index=0, message=message,
                                                finish_reason='tool_calls' if 'tool_calls' in message else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(response)))
            self.end_headers()
            self.wfile.write(response)
        except Exception:
            errors.append(traceback.format_exc())
            self.send_error(500)

# 离线模型回调只在当前进程有效，重新执行时需由同一夹具注册。
peer_mode = sys.platform == 'darwin' and hasattr(sdk.lib, 'set_swarm_peer_v3')


def interrupt_owner(mode, anchor):
    command = [sys.executable, '-B']
    if peer_mode:
        command += [str(Path(__file__).with_name('swarm_fixture.py')), str(Path(sys.argv[1]).parent), __file__]
    else:
        command += [__file__, sys.argv[1]]
    return subprocess.run(command + sys.argv[2:4] + [mode, str(state), anchor], timeout=20)


if len(sys.argv)>4 and sys.argv[4] in ('--crash-run','--crash-submit'):
    crash_state, crash_anchor = sys.argv[5:7]
    if sys.platform == 'darwin':
        scenario = 'background-crash' if sys.argv[4] == '--crash-run' else 'background-unpublished'
    if peer_mode:
        # 离线夹具仅登记处理器，不监听端口。
        peer_server = http.server.HTTPServer(('127.0.0.1', 0), Model)
    writer = sdk.lib.dc_open(os.fsencode(crash_state))
    assert writer
    sdk.get(writer,'extensions.assets',path=str(assets))
    sdk.get(writer,'compat.enable',node=str(node))
    config = sdk.get(writer,'config.model',id='local',revision=sdk.get(writer,'config.list')['revision'])
    config.update(stream=False, desktop_file_profile='dsh-rc3', desktop_tools='ask')
    if sys.platform == 'darwin' and sys.argv[4]=='--crash-run':
        # 模拟重启后的普通入口。文件范围必须来自原始已批准的提交。
        config.pop('desktop_file_profile')
    @EVENT
    def crash_after_child(_,name,payload):
        if sys.platform == 'darwin' and name==b'agent.approval':
            event(None,name,payload)
        if sys.argv[4]=='--crash-submit' and name==b'tool.post_execute':
            if peer_mode and (errors or len(requests) != 1):
                os._exit(93)
            os._exit(92)
        if name==b'agent.workflow.progress' and any(item['type']=='agent-end' and
                item['info']['outcome']=='completed' for item in json.loads(payload)['events']):
            if sys.platform == 'darwin':
                if errors or [a[0] for a in approvals] != ['delegate_agent','write_file']:
                    os._exit(95)
                if approvals[0][2]['job'] != crash_anchor or approvals[1][2]['job'] == crash_anchor:
                    os._exit(96)
            if peer_mode and (errors or not requests):
                os._exit(94)
            os._exit(91)
    crash_hooks=Hooks(None,crash_after_child,approve,cancelled)
    sdk.take(sdk.lib.dc_agent_execute(writer,crash_anchor.encode(),wire(config),b'',C.byref(crash_hooks)))
    raise AssertionError('Workflow worker did not reach the simulated owner interruption')


class ThreadingHTTPServer(ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with ThreadingHTTPServer(('127.0.0.1', 0), Model) as model, tempfile.TemporaryDirectory(
        prefix='workflow-agents-', dir=os.environ.get('TMPDIR')) as directory:
    thread = threading.Thread(target=model.serve_forever, daemon=True)
    thread.start()
    root = Path(directory)
    state, work = root/'state', root/'project'
    state.mkdir(mode=0o700)
    glibc_deb = os.environ.get('DUNLIN_TEST_GLIBC_DEB')
    if glibc_deb:
        runtime = state/'Compatibility'/'dsh'
        runtime.parent.mkdir(mode=0o700)
        runtime.mkdir(mode=0o700)
        archive = runtime/Path(glibc_deb).name
        shutil.copyfile(glibc_deb, str(archive))
        archive.chmod(0o600)
    work.mkdir()
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db

    def get(op, **fields):
        return sdk.get(db, op, **fields)

    def run(name, timeout=None, with_vault=False, root_model='local', task=None, chat='', policy='ask'):
        global scenario, cancel
        scenario, cancel = name, False
        approvals.clear()
        events.clear()
        child_counts.clear()
        progress.clear()
        requests.clear()
        lookups.clear()
        revision = get('config.list')['revision']
        get('agents.create', id=name, project='owned', model=root_model, task=task or name, revision=revision, chat=chat)
        config = get('config.model', id=root_model, revision=revision)
        config.update(stream=False, desktop_file_profile='dsh-rc3', desktop_tools=policy)
        if timeout:
            config['tool_timeout_ms'] = timeout
        params = (db, name.encode(), wire(config), b'', C.byref(hooks))
        raw = sdk.lib.dc_agent_execute_with_vault(*params, C.byref(vault)) if with_vault else sdk.lib.dc_agent_execute(*params)
        outcome = sdk.take(raw)
        assert not errors, errors
        assert not list((state/'Compatibility'/'dsh').glob('workflow.*'))
        return outcome

    def jobs(name):
        return [j for j in get('agents.list') if j.get('parent') == name]

    try:
        get('extensions.assets', path=str(assets))
        providers = [dict(id=group,name=group,routeID=group+'-router',
            endpoint=f'http://127.0.0.1:{model.server_port}/{group}/v1',protocolName='chat',
            authentication='none' if group=='local' else 'bearer',credentialID='credential-'+group)
            for group in ('local','remote','missing')]
        groups = {row['id']:row for row in providers}
        models = []
        for group, profile, wire_model in (
            ('local','local','workflow-fixture'), ('local','local-other','workflow-local-other'),
            ('local','dupe-one','duplicate-wire'), ('local','dupe-two','duplicate-wire'),
            ('remote','remote-same','workflow-fixture'), ('remote','remote-other','workflow-remote-other'),
            ('missing','missing-same','workflow-fixture'),
        ):
            models.append(dict({k:groups[group][k] for k in ('endpoint','protocolName','authentication','credentialID')},
                id=profile,name=profile,providerID=group,model=wire_model,maxOutput=256))
        for profile, group, wire_model in (
            ('standalone','local','workflow-fixture'), ('standalone-other','independent','workflow-standalone-other'),
        ):
            models.append(dict(id=profile,name=profile,model=wire_model,protocolName='chat',maxOutput=256,
                authentication='none',endpoint=f'http://127.0.0.1:{model.server_port}/{group}/v1'))
        revision = get('config.save', revision=0, providers=providers, models=models)['revision']
        get('projects.create', id='owned', name='Owned', path=str(work), instructions='',
            model='local', policy='ask', context=[])
        assert run('disabled')['status'] == 'completed' and not approvals and not jobs('disabled')
        assert get('compat.enable', node=str(node))['state'] == 'ready'
        get('extensions.assets', path=str(root/'absent-assets'))
        assert run('disabled-missing-assets')['status'] == 'completed' and not approvals
        get('extensions.assets', path=str(assets))

        outcome = run('success')
        assert outcome['status'] == 'completed', (outcome, approvals, projections, events)
        result = json.loads(projections['success'])
        assert result['stopReason'] == 'completed' and result['value'] == ['turn settled', 'reply two'], result
        assert result['agentsStarted'] == 2
        children = {j['id']:j for j in jobs('success')}
        assert set(result['children']) == set(children) and len(children)==2, (result, children)
        assert approvals[0][0] == 'workflow' and approvals[0][2]['job'] == 'success'
        assert [item[0] for item in approvals] == ['workflow','delegate_agent','write_file','delegate_agent'], approvals
        assert approvals[1][1] == {'task':'write fixture','context':'fresh'} and approvals[1][2]['job']=='success'
        assert approvals[2][2]['job'] in children and approvals[2][2]['chat']==children[approvals[2][2]['job']]['chat']
        assert (work/'workflow.txt').read_text() == 'approved fixture effect'
        assert 'agent.child.progress' in events
        assert any(x['running']==1 for x in child_counts)
        assert child_counts[-1]['succeeded']==2 and sum(child_counts[-1].values())==2,child_counts
        assert any(p == {'type':'phase','title':'Collect'} for p in progress), progress
        assert [p['info']['outcome'] for p in progress if p['type']=='agent-end'] == ['completed','completed']
        rows = [(g['tool'], g['status']) for g in reversed(get('grants.list', chat='agent-success'))]
        assert rows == [('workflow','expired'),('delegate_agent','expired'),('delegate_agent','expired')], rows
        (work/'workflow.txt').unlink()
        print('PASS fixed foreground guest, native child model routing, sources, grants, progress, file effect and order', flush=True)

        outcome = run('partial')
        assert outcome['status'] == 'completed', outcome
        result = json.loads(projections['partial'])
        assert result['value'] == ['reply one', None], (result, jobs('partial'))
        assert {j['state'] for j in jobs('partial')} == {'succeeded','failed'}

        for name in ('deny-child','override','bad-meta','deny-outer','cancel'):
            outcome = run(name)
            assert not jobs(name) and len(requests)<=2, (name, outcome, jobs(name), requests)
            if name in ('deny-child','override'):
                assert json.loads(projections[name])['value'] == ('denied' if name=='deny-child' else 'refused')
            if name=='bad-meta':
                assert not approvals, approvals
        run('deny-effect')
        assert [x[0] for x in approvals] == ['workflow','delegate_agent','write_file']
        assert not (work/'workflow.txt').exists() and len(jobs('deny-effect'))==1
        print('PASS partial failure, denied outer, denied child, denied effect, unsupported overrides, invalid input and cancellation', flush=True)

        outcome = run('structured')
        result = json.loads(projections['structured'])
        assert outcome['status'] == 'completed' and result['value'] == [structured, None, structured], (outcome, result)
        assert {j['state'] for j in jobs('structured')} == {'succeeded','failed'}
        assert [a[0] for a in approvals] == ['workflow']+['delegate_agent']*3, approvals
        assert all(a[1]['schema'] == schema and a[2]['job'] == 'structured' for a in approvals[1:])
        assert len(requests) == 6 and not (work/'after-structured.txt').exists()
        final_chat = next(j['chat'] for j in jobs('structured') if j['id']==result['children'][2])
        records = {r['name']:r for r in get('tools.list', chat=final_chat)['items']}
        assert records['write_file']['stage'] == 'not_executed', records
        receipt = get('tools.detail', chat=final_chat, id=records['structured_output']['id'])
        assert receipt['outcome'] == 'completed' and json.loads(receipt['result']) == {'recorded': True}, receipt
        assert json.loads(receipt['arguments']) == structured
        assert run('invalid-schema')['status'] == 'completed' and not jobs('invalid-schema')
        assert json.loads(projections['invalid-schema'])['value'] == 'schema refused'
        print('PASS exact child-only structured schema, argument correction, committed result, prose rejection and terminal batch order', flush=True)

        writer = sdk.lib.dc_open_agent_worker(db)
        assert writer
        try:
            outcome = run('routes', with_vault=True)
            results = json.loads(projections['routes'])
            assert outcome['status']=='completed' and results['value']==[
                'reply select model','reply select provider','reply select both','reply same route'], results
            route_jobs = {j['id']:j for j in jobs('routes')}
            assert [route_jobs[j]['model'] for j in results['children']] == ['local-other','remote-same','remote-other','local']
            assert lookups == ['credential-remote','credential-remote'], lookups
            assert [(a[1].get('provider'),a[1].get('profile'),a[1].get('model')) for a in approvals[1:]] == [
                ('local','local-other','workflow-local-other'), ('remote','remote-same','workflow-fixture'),
                ('remote','remote-other','workflow-remote-other'), (None,None,None)], approvals
            for name in ('ambiguous-route','deny-route','changed-route'):
                assert run(name,with_vault=True)['status']=='completed'
                assert json.loads(projections[name])['value']=='refused'
                assert not jobs(name) and not lookups and len(requests)==2, (name,jobs(name),lookups)
            assert run('missing-key',with_vault=True)['status']=='completed'
            assert json.loads(projections['missing-key'])['value'] is None
            assert lookups==['credential-missing'] and len(requests)==2
            assert run('changed-in-vault',with_vault=True)['status']=='completed'
            assert json.loads(projections['changed-in-vault'])['value'] is None
            assert lookups==['credential-remote'] and len(requests)==2
            assert run('route-without-vault')['status']=='completed'
            assert json.loads(projections['route-without-vault'])['value'] is None and not lookups and len(requests)==2
            assert run('independent-route',root_model='standalone')['status']=='completed'
            assert json.loads(projections['independent-route'])['value']=='reply select independent model'
            assert jobs('independent-route')[0]['model']=='standalone-other' and not lookups
            assert all(fixture_key not in f.read_bytes() for f in state.rglob('*') if not f.is_symlink() and f.is_file())
        finally:
            sdk.lib.dc_close(writer)
        print('PASS scoped inherited and overridden routes, exact approvals, native vault isolation, ambiguity, stale route and missing key', flush=True)

        outcome = run('budget')
        result = json.loads(projections['budget'])
        assert outcome['status']=='completed' and len(result['value'])==8 and len(jobs('budget'))==8
        assert sum(a[0]=='delegate_agent' for a in approvals)==8
        outcome = run('timeout', timeout=1200)
        assert outcome['status']=='unknown', (outcome, projections, approvals, events)
        assert len(jobs('timeout'))==1 and jobs('timeout')[0]['state']=='succeeded'
        assert (work/'workflow.txt').read_text() == 'approved fixture effect'
        assert 'tool.outcome_unknown' in events
        assert get('compat.disable')['state'] == 'off'
        sdk.lib.dc_close(db)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        before = len(requests)
        config = get('config.model', id='local', revision=get('config.list')['revision'])
        config.update(stream=False, desktop_file_profile='dsh-rc3', desktop_tools='ask')
        again = sdk.take(sdk.lib.dc_agent_execute(db,b'timeout',wire(config),b'',C.byref(hooks)))
        assert again['status']=='failed' and len(requests)==before, (again, requests)
        assert (work/'workflow.txt').read_text() == 'approved fixture effect'
        assert run('disabled-again')['status'] == 'completed' and not approvals and not jobs('disabled-again')
        print('PASS eight-child shared cap and timeout preserves settled child without parent replay', flush=True)

        get('extensions.assets',path=str(assets))
        get('compat.enable',node=str(node))
        writer = sdk.lib.dc_open_agent_worker(db)
        assert writer
        assert run('background')['status']=='completed' and handoff_checked
        accepted = json.loads(projections['background'])
        assert accepted['kind']=='background' and len(accepted['jobId'])==64
        pending, = jobs('background')
        assert pending['state']=='queued' and pending['native'] and len(requests)==2
        sdk.lib.dc_close(writer)
        sdk.lib.dc_close(db)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        assert not get('agents.nativePending')
        get('extensions.assets',path=str(assets))
        get('compat.enable',node=str(node))
        assert pending['id'] in {j['id'] for j in get('agents.nativePending')}
        before = len(requests)
        config = get('config.model',id='local',revision=get('config.list')['revision'])
        config.update(stream=False, desktop_file_profile='dsh-rc3', desktop_tools='ask')
        work_done = sdk.take(sdk.lib.dc_agent_execute(db,pending['id'].encode(),wire(config),b'',C.byref(hooks)))
        assert work_done['status']=='completed' and len(requests)==before+1,(work_done,requests,errors)
        assert json.loads(work_done['text'])['value']=='reply background child' and not errors
        assert pending['id'] not in {j['id'] for j in get('agents.nativePending')}
        job_reference = accepted['jobId']
        notice, = [j for j in get('agents.nativePending') if j['chat']=='agent-background']
        assert notice['id'].startswith('mail-wake-')
        scenario = 'background-notice'
        before = len(notices)
        notice_done = sdk.take(sdk.lib.dc_agent_execute(db,notice['id'].encode(),wire(config),b'',C.byref(hooks)))
        assert notice_done['status']=='completed' and len(notices)==before+1,(notice_done,notices,errors)
        assert job_reference in notices[-1] and 'reply background child' in notices[-1]
        get('agents.dispatchPending')
        assert not [j for j in get('agents.nativePending') if j['chat']=='agent-background']
        for tool_name in ('status','output','list'):
            key = 'ask-workflow-'+tool_name
            assert run(key,chat='agent-background')['status']=='completed'
            observed = json.loads(projections[key])
            if tool_name=='status':
                assert observed['state']=='completed' and observed['job_id']==job_reference
            if tool_name=='output':
                assert json.loads(observed['output'])['value']=='reply background child'
            if tool_name=='list':
                assert any(j['job_id']==job_reference for j in observed['jobs'])
        assert run('foreign-workflow-status',task='ask-workflow-status')['status']=='completed'
        assert 'unavailable in this conversation' in projections['foreign-workflow-status']
        print('PASS detached acceptance, precommit dispatch gate, reopening of queued work, one owner notice, and scoped job status, output and list', flush=True)

        assert run('background-cancel')['status']=='completed'
        cancelled_job, = jobs('background-cancel')
        get('agents.cancel',id=cancelled_job['id'])
        assert jobs('background-cancel')[0]['state']=='cancelled'
        assert run('background-model-cancel')['status']=='completed'
        job_reference = json.loads(projections['background-model-cancel'])['jobId']
        assert run('ask-workflow-cancel',chat='agent-background-model-cancel')['status']=='completed'
        receipt, = get('tools.list',chat='agent-background-model-cancel',query='job_cancel')['items']
        assert json.loads(receipt['result'])['state']=='cancelled'

        assert run('background-live-cancel')['status']=='completed'
        anchor, = jobs('background-live-cancel')
        active_anchor = anchor['id']
        writer = sdk.lib.dc_open_agent_worker(db)
        scenario = 'cancel-active-anchor'
        before = len(requests)
        live_cancel = sdk.take(sdk.lib.dc_agent_execute(db,active_anchor.encode(),wire(config),b'',C.byref(hooks)))
        sdk.lib.dc_close(writer)
        assert live_cancel['status']=='cancelled' and len(requests)==before and not errors, (live_cancel,errors)

        assert run('background-readonly',policy='readOnly')['status']=='completed'
        readonly, = jobs('background-readonly')
        before = len(requests)
        checked = sdk.take(sdk.lib.dc_agent_execute(db,readonly['id'].encode(),wire(config),b'',C.byref(hooks)))
        assert checked['status']=='completed' and len(requests)==before+1 and not errors, (checked,errors)
        assert json.loads(checked['text'])['value']=='reply check inherited policy'

        assert run('background-stale')['status']=='completed'
        stale, = jobs('background-stale')
        snapshot = get('config.list')
        snapshot['models'][1]['maxOutput'] = 128
        get('config.save',**snapshot)
        before = len(requests)
        stale_result = sdk.take(sdk.lib.dc_agent_execute(db,stale['id'].encode(),wire(config),b'',C.byref(hooks)))
        assert stale_result['status']=='denied' and len(requests)==before, stale_result
        print('PASS detached run uses the approved read-only policy and refuses a changed registry snapshot', flush=True)

        assert run('background-crash')['status']=='completed'
        crash, = jobs('background-crash')
        crash_reference = json.loads(projections['background-crash'])['jobId']
        sdk.lib.dc_close(db)
        db = None
        attempt = interrupt_owner('--crash-run', crash['id'])
        assert attempt.returncode==91,(attempt.returncode,requests,errors)
        assert (work/'background-crash.txt').read_text()=='settled before interruption'
        if sys.platform == 'darwin':
            effect = work/'background-crash.txt'
            fingerprint = effect.stat()
            effect_digest = hashlib.sha256(effect.read_bytes()).hexdigest()
            assert len(list((state/'Compatibility'/'dsh').glob('workflow.*')))==1
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        assert jobs('background-crash')[0]['state']=='interrupted'
        get('extensions.assets',path=str(assets))
        get('compat.enable',node=str(node))
        assert crash['id'] not in {j['id'] for j in get('agents.nativePending')}
        before = len(requests)
        retry = sdk.take(sdk.lib.dc_agent_execute(db,crash['id'].encode(),wire(config),b'',C.byref(hooks)))
        assert retry['status']=='failed' and len(requests)==before
        if sys.platform == 'darwin':
            for reopened in (1,2):
                if reopened==2:
                    sdk.lib.dc_close(db)
                    db = sdk.lib.dc_open(os.fsencode(state))
                    assert db
                    get('extensions.assets',path=str(assets))
                    assert get('compat.enable',node=str(node))['state']=='ready'
                parent, = jobs('background-crash')
                child, = jobs(crash['id'])
                assert parent['id']==crash['id'] and parent['state']=='interrupted'
                assert child['state']=='succeeded' and child['task']=='background crash child',child
                for action in ('agents.nativePending','agents.dispatchPending'):
                    assert not any(j['id'] in (crash['id'],child['id']) or j['parent']==crash['id']
                                   for j in get(action)),action
                for item in (parent,child):
                    retry = sdk.take(sdk.lib.dc_agent_execute(db,item['id'].encode(),wire(config),b'',C.byref(hooks)))
                    assert retry['status']=='failed' and len(requests)==before,retry
                receipt, = get('tools.list',chat=child['chat'])['items']
                detail = get('tools.detail',chat=child['chat'],id=receipt['id'])
                assert detail['stage']=='committed' and detail['outcome']=='completed',detail
                assert detail['name']=='write_file' and not detail['unknownEffect'] and detail['grantID']>0
                result = json.loads(detail['result'])
                assert result['status']=='written' and result['path']==effect.name and result['sha256']==effect_digest
                identity = (child['id'],receipt['id'],detail['grantID'],result['operation_id'])
                if reopened==1:
                    committed = identity
                assert committed==identity
                current = effect.stat()
                assert (current.st_ino,current.st_mtime_ns)==(fingerprint.st_ino,fingerprint.st_mtime_ns)
                assert hashlib.sha256(effect.read_bytes()).hexdigest()==effect_digest
                assert not list((state/'Compatibility'/'dsh').glob('workflow.*'))
                print('PASS exit=91 reopen=%d interrupted, one committed write sha256=%s, no replay, staging cleared'
                      % (reopened,effect_digest),flush=True)
        job_reference = crash_reference
        assert run('ask-crash-status',task='ask-workflow-status',chat='agent-background-crash')['status']=='completed'
        assert json.loads(projections['ask-crash-status'])['state']=='unknown'
        if sys.platform == 'darwin':
            print('PASS job_status=unknown after committed write',flush=True)

        scenario = 'background-unpublished'
        get('agents.create',id=scenario,project='owned',model='local',task=scenario,revision=get('config.list')['revision'])
        sdk.lib.dc_close(db)
        db = None
        before = len(requests)
        submission = interrupt_owner('--crash-submit', scenario)
        # 离线请求计数在退出前由子进程核对，网络模式仍由父进程核对。
        assert submission.returncode==92 and len(requests)==before+int(not peer_mode) and not errors
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        unpublished, = jobs('background-unpublished')
        assert unpublished['state']=='cancelled'
        get('extensions.assets',path=str(assets))
        get('compat.enable',node=str(node))
        assert not [j for j in get('agents.dispatchPending') if j['parent']=='background-unpublished' or
            j['chat']=='agent-background-unpublished']
        if sys.platform == 'darwin':
            for reopened in (1,2):
                if reopened==2:
                    sdk.lib.dc_close(db)
                    db = sdk.lib.dc_open(os.fsencode(state))
                    assert db
                    get('extensions.assets',path=str(assets))
                    assert get('compat.enable',node=str(node))['state']=='ready'
                same, = jobs('background-unpublished')
                assert same['id']==unpublished['id'] and same['state']=='cancelled' and not jobs(same['id'])
                for op in ('agents.dispatchPending','agents.nativePending'):
                    assert not [j for j in get(op) if j['id']==same['id'] or j['parent']=='background-unpublished']
                print('PASS exit=92 reopen=%d cancelled, no dispatch or native pending' % reopened,flush=True)
        print('PASS owner cancellation and forced owner interruption after a committed child effect do not replay work', flush=True)
    finally:
        if db:sdk.lib.dc_close(db)
        model.shutdown()
        thread.join()
