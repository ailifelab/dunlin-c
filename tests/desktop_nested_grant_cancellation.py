#!/usr/bin/env python3
"""Actual Desktop C + fixed Node engines; controlled HTTP, never a live model.

Usage: script SDK ASSETS NODE NEW_OUTPUT [--before]
--before preserves the known missing nested registrations (request returns 0).
Without it active exact cancellation must match and stop before any effect/child.
All data is retained in NEW_OUTPUT for the owner to archive and clean up.
"""
import argparse
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import plistlib
import shutil
import sqlite3
import subprocess
import sys
import sysconfig
import threading
import traceback


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    for name in ('sdk', 'assets', 'node', 'output'):
        ap.add_argument(name, type=Path)
    ap.add_argument('--before', action='store_true')
    ap.add_argument('--temporary-only', action='store_true',
                    help='Only same-observer temporary path review; no Node/VM required')
    ap.add_argument('--bundled-host', type=Path,
                    help='Create a new minimal signed fixture host; no production bundle changes')
    options = ap.parse_args()
    if options.before and options.temporary_only:
        ap.error('--before covers only the two observed PTC/Workflow defects')
    sdk, assets, node, root = [p.resolve() for p in
                              (options.sdk, options.assets, options.node, options.output)]
    if options.bundled_host:
        host=options.bundled_host.resolve()
        host.mkdir(mode=0o700)
        (host/'OWNER').write_text('nested-control independent host; main archives and cleans\n')
        app=host/'Nested Control.app';contents=app/'Contents'
        for path in ('MacOS','Helpers','Resources'):(contents/path).mkdir(parents=True)
        (contents/'Info.plist').write_bytes(plistlib.dumps(dict(
            CFBundleIdentifier='org.dunlin.fixture.nested-control',CFBundleExecutable='Probe',
            CFBundleName='Nested Control Fixture',CFBundlePackageType='APPL',LSBackgroundOnly=True)))
        original=sdk.parent.parent
        inventory=[]
        for path in ('Helpers/dunlin-worker-guest-helper','Resources/worker-guest-kernel',
                     'Resources/worker-guest-base.gz','Resources/worker-guest.sha256'):
            source,dest=original/path,contents/path
            shutil.copy2(source,dest)
            digest=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
            assert digest(source)==digest(dest)
            inventory.append(dict(source=str(source),copy=str(dest),bytes=dest.stat().st_size,
                                  sha256=digest(dest)))
        (host/'assets.json').write_text(json.dumps(inventory,indent=2)+'\n')
        source=host/'launcher.c'
        source.write_text('#include <Python.h>\nint main(int argc,char **argv){return Py_BytesMain(argc,argv);}\n')
        framework=sysconfig.get_config_var('PYTHONFRAMEWORKPREFIX')
        commands=[['cc','-std=c11','-Wall','-Wextra','-Werror',
            '-I'+sysconfig.get_config_var('INCLUDEPY'),'-F'+framework,'-framework','Python3',
            '-Wl,-rpath,'+framework,str(source),'-o',str(contents/'MacOS/Probe')],
            ['codesign','--verify','--strict',str(contents/'Helpers/dunlin-worker-guest-helper')],
            ['codesign','--force','--sign','-',str(app)],
            ['codesign','--verify','--strict','--deep',str(app)]]
        with (host/'prepare.log').open('w') as log:
            for command in commands:
                log.write(json.dumps(command)+'\n');log.flush()
                subprocess.run(command,check=True,stdout=log,stderr=subprocess.STDOUT,timeout=90)
        command=[str(contents/'MacOS/Probe'),'-B',str(Path(__file__).resolve()),str(sdk),
                 str(assets),str(node),str(root)]+(['--before'] if options.before else [])
        if options.temporary_only:command.append('--temporary-only')
        (host/'command.json').write_text(json.dumps(command,indent=2)+'\n')
        return subprocess.run(command,timeout=300,check=False).returncode
    root.mkdir(mode=0o700)
    (root/'OWNER').write_text('nested-control sidecar; main owns evidence archival and cleanup\n')
    home=root/'home';home.mkdir(mode=0o700)
    os.environ['HOME']=str(home)
    def save(name, value):
        (root/name).write_text(json.dumps(value, ensure_ascii=False, indent=2)+'\n')
    def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
    sources = ['desktop/desktop.c', 'desktop/ptc.c', 'desktop/agent_workflow.inc',
               'modules/grants/cancellation.c', 'include/dunlin/grant_cancellation.h']
    sdk_identity=sha(sdk)
    save('identity.json', dict(command=[sys.executable,'-B',*sys.argv], before=options.before, sdk=str(sdk),
        sdkSHA256=sdk_identity, testSHA256=sha(Path(__file__)), node=str(node), nodeSHA256=sha(node),
        sources={p:sha(Path(p)) for p in sources}))
    for path in sources:
        dest=root/'source'/path
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(Path(path).read_bytes())
    (root/'source/fixture.py').write_bytes(Path(__file__).read_bytes())
    lib=C.CDLL(str(sdk)); P,S=C.c_void_p,C.c_char_p
    for name,args,result in [
        ('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),
        ('dc_add_chat',[P,S,S,S],C.c_int),('dc_workspace_request',[P,S],P),
        ('dc_run',[P,S,S,S,P],P),('dc_agent_execute',[P,S,S,S,P],P),
        ('dc_set_grant_cancellation',[P,P],C.c_int),
        ('dl_grant_cancellation_open',[],P),('dl_grant_cancellation_close',[P],None),
        ('dl_grant_cancellation_request',[P,C.c_uint64],C.c_int),
        ('dl_grant_cancellation_requested',[P],C.c_int)]:
        fn=getattr(lib,name); fn.argtypes,fn.restype=args,result
    EV,AP,CA=C.CFUNCTYPE(None,P,S,S),C.CFUNCTYPE(C.c_int,P,S,S),C.CFUNCTYPE(C.c_int,P)
    class Hooks(C.Structure):
        _fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
    data,work=root/'state',root/'project'
    data.mkdir(mode=0o700);work.mkdir()
    store=lib.dc_open(os.fsencode(data)); assert store
    controls=[]; current={}; errors=[]; captured=[]; results=[]
    def control():
        c=lib.dl_grant_cancellation_open();assert c
        controls.append(c);return c
    foreign=control()
    def take(raw):
        assert raw
        try:return json.loads(C.string_at(raw))
        finally:lib.dc_free(raw)
    def get(op,**fields):
        reply=take(lib.dc_workspace_request(store,json.dumps(dict(op=op,**fields)).encode()))
        assert reply['ok'],reply
        return reply.get('data')
    def rows(query,args=()):
        with sqlite3.connect('file:'+str(data/'conversations.sqlite')+'?mode=ro',uri=True) as db:
            db.row_factory=sqlite3.Row
            return [dict(row) for row in db.execute(query,args)]
    def request(c,g):return lib.dl_grant_cancellation_request(c,g)
    @EV
    def event(_,name,payload):
        try:
            name=name.decode()
            current['events'].append([name,payload.decode()])
            if (current.get('mode')=='unknown-cancel' and name=='agent.child.progress'
                    and not current.get('cancelAfterEffect') and (work/current['writes'][0]['path']).exists()):
                child=current['approvals'][-1]
                assert child['tool']=='write_file',child
                settled=rows('SELECT stage,outcome FROM tool_records WHERE grant_id=?',(child['grant'],))
                # Forwarded child progress also precedes durable settlement.
                # Wait for the real committed receipt, not a guessed event name.
                if settled==[dict(stage='running',outcome=None)]:return
                assert settled==[dict(stage='committed',outcome='completed')],settled
                outer=current['approvals'][0]
                assert outer['tool']=='workflow',outer
                matched=request(current['control'],outer['grant'])
                current['cancelAfterEffect']=dict(grant=outer['grant'],matched=matched,childReceipt=settled)
                assert matched==1,current
        except BaseException:errors.append(traceback.format_exc())
    @AP
    def approve(_,name,payload):
        try:
            name,args=name.decode(),json.loads(payload)
            pending=rows("SELECT * FROM grant_records WHERE status='awaiting' ORDER BY id DESC LIMIT 1")
            assert len(pending)==1 and pending[0]['tool']==name,(name,pending)
            gid=pending[0]['id']
            item=dict(tool=name,arguments=args,grant=gid,pending=pending[0])
            current['approvals'].append(item)
            assert request(foreign,gid)==0
            for old in current['retired']:
                assert request(current['control'],old)==0,'previous nested admission still active'
            if name=='write_file':
                assert args in current['writes'],args
                if current['mode']=='unknown-cancel':
                    with sqlite3.connect(data/'conversations.sqlite') as db:
                        db.execute("CREATE TRIGGER owned_decide_fault BEFORE UPDATE OF status ON grant_records "
                            "WHEN OLD.id=%d AND NEW.status='expired' "
                            "BEGIN SELECT RAISE(ABORT,'owned child finalization fault'); END"%gid)
            elif name=='workflow':
                assert args==current['outerArgs'],args
            elif name=='delegate_agent':
                assert args==dict(task='owned nested child',context='fresh'),args
            elif name=='temporary_path_access':
                assert args==dict(path=current['writes'][0]['path'],scope='file',access='readWrite'),args
            else:raise AssertionError(('unexpected approval',name,args))
            if name==current['target']:
                if current['mode']=='cancel':
                    item['matched']=request(current['control'],gid)
                    assert item['matched']==int(not options.before),item
                elif current['mode']=='deny':return 0
                elif current['mode']=='storage':
                    with sqlite3.connect(data/'conversations.sqlite') as db:
                        db.execute("CREATE TRIGGER owned_decide_fault BEFORE UPDATE OF allowed ON grant_records "
                            "WHEN OLD.id=%d BEGIN SELECT RAISE(ABORT,'owned decision fault'); END"%gid)
                current['retired'].append(gid)
            return 1
        except BaseException:
            errors.append(traceback.format_exc());return 0
    @CA
    def cancelled(_):return 0
    hooks=Hooks(None,event,approve,cancelled)
    def tool(name,args):
        return dict(role='assistant',content=None,tool_calls=[dict(id='owned-outer',type='function',
                    function=dict(name=name,arguments=json.dumps(args)))])
    class Peer(http.server.BaseHTTPRequestHandler):
        def log_message(self,*_):pass
        def do_POST(self):
            try:
                assert not self.headers.get('Authorization')
                raw=self.rfile.read(int(self.headers['Content-Length']))
                incoming=json.loads(raw);captured.append(incoming)
                (root/('http-%03d.json'%len(captured))).write_bytes(raw)
                last=incoming['messages'][-1]
                if last['role']=='user' and last['content']==current['chat']:
                    message=tool(current['outer'],current['outerArgs'])
                elif last['role']=='user':
                    assert last['content']=='owned nested child',last
                    current['childHTTP']+=1
                    message=(tool('write_file',current['writes'][0]) if current['mode']=='unknown-cancel'
                             else dict(role='assistant',content='owned child completed'))
                else:
                    if current.get('engine')=='temporary':
                        assert len(current['approvals'])==1,current
                        current['staleMatched']=request(current['control'],current['approvals'][0]['grant'])
                        assert current['staleMatched']==0,current
                    message=dict(role='assistant',content='owned receipts observed')
                body=json.dumps(dict(choices=[dict(index=0,message=message,
                    finish_reason='tool_calls' if 'tool_calls' in message else 'stop')])).encode()
                self.send_response(200);self.send_header('Content-Length',str(len(body)))
                self.end_headers();self.wfile.write(body)
            except BaseException:
                errors.append(traceback.format_exc());self.close_connection=True
    server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    cfg=dict(base_url='http://127.0.0.1:%d/v1'%server.server_port,model='owned-nested',
        protocol='chat',stream=False,desktop_tools='ask',timeout_ms=5000,
        task_timeout_ms=20000,tool_timeout_ms=10000)
    try:
        if not options.temporary_only:
            get('extensions.assets',path=str(assets))
            assert get('compat.enable',node=str(node))['state']=='ready'
        revision=get('config.save',revision=0,providers=[],models=[dict(id='local',name='local',
            model='owned-nested',protocolName='chat',maxOutput=256,authentication='none',
            endpoint=cfg['base_url'])])['revision']
        get('projects.create',id='owned',name='Owned',path=str(work),instructions='',
            model='local',policy='ask',context=[])
        cases=[('ptc','cancel'),('workflow','cancel')]
        if not options.before:
            cases += [('ptc','success'),('ptc','deny'),('ptc','storage'),
                      ('workflow','success'),('workflow','deny'),('workflow','storage'),
                      ('workflow','unknown-cancel')]
        if options.temporary_only:cases=[('temporary','success'),('temporary','cancel'),('temporary','deny')]
        elif not options.before:cases += [('temporary','success'),('temporary','cancel'),
                                         ('temporary','deny')]
        for engine,mode in cases:
            chat=engine+'-'+mode;c=control()
            assert lib.dc_set_grant_cancellation(store,c)
            writes=[dict(path=chat+'-%d.txt'%i,text='owned nested %d'%i,expected_sha256='new')
                    for i in range(2 if mode=='success' else 1)]
            if engine=='temporary':
                external=root/'external';external.mkdir(exist_ok=True)
                writes=[dict(path=str(external/(chat+'.txt')),text='owned external',expected_sha256='new')]
            code=';'.join('await tools.write_file('+json.dumps(w)+')' for w in writes)+';return true'
            args=dict(description='Exact fixture writes',code=code) if engine=='ptc' else dict(
                script="return await agent('owned nested child')",meta=dict(name='owned',description='fixture'))
            current=dict(chat=chat,control=c,mode=mode,target='write_file' if engine=='ptc' else 'delegate_agent',
                outer='run_code' if engine=='ptc' else 'workflow',outerArgs=args,writes=writes,
                engine=engine,approvals=[],retired=[],events=[],childHTTP=0)
            if engine=='temporary':current.update(outer='write_file',outerArgs=writes[0],target='temporary_path_access')
            before=len(captured)
            if engine in ('ptc','temporary'):
                assert lib.dc_add_chat(store,chat.encode(),chat.encode(),os.fsencode(work) if engine=='ptc' else b'')
                config=dict(cfg,desktop_ptc_only=True) if engine=='ptc' else cfg
                outcome=take(lib.dc_run(store,chat.encode(),json.dumps(config).encode(),chat.encode(),C.byref(hooks)))
            else:
                get('agents.create',id=chat,project='owned',model='local',task=chat,revision=revision)
                config=get('config.model',id='local',revision=revision)
                config.update(stream=False,desktop_tools='ask',tool_timeout_ms=10000,
                              timeout_ms=5000,task_timeout_ms=20000)
                outcome=take(lib.dc_agent_execute(store,chat.encode(),json.dumps(config).encode(),b'',C.byref(hooks)))
            record=dict(engine=engine,mode=mode,outcome=outcome,HTTP=len(captured)-before,
                approvals=current['approvals'],events=current['events'],childHTTP=current['childHTTP'],
                staleMatched=current.get('staleMatched'),
                cancelAfterEffect=current.get('cancelAfterEffect'),
                observations=[m for body in captured[before:] for m in body['messages'] if m['role']=='tool'],
                grants=rows('SELECT * FROM grant_records ORDER BY id'),
                nested=rows('SELECT * FROM ptc_calls'),
                effects={w['path']:(work/w['path']).read_text() if (work/w['path']).exists() else None for w in writes})
            results.append(record);save('results.json',results);save('errors.json',errors)
            assert not errors,errors
            targets=[a for a in current['approvals'] if a['tool']==current['target']]
            expected=len(writes) if engine=='ptc' and mode=='success' else 1
            assert len(targets)==expected,record
            assert all(request(c,a['grant'])==0 for a in current['approvals']),record
            if mode=='cancel':
                if options.before:
                    assert outcome['status']=='completed',record
                    assert (all(v is not None for v in record['effects'].values()) if engine=='ptc'
                            else current['childHTTP']==1),record
                else:
                    assert outcome['status']=='cancelled',record
                    assert all(v is None for v in record['effects'].values()) and current['childHTTP']==0,record
            elif mode=='success':
                if engine=='temporary':
                    assert record['effects'][writes[0]['path']]=='owned external',record
                    assert record['staleMatched']==0,record
                    assert outcome['status']=='completed',record
                else:
                    assert outcome['status']=='completed',record
                    assert (all(v=='owned nested %d'%i for i,v in enumerate(record['effects'].values()))
                            if engine=='ptc' else current['childHTTP']==1),record
            elif mode=='unknown-cancel':
                assert outcome['status']=='unknown',record
                assert record['cancelAfterEffect']['matched']==1 and record['childHTTP']==1,record
                assert record['HTTP']==2 and (work/writes[0]['path']).read_text()=='owned nested 0',record
                before_retry=len(captured)
                retry=take(lib.dc_agent_execute(store,chat.encode(),json.dumps(config).encode(),b'',C.byref(hooks)))
                assert len(captured)==before_retry,'unknown run replayed HTTP'
                assert (work/writes[0]['path']).read_text()=='owned nested 0'
                record['resume']=dict(outcome=retry,additionalHTTP=0,
                    artifactSHA256=sha(work/writes[0]['path']))
                save('results.json',results)
            else:
                assert all(v is None for v in record['effects'].values()) and current['childHTTP']==0,record
                assert not lib.dl_grant_cancellation_requested(c),record
                if engine=='ptc':
                    nested=[r for r in record['nested'] if r['chat']==chat]
                    assert len(nested)==1,nested
                    assert nested[0]['status']==('denied' if mode=='deny' else 'failed'),nested
                    reason='permission denied' if mode=='deny' else 'could not be recorded'
                    assert reason in nested[0]['result'],nested
                if engine=='temporary' and mode=='deny':
                    assert outcome==dict(status='completed',text='owned receipts observed'),record
                    assert record['HTTP']==2 and len(record['observations'])==1,record
                    assert 'External access denied or revoked.' in record['observations'][0]['content'],record
            if mode in ('storage','unknown-cancel'):
                with sqlite3.connect(data/'conversations.sqlite') as db:db.execute('DROP TRIGGER owned_decide_fault')
            print('OBSERVED',engine,mode,outcome['status'],'HTTP',record['HTTP'],flush=True)
        assert sha(sdk)==sdk_identity,'SDK changed during fixture execution'
        save('summary.json',dict(status='known_failure_reproduced' if options.before else 'pass',
            cases=len(results),HTTP=len(captured),sdkSHA256=sha(sdk),testSHA256=sha(Path(__file__)),
            limits='Actual C/Node and file effects; scripted HTTP, not native UI or live model acceptance.'))
    finally:
        save('errors.json',errors)
        lib.dc_close(store)
        for c in controls:lib.dl_grant_cancellation_close(c)
        server.shutdown();server.server_close()


if __name__=='__main__':sys.exit(main())
