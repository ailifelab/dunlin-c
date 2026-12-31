#!/usr/bin/env python3
"""Desktop model route to the fixed PTC engine and actual project tool effects."""
import ctypes as C
from http.server import BaseHTTPRequestHandler, HTTPServer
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
from desktop_fixture_sqlite import isolated_sqlite

sdk = SDK(sys.argv[1])
assets, node = [str(Path(p).resolve()) for p in sys.argv[2:4]]
P, S = C.c_void_p, C.c_char_p
EVENT = C.CFUNCTYPE(None,P,S,S)
APPROVE = C.CFUNCTYPE(C.c_int,P,S,S)
CANCEL = C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure):
    _fields_ = [('user',P),('event',EVENT),('approve',APPROVE),('cancelled',CANCEL)]

class View(C.Structure):
    _fields_=[('status',C.c_int),('execution',S),('content',S),('failure',S),('contexts',P)]
class Stages(C.Structure):
    _fields_=[('user',P),('pre',P),('post',P),('final',P)]
class Results(C.Structure):
    _fields_=[('user',P),('project',P),('post',P),('final',P),('committed',P)]
class Pipeline(C.Structure):
    _fields_=[('binding',S),('admission',C.POINTER(Stages)),('results',C.POINTER(Results))]
REWRITE=C.CFUNCTYPE(C.c_int,P,S,S,P,C.POINTER(P),P,C.c_size_t)
PROJECT=C.CFUNCTYPE(C.c_int,P,S,S,C.POINTER(View),C.POINTER(P))
POST=C.CFUNCTYPE(C.c_int,P,S,S,C.POINTER(View),C.POINTER(P),C.POINTER(P))
COMMITTED=C.CFUNCTYPE(None,P,S,S,C.POINTER(View))
sdk.lib.dc_run_with_ptc_pipeline.argtypes=[P,S,S,S,C.POINTER(Hooks),S,C.POINTER(Pipeline)]
sdk.lib.dc_run_with_ptc_pipeline.restype=P
sdk.lib.json_tokener_parse.argtypes=[S]
sdk.lib.json_tokener_parse.restype=P
sdk.lib.json_object_to_json_string_ext.argtypes=[P,C.c_int]
sdk.lib.json_object_to_json_string_ext.restype=S
duplicate=C.CDLL(None).strdup
duplicate.argtypes=[S]
duplicate.restype=P

