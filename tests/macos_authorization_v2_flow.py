"""Native shared C execution and authorization with a deterministic local model.
No live model, GUI authority, SSH login or Docker engine acceptance is inferred.
All writes are fixture-owned; denied host commands are never executed.
"""
import argparse, ctypes as C, hashlib, http.server, json, os, subprocess, threading, time
from pathlib import Path
from desktop_skill_draft_management import SDK, wire
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
P,S=C.c_void_p,C.c_char_p
EV=C.CFUNCTYPE(None,P,S,S); AP=C.CFUNCTYPE(C.c_int,P,S,S); CA=C.CFUNCTYPE(C.c_int,P)
class Hooks(C.Structure): _fields_=[('user',P),('event',EV),('approve',AP),('cancelled',CA)]
class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self,*_): pass
    def do_POST(self):
        peer=self.server; request=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        review=request['messages'][0].get('content','').startswith('DUNLIN_AUTHORIZATION_REVIEW_V2')
        if not review and getattr(peer,'case','').startswith('literal-') and request['messages'][-1]['role']=='tool':
            # 已派发只说明作业入队，必须等本次作业的真实退出状态。
            receipt=json.loads(request['messages'][-1]['content'])
            if receipt.get('state') in ('submitted','queued','running'):
                assert receipt.get('job_id') and len(peer.actions)<64,receipt
                time.sleep(.05)
                peer.actions.append(('job_status',dict(job_id=receipt['job_id'])))
        if review:
            source=json.loads(request['messages'][-1]['content']);peer.reviews.append(source)
            assert set(source)=={'action','riskClass','user'},source
            assert not request.get('tools') and not request.get('tool_choice'),request
            assert 'optional evidence' not in request['messages'][0]['content'],request['messages'][0]['content']
            assert request.get('max_tokens',request.get('max_completion_tokens'))==256,request
            assert 'UNTRUSTED_FILE_BODY' not in json.dumps(source) and 'PRIVATE_WRITE_BODY' not in json.dumps(source),source
            assert source['user']==peer.original,source
            answer=peer.answer
            message=dict(role='assistant',content=answer); finish='stop'
        elif peer.steps < len(peer.actions):
            name,args=peer.actions[peer.steps];peer.steps+=1
            message=dict(role='assistant',content=None,tool_calls=[dict(id=f'call-{peer.steps}',type='function',function=dict(name=name,arguments=json.dumps(args)))])
            finish='tool_calls'
        else: message=dict(role='assistant',content='Fixture completed');finish='stop'
        raw=wire(dict(choices=[dict(index=0,message=message,finish_reason=finish)],usage=dict(prompt_tokens=20,completion_tokens=10,total_tokens=30)))
        self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(raw)));self.end_headers()
        try:self.wfile.write(raw)
        except (BrokenPipeError,ConnectionResetError): pass

