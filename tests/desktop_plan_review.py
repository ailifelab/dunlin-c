"""Exercise exact plan review through the Desktop SDK and a scripted model peer."""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading
import traceback

from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p
EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)
CANCEL = C.CFUNCTYPE(C.c_int, P)
PLAN_ONE = "# First plan\n\nReview the owned fixture."
PLAN_TWO = "# Revised plan\n\nChange the owned fixture."
GUIDE = 'Plan mode is active.'
FEEDBACK = '保留现有审批边界。\n  Revise the workspace step.\n'
FEEDBACK_RESULT = 'The user chose to keep planning; their feedback: ' + FEEDBACK


class Hooks(C.Structure):
    _fields_ = [('user',P), ('event',EVENT), ('approve',APPROVE), ('cancelled',CANCEL)]


def tool(name, args, call):
    return dict(id=call, type='function', function=dict(name=name, arguments=json.dumps(args)))


class ModelServer(socketserver.ThreadingMixIn,http.server.HTTPServer):
    daemon_threads = True


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        messages = request['messages']
        user = max(i for i,m in enumerate(messages) if m['role']=='user')
        prompt = messages[user]['content']
        tail = [m for m in messages[user+1:] if m['role']=='tool']
        mode = any(m['role']=='system' and GUIDE in m['content'] for m in messages)
        schemas = [t['function']['name'] for t in request.get('tools',[])]
        self.server.observed.setdefault(prompt,[]).append((mode,schemas,tail))
        if prompt=='same-step' and len(self.server.observed[prompt])==1:
            self.send_error(503)
            return
        calls = []
        if not tail and prompt not in ('fresh', 'noop', 'same-step', 'after-retry'):
            plan = '## Wrong heading' if prompt=='malformed' else PLAN_ONE
            calls.append(tool('exit_plan_mode',dict(plan=plan),'review-1'))
            if prompt=='approved-batch':
                calls.append(tool('write_file',dict(path='owned.txt',text='reviewed effect',
                                                    expected_sha256='new'),'write-1'))
        elif prompt=='returned-and-revised' and len(tail)==1:
            calls.append(tool('exit_plan_mode',dict(plan=PLAN_TWO),'review-2'))
        message = dict(role='assistant',content=None,tool_calls=calls) if calls else dict(role='assistant',content='Owned fixture final')
        data = wire(dict(choices=[dict(index=0,finish_reason='tool_calls' if calls else 'stop',message=message)]))
        self.send_response(200)
        self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def state(sdk, db, chat):
    return sdk.get(db,'plan.status',chat=chat)


def select(sdk, db, chat, enabled):
    return sdk.get(db,'plan.set',chat=chat,revision=state(sdk,db,chat)['revision'],enabled=enabled)


def stage(sdk, db, details, **changes):
    request = {name:details[name] for name in ('chat','review','revision','sha256')}
    request.update(op='plan.feedback',feedback=FEEDBACK)
    request.update(changes)
    fn = sdk.lib.dc_plan_feedback_request
    fn.argtypes,fn.restype = [P,S],P
    raw = fn(db,wire(request))
    return sdk.take(raw) if raw else dict(ok=False,error='request_not_opened')


def child_crash(sdk, state_path, config, marker):
    db = sdk.lib.dc_open(os.fsencode(state_path))
    assert db

    @APPROVE
    def review(_, name, payload):
        if name==b'exit_plan_mode':
            details = json.loads(payload)
            assert details['plan']==PLAN_ONE and stage(sdk,db,details)['ok']
            Path(marker).write_text('crash while an exact review was awaiting decision')
            os._exit(73)
        return 0

    hooks = Hooks(None,EVENT(),review,CANCEL())
    sdk.take(sdk.lib.dc_run(db,b'crash',config.encode(),b'crash',C.byref(hooks)))
    raise AssertionError('review callback was not reached')


