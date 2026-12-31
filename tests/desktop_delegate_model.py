"""Verify explicitly selected model routes through the normal delegate tool."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Load = C.CFUNCTYPE(C.c_int, P, S, C.POINTER(P))


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', Approve), ('cancelled', P)]


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', Load), ('save', P)]


def tool(name, arguments):
    return dict(role='assistant', tool_calls=[dict(id='fixture-'+name, type='function',
                function=dict(name=name, arguments=json.dumps(arguments)))])


def main(sdk_path):
    sdk = SDK(sdk_path)
    run = sdk.lib.dc_agent_execute_with_vault
    run.argtypes, run.restype = [P, S, S, S, C.POINTER(Hooks), C.POINTER(Vault)], P
    sdk.lib.dc_open_agent_worker.argtypes, sdk.lib.dc_open_agent_worker.restype = [P], P
    allocator = C.CDLL(None)
    allocator.strdup.argtypes, allocator.strdup.restype = [S], P
    revision = 0
    approvals, lookups, requests, errors = [], [], [], []
    mode = ''

    class Peer(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            requests.append((self.path, body, self.headers.get('Authorization')))
            message = body['messages'][-1]
            answer = dict(role='assistant', content='Owned model finished')
            if message.get('content') == 'Owned delegated step' and mode=='effect':
                answer = tool('write_file', dict(path='blocked.txt', text='owned', expected_sha256='new'))
            elif message.get('content') == 'Exercise delegate':
                answer = tool('list_agent_models', {'offset':20} if mode=='page' else {})
            elif body['model']=='parent-wire' and message.get('tool_call_id')=='fixture-list_agent_models':
                try:
                    catalog = json.loads(message['content'])
                    assert catalog['revision']==revision
                    page = models[20:] if mode=='page' else models[:20]
                    expected = [row['id'] for row in page]
                    assert [row['profile'] for row in catalog['models']]==expected
                    assert catalog.get('next_offset')==(None if mode=='page' else 20)
                    assert all(set(row)=={'profile','name'} for row in catalog['models'])
                    assert 'credential' not in message['content'] and 'http' not in message['content']
                except (ValueError, KeyError, AssertionError):
                    errors.append('No valid projected catalog in the parent result')
                args = dict(task='Owned delegated step')
                if mode!='inherit':
                    args.update(profile='missing' if mode=='missing' else 'child',
                                revision=revision-1 if mode=='stale' else revision)
                if mode!='page':
                    answer = tool('delegate_agent', args)
            payload = wire(dict(choices=[dict(index=0,message=answer,
                finish_reason='tool_calls' if 'tool_calls' in answer else 'stop')]))
            self.send_response(200)
            self.send_header('Content-Type','application/json')
            self.send_header('Content-Length',str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    def change_route():
        nonlocal revision
        replacement = [dict(row,endpoint=origin+'/unapproved/v1')
                       if row['id']=='child' else row for row in models]
        revision = sdk.get(writer,'config.save',revision=revision,models=replacement,providers=[])['revision']

    @Approve
    def approve(_, name, payload):
        action = name.decode()
        approvals.append((action,json.loads(payload)))
        if action=='delegate_agent' and mode=='changed':
            try:
                change_route()
            except Exception as error:
                errors.append(str(error))
                return 0
        return int(action!='write_file' and mode!='denied')

    @Load
    def load(_, reference, out):
        lookups.append(reference.decode())
        if mode=='changed-vault':
            try:
                change_route()
            except Exception as error:
                errors.append(str(error))
                return 0
        out[0] = allocator.strdup(b'child-test-token') if reference==b'child-ref' else None
        return 1

    hooks, vault = Hooks(None,None,approve,None), Vault(None,load,None)
    with tempfile.TemporaryDirectory(prefix='dunlin-delegate-model-') as folder, http.server.HTTPServer(('127.0.0.1',0), Peer) as peer:
        root = Path(folder)
        state, work = root/'state', root/'work'
        state.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        origin = 'http://127.0.0.1:{}'.format(peer.server_port)
        models = [dict(id=name,name=name,model=name+'-wire',endpoint=origin+'/'+name+'/v1',
                       protocolName='chat',authentication='bearer',credentialID=name+'-ref',maxOutput=256)
                  for name in ('parent','child','missing')]
        models += [dict(models[0],id='extra-'+str(i),name='Extra '+str(i)) for i in range(19)]
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        writer = sdk.lib.dc_open_agent_worker(db)
        assert writer
        thread = threading.Thread(target=peer.serve_forever,daemon=True)
        thread.start()
        try:
            revision = sdk.get(db,'config.save',revision=0,models=models,providers=[])['revision']
            sdk.get(db,'projects.create',id='owned',name='Owned',path=str(work),
                    instructions='',model='parent',policy='ask',context=[])
            for mode in ('page','selected','inherit','effect','denied','stale','missing','changed','changed-vault'):
                requests.clear()
                approvals.clear()
                lookups.clear()
                sdk.get(db,'agents.create',id=mode,project='owned',task='Exercise delegate',
                        model='parent',revision=revision)
                offered_revision = revision
                config = sdk.get(db,'config.model',id='parent',revision=revision)
                config.update(stream=False,desktop_tools='ask',max_tokens=96)
                if sys.platform == 'darwin':
                    # 跨模型路由必须保留父任务明确选用的文件工具，但不能继承父批准。
                    config['desktop_file_profile'] = 'dsh-rc3'
                outcome = sdk.take(run(db,mode.encode(),wire(config),b'parent-test-token',C.byref(hooks),C.byref(vault)))
                assert not errors, errors
                if mode=='page':
                    assert outcome['status']=='completed' and len(requests)==2 and not approvals and not lookups
                    continue
                expected_status = ('completed' if mode in ('selected','inherit','effect') else
                                   'denied' if mode=='denied' else 'failed')
                assert outcome['status']==expected_status,(mode,outcome)
                children = [row for row in sdk.get(db,'agents.list',project='owned') if row['parent']==mode]
                assert approvals and approvals[0][0]=='delegate_agent',approvals
                args = dict(task='Owned delegated step')
                if mode!='inherit':
                    args.update(profile='missing' if mode=='missing' else 'child',
                                revision=offered_revision-(mode=='stale'))
                assert approvals[0][1]==args
                assert not (work/'blocked.txt').exists()
                if mode in ('selected','inherit','effect'):
                    profile = 'parent' if mode=='inherit' else 'child'
                    path, body, auth = requests[2]
                    assert len(requests)==4, (mode,[(url,data['model'],data['messages'][-1].get('tool_call_id'))
                                                   for url,data,_ in requests],approvals,lookups)
                    assert (path,body['model'],body['max_tokens'])==('/'+profile+'/v1/chat/completions',profile+'-wire',96)
                    assert auth=='Bearer '+profile+'-test-token'
                    assert lookups==(['child-ref'] if profile=='child' else [])
                    assert len(children)==1 and children[0]['model']==profile
                    assert children[0]['state']==('failed' if mode=='effect' else 'succeeded'),children
                    expected = ['delegate_agent','write_file'] if mode=='effect' else ['delegate_agent']
                    assert [name for name,_ in approvals]==expected
                    if sys.platform == 'darwin' and mode == 'effect':
                        assert 'write_file' in {t['function']['name'] for t in body['tools']}
                        assert approvals[1][1] == dict(path='blocked.txt', text='owned', expected_sha256='new')
                        grant, = sdk.get(db, 'grants.list', chat=children[0]['chat'])
                        assert grant['tool'] == 'write_file' and not grant['allowed']
                        assert json.loads(grant['arguments']) == approvals[1][1]
                        assert grant['execution']['stage'] == 'denied' and '任务未完成' in outcome['text']
                else:
                    assert len(requests)==2 and not children, (mode,len(requests),children)
                    expected = {'missing':['missing-ref'],'changed-vault':['child-ref']}.get(mode,[])
                    assert lookups==expected, (mode,lookups)
                    assert all(path=='/parent/v1/chat/completions' and auth=='Bearer parent-test-token'
                               for path,_,auth in requests)
                    if mode=='changed':
                        revision = sdk.get(writer,'config.save',revision=revision,models=models,providers=[])['revision']
        finally:
            sdk.lib.dc_close(writer)
            sdk.lib.dc_close(db)
            peer.shutdown()
            thread.join()
    print('PASS direct delegation selects a pinned profile and separate credential; default, denied, stale, missing and changed routes preserve approval and no replay boundaries')


if __name__=='__main__':
    main(sys.argv[1])