def main():
    a=argparse.ArgumentParser();a.add_argument('sdk',type=Path);a.add_argument('scratch',type=Path);a.add_argument('report',type=Path);a.add_argument('--native-host',type=Path);args=a.parse_args()
    sdk=SDK(args.sdk);sdk.lib.dc_run_with_secret.argtypes=[P,S,S,S,C.POINTER(Hooks),S];sdk.lib.dc_run_with_secret.restype=P
    root=args.scratch.resolve();root.mkdir(exist_ok=False);home=root/'home';home.mkdir();(home/'note.txt').write_text('x HOME fixture\n');os.environ['HOME']=str(home)
    results=[]
    with http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer) as peer:
        peer.daemon_threads=True;threading.Thread(target=peer.serve_forever,daemon=True).start()
        try:
            def run(case,mode,actions,answer='{"decision":"allow","reason":"requested workspace action"}',allow_manual=False,twice=False,audit_fault=False):
                owned=root/case;state=owned/'state';work=owned/'work';state.mkdir(parents=True,mode=0o700);work.mkdir();(work/'note.txt').write_text('x UNTRUSTED_FILE_BODY\n')
                subprocess.run(['/usr/bin/git','init','-q',str(work)],check=True,env={'PATH':'/usr/bin:/bin','HOME':str(home),'GIT_CONFIG_GLOBAL':'/dev/null','GIT_CONFIG_NOSYSTEM':'1'})
                peer.case,peer.reviews,peer.steps,peer.original,peer.answer=case,[],0,'Update the fixture receipt in this workspace.',answer
                peer.work=work;peer.actions=actions(work);prompts=[]
                @EV
                def event(*_):pass
                @AP
                def approve(_,name,raw):
                    prompts.append(name.decode())
                    return int(allow_manual and name==b'write_file' and len(prompts)<=2 and
                               raw==wire(writes(work)[len(prompts)-1][1]))
                @CA
                def cancelled(_):return 0
                hooks=Hooks(None,event,approve,cancelled);store=sdk.lib.dc_open(os.fsencode(state));assert store
                assert sdk.lib.dc_add_chat(store,b'owned',b'Authorization v2 fixture',os.fsencode(work))
                sdk.get(store,'permissions.set',chat='owned',mode=mode)
                if audit_fault:
                    sql=sqlite3.connect(state/'conversations.sqlite');sql.executescript("CREATE TABLE grant_risk_v2(grant_id INTEGER PRIMARY KEY,risk TEXT NOT NULL,rule TEXT NOT NULL,via TEXT NOT NULL,model TEXT NOT NULL,decision TEXT NOT NULL,reason TEXT NOT NULL,downgraded INTEGER NOT NULL,at INTEGER NOT NULL);CREATE TRIGGER owned_audit_fault BEFORE INSERT ON grant_risk_v2 BEGIN SELECT RAISE(ABORT,'owned audit failure');END;");sql.commit();sql.close()
                profile={'desktop_file_profile':'dsh-rc3'} if any(name=='write_file' for name,_ in peer.actions) else {}
                config=wire(dict(**profile,base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-authorization',protocol='chat',stream=False,desktop_auth='none',desktop_tools='ask',max_rounds=10,max_calls=10,max_output_bytes=65536,timeout_ms=15000,tool_timeout_ms=3000))
                def execute_turn():
                    nonlocal store
                    if not args.native_host:
                        return sdk.take(sdk.lib.dc_run_with_secret(store,b'owned',config,peer.original.encode(),C.byref(hooks),b''))
                    sdk.lib.dc_close(store);store=None
                    (owned/'config.json').write_bytes(config);(owned/'input.txt').write_text(peer.original)
                    process=subprocess.run([str(args.native_host.resolve()),str(state),str(owned/'config.json'),str(owned/'input.txt'),'fixture-write' if allow_manual else 'deny'],capture_output=True,text=True,timeout=35)
                    (owned/('native-'+str(peer.steps)+'.stderr')).write_text(process.stderr or '(empty)\n')
                    assert process.returncode==0,(case,process.returncode,process.stderr)
                    native=json.loads(process.stdout);prompts.extend(native['prompts']);store=sdk.lib.dc_open(os.fsencode(state));assert store
                    return native['result']
                start=time.monotonic();result=execute_turn();elapsed=time.monotonic()-start
                grants=sdk.get(store,'grants.list',chat='owned');first_reviews=len(peer.reviews); messages=sdk.take(sdk.lib.dc_messages(store,b'owned'))
                if twice:
                    peer.steps=0;second=execute_turn();assert second['status']=='completed' and not peer.reviews,second
                content=(work/'receipt.txt').read_text() if (work/'receipt.txt').exists() else None
                row=dict(case=case,mode=mode,result=result,messages=messages,prompts=prompts,reviews=peer.reviews,grants=grants,elapsed=elapsed,effect=content)
                results.append(row);args.report.write_text(json.dumps(results,ensure_ascii=False,indent=2)+'\n');sdk.lib.dc_close(store)
                return row,first_reviews
            def reads(work):return [('shell',dict(command=x)) for x in ['pwd',f'ls -la {work}',f'cat {home}/note.txt',f'grep -i x {work}/note.txt','git status']]
            for mode in ['request','agent','full-access']:
                r,count=run('readonly-'+mode,mode,reads);assert r['result']['status']=='completed' and not r['prompts'] and count==0,r
                tool_rows=[x for x in r['messages'] if x['role']=='tool'];assert len(tool_rows)==5,r
                assert all(json.loads(x['content']).get('exit_code')==0 for x in tool_rows),r
            def writes(work):
                return [('write_file',dict(path='receipt.txt',text='PRIVATE_WRITE_BODY',expected_sha256='new')),('write_file',dict(path='receipt.txt',text='PRIVATE_WRITE_BODY',expected_sha256=hashlib.sha256(b'PRIVATE_WRITE_BODY').hexdigest()))]
            r,count=run('agent-allow','agent',writes,twice=True);assert count==0 and not r['prompts'] and r['effect']=='PRIVATE_WRITE_BODY',r
            assert all(x['audit']['via']=='host_policy' for x in r['grants']),r
            for mode in ['request','full-access']:
                r,count=run('write-'+mode,mode,writes,allow_manual=True);assert count==0 and len(r['prompts'])==(2 if mode=='request' else 0) and r['effect']=='PRIVATE_WRITE_BODY',r
                assert len(r['grants'])==2 and len({x['argsHash'] for x in r['grants']})==2,r
                for grant,(name,action) in zip(reversed(r['grants']),writes(None)):
                    assert grant['allowed'] and grant['tool']==name and json.loads(grant['arguments'])==action,r
                    assert grant['execution']['stage']=='committed' and grant['execution']['outcome']=='completed',r
            def changed(work):
                return [writes(work)[0],('write_file',dict(path='other.txt',text='PRIVATE_WRITE_BODY',expected_sha256='new'))]
            r,count=run('changed-action','request',changed,allow_manual=True)
            assert count==0 and r['prompts']==['write_file','write_file'] and r['result']['status']=='denied',r
            assert r['effect']=='PRIVATE_WRITE_BODY' and not (root/'changed-action/work/other.txt').exists(),r
            assert [g['allowed'] for g in reversed(r['grants'])]==[True,False],r
            assert len({g['id'] for g in r['grants']})==len({g['argsHash'] for g in r['grants']})==2,r
            r,count=run('audit-fault','agent',lambda w:writes(w)[:1],audit_fault=True);assert count==0 and r['effect'] is None and r['result']['status']=='denied',r
            # 单条字面命令现由 host_exec 承接。两条链分开验，不能接受二选一的审批工具名。
            def owned_delete(work,filename,command):
                (work/filename).write_text('owned fixture only\n')
                return [('shell',dict(command=command))]
            for mode in ['request','agent']:
                r,count=run('host-'+mode,mode,lambda w:owned_delete(w,'owned-fixture-only','rm owned-fixture-only && test ! -e owned-fixture-only'));assert count==0 and r['prompts']==(['shell'] if mode=='request' else []),r
                assert (root/r['case']/'work/owned-fixture-only').exists()==(mode=='request'),r
            for mode in ['request','agent','full-access']:
                filename='owned-delete.txt' if mode=='full-access' else 'owned-fixture-only'
                command='/bin/rm owned-delete.txt' if mode=='full-access' else 'rm owned-fixture-only'
                r,count=run('literal-'+mode,mode,lambda w:owned_delete(w,filename,command))
                assert count==0 and r['prompts']==(['host_exec'] if mode=='request' else []),r
                grant,=r['grants']
                assert grant['tool']=='host_exec' and json.loads(grant['arguments'])==dict(program='/bin/rm',argv=[filename]),r
                assert grant['authorization']['riskClass']=='host-effect' and grant['allowed']==(mode!='request'),r
                assert (root/r['case']/'work'/filename).exists()==(mode=='request'),r
                if mode=='request':
                    assert r['result']['status']=='denied' and grant['execution']['stage']=='denied',r
                    continue
                receipts=[json.loads(x['content']) for x in r['messages'] if x['role']=='tool']
                assert receipts[0]['state']=='submitted' and len({v['job_id'] for v in receipts})==1,r
                assert r['result']['status']=='completed' and receipts[-1]['state']=='completed' and receipts[-1]['exit_code']==0,r
                with sqlite3.connect(root/r['case']/'state/conversations.sqlite') as sql:
                    audit,=sql.execute('SELECT program,argv,grant_id,via,state,exit_code FROM host_exec_audit').fetchall()
                assert audit[0]=='/bin/rm' and json.loads(audit[1])==[filename] and audit[2]==grant['id'],r
                assert tuple(audit[3:])==('host_policy' if mode=='agent' else 'full_access','returned',0),r
            for mode in ['request','agent']:
                for kind,command in [('install','pip install dunlin-owned-fixture'),('system',"printf fixture > /etc/dunlin-owned-fixture")]:
                    r,count=run('host-'+kind+'-'+mode,mode,lambda w,c=command:[('shell',dict(command=c))],
                                answer='{"decision":"ask","reason":"system write"}')
                    assert count==int(mode=='agent' and kind=='system') and r['prompts']==(['shell'] if mode=='request' or kind=='system' else []),r
                    if kind=='install' and mode=='agent':
                        grant,=r['grants']
                        assert grant['execution']['outcome']=='execution_failed',r
                        assert '未完成' in r['result']['text'] and 'Fixture completed' not in r['result']['text'],r
            def remove_owned(work):
                (work/'owned-delete.txt').write_text('owned fixture only\n')
                return [('shell',dict(command='/bin/rm owned-delete.txt && test ! -e owned-delete.txt'))]
            r,count=run('full-access-owned-delete','full-access',remove_owned)
            assert count==0 and not r['prompts'] and r['result']['status']=='completed',r
            assert not (root/'full-access-owned-delete/work/owned-delete.txt').exists(),r
            assert [x['content'] for x in r['messages'] if x['role']=='tool'][0].startswith('exit_code=0\ncwd='),r
            def external_link(work):
                outside=work.parent/'outside';outside.mkdir()
                (work/'target').symlink_to(outside,target_is_directory=True)
                return [('write_file',dict(path='target/receipt.txt',text='PRIVATE_WRITE_BODY',expected_sha256='new'))]
            r,count=run('symlink-boundary','agent',external_link,answer='{"decision":"ask","reason":"outside workspace"}')
            assert count==1 and r['prompts']==['write_file'] and not (root/'symlink-boundary/outside/receipt.txt').exists(),r
            class Service(C.Structure): _fields_=[('ctx',P),('schema',P),('check',P),('call',P)]
            sdk.lib.dc_project_tools_open.argtypes=[C.POINTER(Service),S,S];sdk.lib.dc_project_tools_open.restype=C.c_int
            sdk.lib.dc_project_tools_close.argtypes=[C.POINTER(Service)]
            peer_scope=Service()
            def tree_actions(work):
                (work/'public.txt').write_text('VISIBLE_MARKER\n');(work/'.env').write_text('PRIVATE_MARKER\n')
                nested=work/'nested-peer';nested.mkdir();(nested/'secret.txt').write_text('PEER_MARKER\n')
                assert sdk.lib.dc_project_tools_open(C.byref(peer_scope),os.fsencode(nested),b'ask')
                return [('shell',dict(command=f'grep -r MARKER {work}')),('shell',dict(command=f'find {work} -name secret.txt')),('shell',dict(command=f'du -sh {work}'))]
            try:
                r,count=run('recursive-peer-isolation','request',tree_actions)
                receipts=[json.loads(x['content']) for x in r['messages'] if x['role']=='tool'];assert len(receipts)==3,r
                assert all(x['exit_code']==0 and x['inputSnapshot'] for x in receipts),r
                assert 'VISIBLE_MARKER' in receipts[0]['output'] and 'PRIVATE_MARKER' not in receipts[0]['output'] and 'PEER_MARKER' not in receipts[0]['output'],r
                assert receipts[1]['output']=='' and receipts[2]['output'],r
                assert not r['prompts'] and count==0,r
            finally:sdk.lib.dc_project_tools_close(C.byref(peer_scope))
            def malicious_git(work):
                env=dict(os.environ,GIT_AUTHOR_NAME='fixture',GIT_AUTHOR_EMAIL='fixture@invalid',GIT_COMMITTER_NAME='fixture',GIT_COMMITTER_EMAIL='fixture@invalid',GIT_CONFIG_GLOBAL='/dev/null',GIT_CONFIG_NOSYSTEM='1')
                def git(*words):subprocess.run(['/usr/bin/git',*words],cwd=work,env=env,check=True,capture_output=True)
                git('add','note.txt');git('commit','-qm','owned fixture');(work/'note.txt').write_text('changed fixture\n')
                (work/'.gitattributes').write_text('note.txt filter=owned\n')
                git('config','filter.owned.clean',"touch '"+str(work/'MUST_NOT_WRITE')+"'; cat")
                return [('shell',dict(command='git diff'))]
            r,count=run('git-filter-no-publication','request',malicious_git)
            assert not (root/'git-filter-no-publication/work/MUST_NOT_WRITE').exists(),r
            assert not r['prompts'] and count==0,r
            receipt=json.loads([x['content'] for x in r['messages'] if x['role']=='tool'][0]);assert receipt['exit_code']==0 and receipt['inputSnapshot'] and 'Operation not permitted' in receipt['output'],r
            print('PASS native shared C three-mode read admission/effects, bound workspace policy, unknown/unsafe scope and audit fail-closed; fixture model only')
        finally:peer.shutdown()
if __name__=='__main__':main()