def exercise(sdk, db, root, peer, config):
    chat = 'owned'
    decisions = []
    review_details = []
    feedback_reviews = []
    callback_failures = []
    cancel_after = False
    stopped = False

    @APPROVE
    def review(_, name, payload):
        nonlocal stopped
        try:
            if name==b'write_file':
                assert json.loads(payload)['path']=='owned.txt'
                assert state(sdk,db,chat)==dict(active=True,wanted=False,revision=2)
                review_details.append(('file',None))
                return 1
            assert name==b'exit_plan_mode'
            details = json.loads(payload)
            assert details['chat']==chat
            assert details['sha256']==hashlib.sha256(details['plan'].encode()).hexdigest()
            assert state(sdk,db,chat)['active']
            review_details.append(('plan',details['plan']))
            answer = decisions.pop(0)
            if answer in (0,1,2,'supersede'):
                for fields in (dict(chat='retry'),dict(review=details['review']+1),
                               dict(revision=details['revision']+1),dict(sha256='0'*64),
                               dict(feedback='界'*1366),dict(feedback='invalid\0text')):
                    assert not stage(sdk,db,details,**fields)['ok'],fields
                assert stage(sdk,db,details)['ok']
                assert stage(sdk,db,details)['ok']
                assert not stage(sdk,db,details,feedback='different content')['ok']
                assert 'feedback' not in history()[0]
                feedback_reviews.append(details)
            if answer=='supersede':
                select(sdk,db,chat,False)
                assert not stage(sdk,db,details)['ok']
                return 1
            stopped = cancel_after
            return answer
        except Exception:
            callback_failures.append(traceback.format_exc())
            return 0

    @CANCEL
    def cancellation(_):
        return int(stopped)
    hooks = Hooks(None,EVENT(),review,cancellation)

    def run(prompt, with_hooks=True):
        result = sdk.take(sdk.lib.dc_run(db, chat.encode(), config, prompt.encode(),
                                        C.byref(hooks) if with_hooks else None))
        assert not callback_failures, callback_failures
        return result

    def history():
        return sdk.get(db,'plan.reviews',chat=chat)['items']

    def modes(prompt):
        return [request[0] for request in peer.observed[prompt]]

    assert state(sdk,db,chat)==dict(active=False,wanted=False,revision=0)
    assert select(sdk,db,chat,True)==dict(active=True,wanted=True,revision=1)
    stale = sdk.request(db,'plan.set',chat=chat,revision=0,enabled=False)
    assert stale==dict(ok=False,error='plan_revision_changed'),stale
    decisions.append(1)
    approved = run('approved-batch')
    assert approved['status']=='completed',approved
    assert modes('approved-batch')==[True,False]
    assert 'exit_plan_mode' in peer.observed['approved-batch'][0][1]
    assert 'exit_plan_mode' in peer.observed['approved-batch'][1][1]
    assert review_details==[('plan',PLAN_ONE),('file',None)],review_details
    assert (root/'work'/'owned.txt').read_text()=='reviewed effect'
    assert state(sdk,db,chat)==dict(active=False,wanted=False,revision=2)
    row, = history()
    assert row['plan']==PLAN_ONE and row['state']=='approved' and row['revision']==1
    assert 'feedback' not in row and all(FEEDBACK not in m['content'] for m in peer.observed['approved-batch'][1][2])
    print('PASS exact approval, disabled on fresh request, same tool batch still asks independently for actual file write',flush=True)

    select(sdk,db,chat,True)
    decisions.extend([0,1])
    returned = run('returned-and-revised')
    assert returned['status']=='completed',returned
    assert modes('returned-and-revised')==[True,True,False]
    assert [r['state'] for r in history()][:2]==['approved','returned']
    assert [r['plan'] for r in history()][:2]==[PLAN_TWO,PLAN_ONE]
    assert peer.observed['returned-and-revised'][1][2][0]['content']==FEEDBACK_RESULT
    assert history()[1]['feedback']==FEEDBACK and 'feedback' not in history()[0]
    assert not stage(sdk,db,feedback_reviews[-2])['ok']

    select(sdk,db,chat,True)
    decisions.append(2)
    dismissed = run('dismissed')
    assert dismissed['status']=='completed' and modes('dismissed')==[True],dismissed
    assert history()[0]['state']=='dismissed' and state(sdk,db,chat)['active']
    assert 'feedback' not in history()[0] and not stage(sdk,db,feedback_reviews[-1])['ok']
    cancel_after = True
    decisions.append(1)
    interrupted = run('interrupted')
    assert interrupted['status']=='cancelled' and modes('interrupted')==[True],interrupted
    assert history()[0]['state']=='interrupted' and state(sdk,db,chat)['wanted']
    assert 'feedback' not in history()[0] and not stage(sdk,db,feedback_reviews[-1])['ok']
    cancel_after = stopped = False

    decisions.append('supersede')
    superseded = run('superseded')
    assert superseded['status']=='completed',superseded
    assert history()[0]['state']=='superseded' and modes('superseded')==[True,False]
    assert 'feedback' not in history()[0]
    assert all(FEEDBACK not in m['content'] for m in peer.observed['superseded'][1][2])
    count = len(history())
    inactive = run('inactive')
    assert inactive['status']=='completed' and modes('inactive')==[False,False],inactive
    assert len(history())==count
    select(sdk,db,chat,True)
    unowned = run('unowned',False)
    assert unowned['status']=='completed' and modes('unowned')==[True,True],unowned
    assert len(history())==count

    malformed = run('malformed')
    assert modes('malformed')[0] and len(history())==count,malformed
    assert not decisions,decisions
    print('PASS returned text, revised content, dismiss, stop, stale selection, inactive/malformed/no-owner cases',flush=True)
    print('PASS exact UTF-8 feedback delivery, durable history, wrong binding, duplicate and cancellation boundaries',flush=True)