programs = {
    'ordinary': """
      let denied: string, invalid: string
      const source = await tools.read_file({path:'seed.txt'})
      try { await tools.read_file({path:'../outside'}) } catch (e) { invalid=e.status }
      try { await tools.write_file({path:'denied.txt',text:'deny me',expected_sha256:'new'}) }
      catch(e) { denied=e.status }
      await tools.write_file({path:'observed.txt',text:'committed nested file',expected_sha256:'new'})
      inspect('scope checked')
      return {read:source, denied, invalid, shell: typeof tools.shell, job: typeof tools.job_start}
    """,
    'readonly': "return [typeof tools.read_file, typeof tools.write_file]",
    'sole-readonly': "return [typeof tools.read_file, typeof tools.write_file]",
    'sole': "await tools.write_file({path:'only.txt',text:'PTC only write',expected_sha256:'new'}); return true",
    'sole-host-policy': """
      let bad
      try { await tools.write_file({path:'invalid.txt',text:'invalid',expected_sha256:'new'}) }
      catch(e) { bad=e.status }
      const value=await tools.write_file({path:'proposed.txt',text:'host rewrite',expected_sha256:'new'})
      return {bad,value}
    """,
    'sole-finalizer-error': """
      let failure=null, writeValue=null
      try {
        writeValue=await tools.write_file({path:'finalizer-effect.txt',text:'committed once',expected_sha256:'new'})
      } catch (error) {
        failure={status:error.status,message:error.message}
      }
      return {failure,writeValue,read:await tools.read_file({path:'finalizer-effect.txt'})}
    """,
    'sole-stop-after-receipt': """
      await tools.write_file({path:'stopped-first.txt',text:'settled before Stop',expected_sha256:'new'})
      await tools.write_file({path:'stopped-second.txt',text:'must not dispatch',expected_sha256:'new'})
      return true
    """,
    'sole-paired-reads': """
      const read=Promise.all([tools.read_file({path:'seed.txt'}),tools.read_file({path:'seed.txt'})])
      const write=tools.write_file({path:'paired-write.txt',text:'after paired reads',expected_sha256:'new'})
      const [first,second]=await read
      await write
      return [first.text,second.text]
    """,
    'sole-job': """
      let invalid: string, refused: string, declined: string
      try { await tools.job_status({job_id:'invalid'}) } catch (e) { invalid=e.status }
      try { await tools.job_start({command:'printf denied > job-denied.txt'}) } catch (e) { refused=e.status }
      const started = await tools.job_start({command:'printf nested',foreground_wait_ms:2500})
      const id = started.job_id
      try { await tools.job_cancel({job_id:id}) } catch (e) { declined=e.status }
      const live = await tools.job_start({command:'sleep 15; printf late > job-late.txt'})
      const cancelled = await tools.job_cancel({job_id:live.job_id})
      return {invalid,refused,declined,started,cancelled,
        status:await tools.job_status({job_id:id}),
        page:await tools.job_output({job_id:id,max_bytes:3}),
        list:await tools.job_list({limit:2})}
    """,
    'sole-job-foreign': """
      let status: string
      try { await tools.job_status({job_id:FOREIGN}) } catch(e) { status=e.status }
      return {status,list:await tools.job_list({}),start:typeof tools.job_start,cancel:typeof tools.job_cancel}
    """,
    'known-error': "enum Fixture { Completed }; return Fixture.Completed",
    'startup-timeout': "await tools.write_file({path:'expired-start.txt',text:'must not execute',expected_sha256:'new'})",
    'timeout': "await tools.write_file({path:'timeout.txt',text:'settled before timeout',expected_sha256:'new'}); for (;;) { await Promise.resolve() }",
    'budget-after-write': r"""
      await tools.write_file({path:'budget-before.txt',text:'settled before output budget',expected_sha256:'new'})
      inspect('prefix')
      try { inspect('\u0001'.repeat(150)) } catch {}
      try { await tools.write_file({path:'budget-after.txt',text:'must not execute',expected_sha256:'new'}) } catch {}
      return 'must not settle as success'
    """,
    'budget-error-after-write': r"""
      await tools.write_file({path:'budget-error.txt',text:'settled before failure',expected_sha256:'new'})
      inspect('prefix')
      throw new Error('\u0001'.repeat(300))
    """,
    'budget-slashes': "return '/'.repeat(300)",
    'crash': "await tools.write_file({path:'crash.txt',text:'committed before owner loss',expected_sha256:'new'}); return 'done'",
}
approvals, requests, results, errors = [], [], {}, []
scenario = None
stop_requested = False

@EVENT
def event(_,name,value):
    if sys.argv[4:5]==['--crash'] and name==b'ptc.tool.returned':
        os._exit(93)
@APPROVE
def approve(_,name,args):
    values=json.loads(args)
    approvals.append((name.decode(), values))
    if name == b'job_cancel':
        return int(sum(tool == 'job_cancel' for tool,_ in approvals) > 1)
    return int(values.get('path') != 'denied.txt' and not values.get('command','').startswith('printf denied'))
@CANCEL
def stop(_):
    return int(stop_requested)
hooks=Hooks(None,event,approve,stop)

def configure(db):
    sdk.get(db,'extensions.assets',path=assets)
    sdk.get(db,'compat.enable',node=node)

class Server(ThreadingMixIn,HTTPServer):
    daemon_threads=True

if sys.argv[4:5]==['--crash']:
    state, cfg = sys.argv[5:7]
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    configure(db)
    sdk.take(sdk.lib.dc_run(db,b'crash',cfg.encode(),b'crash',C.byref(hooks)))
    raise AssertionError('nested effect did not reach the interruption boundary')