def retry_and_fork(sdk, db, work, peer, config):
    def api(name, args, result):
        f = getattr(sdk.lib,name)
        f.argtypes,f.restype=args,result
        return f
    run_secret = api('dc_run_with_secret',[P,S,S,S,P,S],P)
    fork = api('dc_chat_fork',[P,S,S,S,C.c_int64,C.c_int,P,P],P)
    read = api('dc_read_view',[S,S],P)
    encode_object = api('json_object_to_json_string_ext',[P,C.c_int],S)
    put_object = api('json_object_put',[P],C.c_int)

    def run(chat, prompt):
        return sdk.take(sdk.lib.dc_run(db,chat.encode(),config,prompt.encode(),None))

    def status(chat):
        return state(sdk,db,chat)

    chat = 'retry'
    failures = []
    @EVENT
    def event(_, topic, body):
        if topic==b'model.retry.scheduled':
            try:
                assert select(sdk,db,chat,True)==dict(active=False,wanted=True,revision=1)
            except Exception as error:
                failures.append(repr(error))
    hooks = Hooks(None,event,APPROVE(),CANCEL())
    normal = wire(dict(json.loads(config),desktop_retry_policy='normal'))
    retry = sdk.take(run_secret(db,chat.encode(),normal,b'same-step',C.byref(hooks),b''))
    assert retry['status']=='completed' and not failures,(retry,failures)
    assert [r[0] for r in peer.observed['same-step']]==[False,False]
    assert status(chat)==dict(active=False,wanted=True,revision=1)
    assert run(chat,'after-retry')['status']=='completed'
    assert [r[0] for r in peer.observed['after-retry']]==[True]
    print('PASS transient model retry preserves mode assembly until the next fresh step',flush=True)

    chat = 'fork-source'
    assert run(chat,'noop')['status']=='completed'
    assert select(sdk,db,chat,True)['active']
    assert run(chat,'fresh')['status']=='completed'
    metadata = dict(id='owned',name='Owned',model='owned',protocolName='chat',
                    endpoint=json.loads(config)['base_url'],maxOutput=256,authentication='none')
    revision = sdk.get(db,'config.save',revision=0,models=[metadata],providers=[])['revision']
    latest, = sdk.get(db,'agents.create',id='mode-fork',project='',forkChat=chat,
                      model='owned',task='Owned fork',revision=revision)
    child = latest['chat']
    assert status(child)==dict(active=True,wanted=True,revision=1)
    assert sdk.get(db,'plan.reviews',chat=child)['items']==[]
    # Same source-fork function used by the native extension's historical
    # replay path. This fixture supplies its already-validated snapshot cut.
    raw = fork(db,chat.encode(),b'older-prefix',None,1,0,None,None)
    try:
        before = json.loads(encode_object(raw,0))
    finally:
        put_object(raw)
    assert before['ok'],before
    assert status('older-prefix')==dict(active=False,wanted=False,revision=0)
    assert select(sdk,db,chat,False)['active'] is False
    assert status(child)['active']
    directory = os.fsencode(work.parent/'state')
    history = sdk.take(read(directory,wire(dict(op='plan.reviews',chat=child))))
    assert history==dict(ok=True,data=dict(items=[])),history
    assert sdk.take(read(directory,wire(dict(op='plan.set',chat=child,enabled=False,revision=1))))['ok'] is False
    print('PASS public latest branch and bounded historical prefix inherit only committed mode; review stays private',flush=True)


def main():
    if len(sys.argv)>1 and sys.argv[1]=='--native':
        with tempfile.TemporaryDirectory(prefix='dunlin-native-plan-') as tmp, ModelServer(('127.0.0.1',0),Model) as peer:
            peer.observed = {}
            threading.Thread(target=peer.serve_forever,daemon=True).start()
            config = wire(dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                               model='owned',protocol='chat',stream=False,desktop_tools='ask')).decode()
            try:
                subprocess.run([sys.argv[2],'--data-dir',tmp,'--plan-fixture',config],check=True,timeout=45)
                requests = peer.observed['native-feedback']
                assert [mode for mode,_,_ in requests]==[True,True] and requests[1][2][0]['content']==FEEDBACK_RESULT
            finally:
                peer.shutdown()
        return
    sdk = SDK(sys.argv[1])
    if len(sys.argv)>2:
        child_crash(sdk,sys.argv[2],sys.argv[3],sys.argv[4])
        return
    with tempfile.TemporaryDirectory(prefix='dunlin-plan-review-') as tmp, ModelServer(('127.0.0.1',0),Model) as peer:
        thread = threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        peer.observed = {}
        root = Path(tmp)
        state_path, work = root/'state', root/'work'
        state_path.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        config = wire(dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                           model='owned', protocol='chat', stream=False, desktop_tools='ask'))
        db = sdk.lib.dc_open(os.fsencode(state_path))
        assert db
        try:
            for chat in (b'owned', b'crash', b'child', b'parent', b'retry', b'fork-source'):
                assert sdk.lib.dc_add_chat(db,chat,chat,os.fsencode(work))
            exercise(sdk,db,root,peer,config)
            retry_and_fork(sdk,db,work,peer,config)

            for chat in ('child','parent','crash'):
                select(sdk,db,chat,True)
            with isolated_sqlite.connect(state_path/'conversations.sqlite') as fixture:
                for job,chat,parent,status in [('job-root','parent','','running'),
                                               ('job-child','child','job-root','running')]:
                    fixture.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state)"
                                    " VALUES(?, 'fixture', ?, ?, 'owned', 'fixture', 0, 0, 'fixture', ?)",
                                    (job,chat,parent,status))
            reviews = []
            @APPROVE
            def forbidden(_, name, raw):
                reviews.append((name,raw))
                return 0
            hooks = Hooks(None,EVENT(),forbidden,CANCEL())
            result = sdk.take(sdk.lib.dc_run(db,b'child',config,b'child',C.byref(hooks)))
            assert result['status']=='completed',result
            assert peer.observed['child'][-1][2][0]['content'].startswith('Plan review is unavailable')
            assert sdk.get(db,'plan.reviews',chat='child')['items']==[] and not reviews
            parent = sdk.take(sdk.lib.dc_run(db,b'parent',config,b'parent',C.byref(hooks)))
            assert parent['status']=='completed' and len(reviews)==1,parent
            assert sdk.get(db,'plan.reviews',chat='parent')['items'][0]['state']=='returned'
            reviews.clear()
            print('PASS live-owned child cannot route a review; root review remains available',flush=True)
        finally:
            sdk.lib.dc_close(db)

        marker = root/'crashed'
        crashed=subprocess.run([sys.executable,'-B',__file__,sys.argv[1],str(state_path),config.decode(),str(marker)],timeout=20)
        assert crashed.returncode==73 and marker.exists(),crashed
        db = sdk.lib.dc_open(os.fsencode(state_path))
        try:
            row, = sdk.get(db,'plan.reviews',chat='crash')['items']
            assert row['state']=='interrupted' and state(sdk,db,'crash')['active'] and 'feedback' not in row
            with isolated_sqlite.connect(state_path/'conversations.sqlite') as fixture:
                assert fixture.execute("SELECT count(*) FROM chat_plan_live_feedback WHERE chat='crash'").fetchone()==(0,)
            result = sdk.take(sdk.lib.dc_run(db,b'crash',config,None,C.byref(hooks)))
            assert result['status']=='unknown',result
            assert len(peer.observed['crash'])==1 and not reviews
            assert sdk.get(db,'plan.reviews',chat='crash')['items']==[row]
            print('PASS process crash during owned review recovers an interrupted audit row without replay',flush=True)
        finally:
            sdk.lib.dc_close(db)
            peer.shutdown()
            thread.join()


if __name__=='__main__':
    main()