class Model(BaseHTTPRequestHandler):
    def log_message(self,*_): pass

    def do_POST(self):
        try:
            request=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            requests.append(request)
            final=request['messages'][-1]
            offered={tool['function']['name']:tool['function'] for tool in request.get('tools',[])}
            if scenario=='disabled':
                assert 'run_code' not in offered
            else:
                description=offered['run_code']['description']
                definitions=json.loads(description.split('Frozen project SDK: ',1)[1])
                assert {'read_file','list_files'} <= {d['name'] for d in definitions}
                if scenario.startswith('sole'):
                    assert set(offered)=={'run_code'}, offered
                    assert 'shell' not in {d['name'] for d in definitions}
                else:
                    assert all(d==offered[d['name']] for d in definitions)
            prompt=final.get('content')
            if final['role']=='user' and prompt=='sole-direct':
                calls=[('read_file',dict(path='seed.txt')),
                       ('write_file',dict(path='direct.txt',text='must stay absent',expected_sha256='new')),
                       ('job_start',dict(command='printf direct > job-direct.txt'))]
                message=dict(role='assistant',content=None,tool_calls=[dict(id=f'forged-{index}',type='function',
                    function=dict(name=name,arguments=json.dumps(args))) for index,(name,args) in enumerate(calls)])
            elif final['role']=='user' and prompt in programs:
                code=programs[prompt]
                if prompt=='sole-job-foreign':
                    code=code.replace('FOREIGN',json.dumps(results['sole-job']['value']['started']['job_id']))
                message=dict(role='assistant',content=None,tool_calls=[dict(id='owned-program',type='function',
                    function=dict(name='run_code',arguments=json.dumps(dict(description='Owned fixture',code=code))))])
            else:
                if final['role']=='tool':
                    if scenario=='sole-direct' and sys.platform=='darwin':
                        results[scenario]=[m['content'] for m in request['messages'] if m['role']=='tool']
                    else:
                        results[scenario]=json.loads(prompt)
                message=dict(role='assistant',content='fixture complete')
            body=wire(dict(choices=[dict(index=0,message=message,
                finish_reason='tool_calls' if 'tool_calls' in message else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Length',str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception:
            errors.append(traceback.format_exc())
            self.send_error(500)

with Server(('127.0.0.1',0),Model) as server,tempfile.TemporaryDirectory(prefix='ptc-desktop-') as tmp:
    threading.Thread(target=server.serve_forever,daemon=True).start()
    root=Path(tmp)
    state,workspace=root/'state',root/'project'
    state.mkdir(mode=0o700)
    workspace.mkdir()
    if os.environ.get('DUNLIN_TEST_GLIBC_DEB'):
        compatibility=state/'Compatibility'
        compatibility.mkdir(mode=0o700)
        runtime=compatibility/'dsh'
        runtime.mkdir(mode=0o700)
        package=Path(os.environ['DUNLIN_TEST_GLIBC_DEB'])
        staged=runtime/package.name
        shutil.copyfile(str(package),str(staged))
        staged.chmod(0o600)
    (workspace/'seed.txt').write_text('input fixture')
    old_db=state/'conversations.sqlite'
    with isolated_sqlite.connect(old_db) as sql:
        sql.execute("""CREATE TABLE ptc_calls(chat TEXT NOT NULL,run TEXT NOT NULL,proposal INTEGER NOT NULL,
            outer_call TEXT NOT NULL,sequence INTEGER NOT NULL,id TEXT NOT NULL UNIQUE,name TEXT NOT NULL,
            arguments TEXT NOT NULL,status TEXT NOT NULL,result TEXT,grant_id INTEGER,
            PRIMARY KEY(chat,run,proposal,outer_call,sequence))""")
        sql.execute("""INSERT INTO ptc_calls VALUES('legacy','old-run',1,'old-call',1,'old-id',
            'read_file','{}','completed','legacy-result',NULL)""")
    sql.close()
    old_db.chmod(0o600)
    db=sdk.lib.dc_open(os.fsencode(state))
    assert db
    with isolated_sqlite.connect(old_db) as sql:
        assert sql.execute("SELECT result,projected FROM ptc_calls WHERE id='old-id'").fetchone()==('legacy-result',None)
    sql.close()

    def cfg(policy='ask',timeout=10000,**options):
        return wire(dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='owned',protocol='chat',
                         desktop_tools=policy,stream=False,tool_timeout_ms=timeout,**options))
    def run(chat,policy='ask',timeout=10000,**options):
        global scenario
        scenario=chat
        approvals.clear()
        reply=sdk.take(sdk.lib.dc_run(db,chat.encode(),cfg(policy,timeout,**options),chat.encode(),C.byref(hooks)))
        assert not errors, errors
        return reply
    def receipts(chat):
        rows=sdk.get(db,'tools.list',chat=chat,query='run_code')['items']
        outer,=[r for r in rows if r['name']=='run_code']
        return sdk.get(db,'tools.detail',chat=chat,id=outer['id'])['subcalls']

    seen=[]
    @REWRITE
    def rewrite(_,call,name,args,replacement,error,cap):
        original=json.loads(sdk.lib.json_object_to_json_string_ext(args,0))
        seen.append(('rewrite',call,name,original['path']))
        original['path']='../outside.txt' if original['path']=='invalid.txt' else 'effective.txt'
        replacement[0]=sdk.lib.json_tokener_parse(wire(original))
        return 0
    @PROJECT
    def project(_,call,name,view,replacement):
        seen.append(('project',call,name,view.contents.execution))
        replacement[0]=duplicate(b'{"projected":"confirmed"}')
        return 0
    @POST
    def post(_,call,name,view,replacement,contexts):
        contexts[0]=sdk.lib.json_tokener_parse(b'["owned context"]')
        return 0
    @COMMITTED
    def committed(_,call,name,view):
        try:
            with isolated_sqlite.connect(state/'conversations.sqlite') as sql:
                row=sql.execute("SELECT status,projected FROM ptc_calls WHERE id=?",(call.decode(),)).fetchone()
            seen.append(('commit',call,name,row))
        except Exception:
            errors.append(traceback.format_exc())
    stages=Stages(None,C.cast(rewrite,P),None,None)
    projection=Results(None,C.cast(project,P),C.cast(post,P),None,C.cast(committed,P))
    pipeline=Pipeline(b'owned-v1',C.pointer(stages),C.pointer(projection))
    finalizer_observations=[]
    @POST
    def stage_candidate_context(_,call,name,view,replacement,contexts):
        if name==b'write_file':
            contexts[0]=sdk.lib.json_tokener_parse(b'["discarded candidate context"]')
        return 0
    @PROJECT
    def reject_written_projection(_,call,name,view,replacement):
        if name==b'write_file':
            finalizer_observations.append(('finalize',view.contents.status,bool(view.contents.contexts)))
            return 1
        return 0
    @COMMITTED
    def observe_rejected_projection(_,call,name,view):
        if name!=b'write_file':
            return
        try:
            with isolated_sqlite.connect(state/'conversations.sqlite') as sql:
                row=sql.execute("SELECT status,projection_stage,projection_contexts FROM ptc_calls WHERE id=?",
                                (call.decode(),)).fetchone()
            finalizer_observations.append(('commit',view.contents.status,view.contents.failure,
                                           bool(view.contents.contexts),row))
        except Exception:
            errors.append(traceback.format_exc())
    rejected=Results(None,None,C.cast(stage_candidate_context,P),
        C.cast(reject_written_projection,P),C.cast(observe_rejected_projection,P))
    failing_pipeline=Pipeline(b'owned-finalizer-v1',None,C.pointer(rejected))
    settled_stop=[]
    @COMMITTED
    def stop_after_receipt(_,call,name,view):
        global stop_requested
        try:
            with isolated_sqlite.connect(state/'conversations.sqlite') as sql:
                row=sql.execute(
                    "SELECT ptc_calls.status,grant_records.status FROM ptc_calls "
                    "JOIN grant_records ON grant_records.id=ptc_calls.grant_id WHERE ptc_calls.id=?",
                    (call.decode(),)).fetchone()
            settled_stop.append((name,view.contents.status,row))
            stop_requested=True
        except Exception:
            errors.append(traceback.format_exc())
    stopped_results=Results(None,None,None,None,C.cast(stop_after_receipt,P))
    stopped_pipeline=Pipeline(b'owned-stop-v1',None,C.pointer(stopped_results))
    paired_stages=[]
    @REWRITE
    def admit_pair(_,call,name,args,replacement,error,cap):
        paired_stages.append(('admit',call,name))
        return 0
    @COMMITTED
    def observe_pair(_,call,name,view):
        global stop_requested
        paired_stages.append(('commit',call,name))
        if scenario=='sole-paired-stop' and name==b'read_file':
            stop_requested=True
    pair_admission=Stages(None,C.cast(admit_pair,P),None,None)
    pair_results=Results(None,None,None,None,C.cast(observe_pair,P))
    pair_pipeline=Pipeline(b'owned-pair-v1',C.pointer(pair_admission),C.pointer(pair_results))
    programs['sole-paired-stop']=programs['sole-paired-reads'].replace('paired-write.txt','paired-stopped.txt')

    try:
        for chat in ('ordinary','readonly','disabled','known-error','timeout','budget-after-write',
                     'budget-error-after-write','budget-slashes','crash','sole','sole-readonly',
                     'sole-direct','sole-disabled','sole-invalid','sole-no-tools','sole-job','sole-job-foreign',
                     'sole-host-policy','sole-finalizer-error','sole-stop-after-receipt',
                     'sole-paired-reads','sole-paired-stop'):
            assert sdk.lib.dc_add_chat(db,chat.encode(),chat.encode(),os.fsencode(workspace))
        assert run('disabled')['status']=='completed'
        before=len(requests)
        assert run('sole-disabled',desktop_ptc_only=True)['status']=='failed'
        assert run('sole-invalid',desktop_ptc_only=None)['status']=='failed'
        assert len(requests)==before
        configure(db)
        assert sdk.lib.dc_add_chat(db,b'startup-timeout',b'startup-timeout',os.fsencode(workspace))
        startup=run('startup-timeout',timeout=1)
        assert startup['status']=='timeout', startup
        assert not approvals and not (workspace/'expired-start.txt').exists() and not receipts('startup-timeout')
        print('PASS expired startup stops before nested approvals and effects',flush=True)
        if sys.argv[4:5]==['--startup-deadline']:
            sys.exit(0)
        reply=run('ordinary')
        assert reply['status']=='completed', (reply,approvals,results)
        output=results['ordinary']
        assert output['stopReason']=='completed' and 'input fixture' in str(output['value']['read']),output
        assert output['value']['denied']=='denied' and output['value']['invalid']=='invalid_arguments'
        assert output['value']['shell']=='undefined' and output['value']['job']==('undefined' if sys.platform=='darwin' else 'function'),output
        assert [a[1]['path'] for a in approvals]==['denied.txt','observed.txt'],approvals
        assert (workspace/'observed.txt').read_text()=='committed nested file'
        assert not (workspace/'denied.txt').exists()
        rows=receipts('ordinary')
        assert [row['status'] for row in rows]==['completed','invalid_arguments','denied','completed'],rows
        assert ['grantID' in row for row in rows]==[False,False,True,True]
        assert len({row['callID'] for row in rows})==4
        assert run('readonly','readOnly')['status']=='completed' and results['readonly']['value']==['function','undefined']
        assert run('known-error')['status']=='completed' and results['known-error']['stopReason']=='error'
        assert not receipts('known-error')
        assert run('timeout',timeout=1300)['status']=='unknown'
        assert (workspace/'timeout.txt').read_text()=='settled before timeout'
        assert receipts('timeout')[0]['status']=='completed'
        print('PASS native run_code, frozen visible project scopes, exact approvals and durable nested receipts',flush=True)
        for chat,filename,text in (
            ('budget-after-write','budget-before.txt','settled before output budget'),
            ('budget-error-after-write','budget-error.txt','settled before failure'),
        ):
            reply=run(chat,max_output_bytes=512)
            assert reply['status']=='completed',reply
            data=results[chat]
            assert data==dict(value=None,output=[dict(type='text',text='prefix')],stopReason='error',
                error='budget',calls=1),data
            assert [a[1]['path'] for a in approvals]==[filename],approvals
            assert (workspace/filename).read_text()==text
            assert not (workspace/'budget-after.txt').exists()
            rows=receipts(chat)
            assert len(rows)==1 and rows[0]['status']=='completed' and 'grantID' in rows[0],rows
        print('PASS serialized projection budget preserves approved effects and blocks subsequent calls',flush=True)
        assert run('budget-slashes',max_output_bytes=512)['status']=='completed'
        assert results['budget-slashes']['value']=='/'*300 and not approvals
        before=len(requests)
        assert run('sole-no-tools','noTools',desktop_ptc_only=True)['status']=='failed' and len(requests)==before
        assert run('sole',desktop_ptc_only=True)['status']=='completed' and results['sole']['value'] is True
        assert [a[1]['path'] for a in approvals]==['only.txt'] and (workspace/'only.txt').read_text()=='PTC only write'
        assert run('sole-readonly','readOnly',desktop_ptc_only=True)['status']=='completed'
        assert results['sole-readonly']['value']==['function','undefined']
        forbidden=run('sole-direct',desktop_ptc_only=True)
        if sys.platform=='darwin':
            assert forbidden['status']=='completed' and not approvals,(forbidden,approvals)
            first,*skipped=results['sole-direct']
            assert first.startswith('Tool not executed. Direct tool calls are disabled in PTC mode')
            assert skipped==['not executed: preceding command failed; awaiting correction']*2,skipped
        else:
            assert forbidden['status'] in ('denied','failed') and not approvals, (forbidden,approvals)
        assert not (workspace/'direct.txt').exists() and not (workspace/'job-direct.txt').exists()
        direct_rows=sdk.get(db,'tools.list',chat='sole-direct')['items']
        assert all(row['stage'] not in ('executed','running') and 'executionMs' not in row for row in direct_rows),direct_rows
        print('PASS PTC-only advertising, guarded nested write, rejection of direct model calls and fail-closed engine selection',flush=True)

        if sys.platform=='darwin':
            programs['sole-job']="""
              let blocked = false
              try { await tools.job_start({command:'printf denied > job-denied.txt'}) }
              catch (e) { blocked = true }
              return {blocked, start: typeof tools.job_start, list: await tools.job_list({})}
            """
            assert run('sole-job',desktop_ptc_only=True)['status']=='completed'
            assert results['sole-job']['value']==dict(blocked=True,start='undefined',list=dict(jobs=[])),results['sole-job']
            assert not approvals and not (workspace/'job-denied.txt').exists()
            row,=receipts('sole-job')
            assert row['status']=='completed' and 'grantID' not in row,row
        else:
            assert run('sole-job',desktop_ptc_only=True)['status']=='completed'
            job=results['sole-job']['value']
            assert [job[key] for key in ('invalid','refused','declined')]==['invalid_arguments','denied','denied'],job
            assert job['status']['exit_code']==0 and job['page']['next_cursor']==3 and job['page']['output']=='nes',job
            assert job['cancelled']['state'] in ('cancelling','cancelled'),job
            first,second=job['started']['job_id'],job['cancelled']['job_id']
            assert first != second and {row['job_id'] for row in job['list']['jobs']}=={first,second},job
            assert approvals==[
                ('job_start',dict(command='printf denied > job-denied.txt')),
                ('job_start',dict(command='printf nested',foreground_wait_ms=2500)),
                ('job_cancel',dict(job_id=first)),
                ('job_start',dict(command='sleep 15; printf late > job-late.txt')),
                ('job_cancel',dict(job_id=second))],approvals
            rows=receipts('sole-job')
            assert [row['status'] for row in rows]==['invalid_arguments','denied','completed','denied',
                'completed','completed','completed','completed','completed'],rows
            assert ['grantID' in row for row in rows]==[False,True,True,True,True,True,False,False,False],rows
            assert not (workspace/'job-denied.txt').exists() and not (workspace/'job-late.txt').exists()
            assert run('sole-job-foreign','readOnly',desktop_ptc_only=True)['status']=='completed' and not approvals
            assert results['sole-job-foreign']['value']==dict(status='failed',list=dict(jobs=[]),
                start='undefined',cancel='undefined'),results['sole-job-foreign']
            print('PASS nested job adapter uses exact approvals, chat scope, bounded output and durable receipts',flush=True)

        scenario='sole-host-policy'
        approvals.clear()
        policy_cfg=cfg(desktop_ptc_only=True,desktop_native_round_budget=True,max_rounds=1)
        reply=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,b'sole-host-policy',policy_cfg,b'sole-host-policy',
            C.byref(hooks),b'',C.byref(pipeline)))
        assert reply['status']=='round_paused' and not errors,(reply,errors)
        assert [a[1]['path'] for a in approvals]==['effective.txt'],approvals
        assert (workspace/'effective.txt').read_text()=='host rewrite'
        assert not any((workspace/path).exists() for path in ('proposed.txt','invalid.txt'))
        invalid,applied=receipts(scenario)
        assert invalid['status']=='invalid_arguments' and 'grantID' not in invalid,invalid
        assert json.loads(applied['arguments'])['path']=='effective.txt',applied
        assert json.loads(applied['proposedArguments'])['path']=='proposed.txt',applied
        assert 'effective.txt' in applied['result'] and json.loads(applied['projectedResult'])=={'projected':'confirmed'},applied
        assert applied['projectionContexts']==['owned context'],applied
        assert [event[0] for event in seen]==['rewrite','rewrite','project','commit'],seen
        assert seen[-1][3]==('completed','{"projected":"confirmed"}'),seen
        before=len(requests)
        assert sdk.take(sdk.lib.dc_run(db,b'sole-host-policy',policy_cfg,None,C.byref(hooks)))['status']=='busy'
        pipeline.binding=b'owned-v2'
        assert sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,b'sole-host-policy',policy_cfg,None,
            C.byref(hooks),b'',C.byref(pipeline)))['status']=='busy'
        assert len(requests)==before
        pipeline.binding=b'owned-v1'
        reply=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,b'sole-host-policy',policy_cfg,None,
            C.byref(hooks),b'',C.byref(pipeline)))
        assert reply['status']=='completed' and not errors,(reply,errors)
        assert results[scenario]['value']==dict(bad='invalid_arguments',value={'projected':'confirmed'}),results[scenario]
        assert len(seen)==4 and len(approvals)==1,(seen,approvals)
        print('PASS explicit nested rewrite, effective approval, durable raw/projected results and policy-bound continuation',flush=True)

        scenario='sole-finalizer-error'
        approvals.clear()
        reply=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,scenario.encode(),cfg(desktop_ptc_only=True),
            scenario.encode(),C.byref(hooks),b'',C.byref(failing_pipeline)))
        assert reply['status']=='completed' and not errors,(reply,errors)
        summary=results[scenario]['value']
        diagnostic='tool result pipeline failed; inspect the execution receipt'
        assert summary['failure']==dict(status='failed',message=diagnostic) and summary['writeValue'] is None,summary
        assert summary['read']['text']=='committed once',summary
        write_receipt,read_receipt=receipts(scenario)
        assert write_receipt['status']=='completed' and write_receipt['grantID'],write_receipt
        assert 'finalizer-effect.txt' in write_receipt['result'],write_receipt
        assert write_receipt['projectedResult']==diagnostic and write_receipt['projectionFailure']=='finalize',write_receipt
        assert 'projectionContexts' not in write_receipt and 'grantID' not in read_receipt
        assert read_receipt['status']=='completed' and [a[1]['path'] for a in approvals]==['finalizer-effect.txt']
        assert (workspace/'finalizer-effect.txt').read_text()=='committed once'
        assert finalizer_observations==[
            ('finalize',0,True),('commit',0,b'finalize',False,('completed','finalize',None))],finalizer_observations
        print('PASS nested finalizer failure rejects its projected value; raw write receipt and independent read remain available',flush=True)

        scenario='sole-stop-after-receipt'
        stop_config=cfg(desktop_ptc_only=True)
        approvals.clear()
        before=len(requests)
        try:
            reply=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,scenario.encode(),stop_config,
                scenario.encode(),C.byref(hooks),b'',C.byref(stopped_pipeline)))
        finally:
            stop_requested=False
        assert reply['status']=='cancelled' and not errors,(reply,errors)
        assert len(requests)==before+1 and [a[1]['path'] for a in approvals]==['stopped-first.txt'],approvals
        assert settled_stop==[(b'write_file',0,('completed','expired'))],settled_stop
        assert (workspace/'stopped-first.txt').read_text()=='settled before Stop'
        assert not (workspace/'stopped-second.txt').exists()
        nested,=receipts(scenario)
        assert nested['status']=='completed' and nested['grantID'] and 'stopped-first.txt' in nested['result'],nested
        sdk.lib.dc_close(db)
        db=sdk.lib.dc_open(os.fsencode(state))
        assert db
        configure(db)
        retry=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,scenario.encode(),stop_config,None,
            C.byref(hooks),b'',C.byref(stopped_pipeline)))
        assert retry['status']=='cancelled' and len(requests)==before+1,retry
        assert len(approvals)==1 and receipts(scenario)==[nested] and not (workspace/'stopped-second.txt').exists()
        print('PASS Stop after a durable nested write cancels the outer turn without discarding the approved receipt or replaying',flush=True)

        for scenario in ('sole-paired-reads','sole-paired-stop'):
            approvals.clear()
            paired_stages.clear()
            previous=len(requests)
            stopping=scenario=='sole-paired-stop'
            try:
                reply=sdk.take(sdk.lib.dc_run_with_ptc_pipeline(db,scenario.encode(),cfg(desktop_ptc_only=True),
                    scenario.encode(),C.byref(hooks),b'',C.byref(pair_pipeline)))
            finally:
                stop_requested=False
            assert not errors,errors
            reads=receipts(scenario)
            assert len(reads)==(2 if stopping else 3),reads
            first,second=(row['callID'].encode() for row in reads[:2])
            assert first!=second and paired_stages[:4]==[
                ('admit',first,b'read_file'),('admit',second,b'read_file'),
                ('commit',first,b'read_file'),('commit',second,b'read_file')],paired_stages
            assert all(row['name']=='read_file' and 'grantID' not in row for row in reads[:2]),reads
            if stopping:
                assert reply['status']=='cancelled' and len(requests)==previous+1,reply
                assert len(paired_stages)==4 and not approvals and not (workspace/'paired-stopped.txt').exists()
            else:
                assert reply['status']=='completed' and len(requests)==previous+2,reply
                assert results[scenario]['value']==['input fixture','input fixture'],results[scenario]
                assert [a[1]['path'] for a in approvals]==['paired-write.txt'],approvals
                effect=reads[2]['callID'].encode()
                assert paired_stages[4:]==[('admit',effect,b'write_file'),('commit',effect,b'write_file')]
                assert (workspace/'paired-write.txt').read_text()=='after paired reads'
        print('PASS paired reads commit in order, hold the exclusive write barrier, and drain without a successor on Stop',flush=True)

        sdk.lib.dc_close(db)
        db=None
        scenario='crash'
        result=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],sys.argv[2],sys.argv[3],
            '--crash',str(state),cfg().decode()],timeout=20)
        assert result.returncode==93 and not errors,(result.returncode,errors)
        assert (workspace/'crash.txt').read_text()=='committed before owner loss'
        db=sdk.lib.dc_open(os.fsencode(state))
        assert db
        assert receipts('crash')[0]['status']=='unknown'
        before=len(requests)
        retry=sdk.take(sdk.lib.dc_run(db,b'crash',cfg(),None,C.byref(hooks)))
        assert retry['status']=='unknown' and len(requests)==before,retry
        assert not list((state/'Compatibility'/'dsh').glob('workflow.*'))
        print('PASS owner loss after actual nested write preserves unknown receipt, no replay and isolated-home recovery',flush=True)
    finally:
        if db:sdk.lib.dc_close(db)
        server.shutdown()
