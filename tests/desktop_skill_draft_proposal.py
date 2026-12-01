"""Actual provider requests and native editor behavior for explicit private proposals."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import zlib

from desktop_catalog_native_fixture import GtkCatalogControls
from desktop_skill_draft_management import SDK, wire


FIELDS = dict(title='Owned model draft', applicability='When checking this fixture',
              steps=['Inspect a local observation'], checks=['Compare the known result'],
              redactions=['Omit account labels'])
USER = 'SELECTED question: 检查当前结果'
ANSWER = 'SELECTED final: 已核对结果'
P, S = C.c_void_p, C.c_char_p
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Cancel)]


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            if request['model'] == 'owned-seed':
                message, finish = self.seed_response(request)
            else:
                peer.calls.append((self.path, self.headers.get('Authorization'), request))
                assert self.path == '/v1/chat/completions', self.path
                assert request['model'] == 'owned-proposal', request
                assert request.get('max_tokens',request.get('max_completion_tokens'))==1536, request
                assert [item['role'] for item in request['messages']] == ['system','user'], request
                assert json.loads(request['messages'][1]['content']) == dict(user=USER, assistant=ANSWER), request
                assert not request.get('tools') and 'tool_choice' not in request, request
                assert 'image_url' not in json.dumps(request) and 'data:image' not in json.dumps(request), request
                assert 'PRIVATE_' not in json.dumps(request), request
                if peer.reject:
                    self.send_error(503)
                    return
                if peer.pause:
                    peer.started.set()
                    assert peer.release.wait(10)
                message, finish = dict(role='assistant', content=peer.output), 'stop'
            data = wire(dict(choices=[dict(index=0, finish_reason=finish, message=message)]))
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass
        except Exception as error:
            peer.errors.append(repr(error))
            self.send_error(500)

    def seed_response(self, request):
        last = request['messages'][-1]
        if last['role'] == 'tool':
            assert 'PRIVATE_TOOL_EFFECT' in last['content']
            return dict(role='assistant', content=ANSWER), 'stop'
        text = last.get('content')
        if isinstance(text, list):
            text, = [part['text'] for part in text if part['type']=='text']
            if text.startswith(USER+'\n\n'):
                assert any(part['type']=='image_url' for part in last['content']), last
                assert 'PRIVATE_ATTACHMENT.png' in text, text
                self.server.image_seen = True
                text = USER
        if text == USER and request.get('tools'):
            return dict(role='assistant', content=None, tool_calls=[dict(
                id='PRIVATE_TOOL_RECEIPT', type='function', function=dict(
                    name='read', arguments=json.dumps(dict(file_path='PRIVATE_TOOL_FILE.txt'))))]), 'tool_calls'
        return dict(role='assistant', content=ANSWER if text == USER else 'PRIVATE_EARLIER_REPLY'), 'stop'


def seed(sdk, db, work, endpoint, native):
    chat = b'owned-proposal-source'
    assert sdk.lib.dc_add_chat(db, chat, b'Owned proposal source', os.fsencode(work))
    (work/'PRIVATE_TOOL_FILE.txt').write_text('PRIVATE_TOOL_EFFECT')
    settings = wire(dict(base_url=endpoint, model='owned-seed', protocol='chat', stream=False,
                         desktop_tools='ask', desktop_input_modalities=['text','image']))
    previous = sdk.take(sdk.lib.dc_run(db, chat, settings, b'PRIVATE_EARLIER_QUESTION', None))
    assert previous['status']=='completed', previous
    stage = sdk.lib.dc_attachment_stage
    stage.argtypes, stage.restype = [P,S,S,S,S,C.c_int,P,C.c_size_t],P
    run = sdk.lib.dc_run_message_with_secret
    run.argtypes, run.restype = [P,S,S,S,P,S,S,C.POINTER(C.c_int)],P

    def chunk(kind, data):
        return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))

    image = b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1,1,8,6,0,0,0))+\
        chunk(b'IDAT',zlib.compress(b'\0\x17\x2a\x63\xff'))+chunk(b'IEND',b'')
    attachment = sdk.take(stage(db,chat,None,b'PRIVATE_ATTACHMENT.png',b'file',1,image,len(image)))
    assert attachment['ok'],attachment
    delivered = C.c_int()
    outcome = sdk.take(run(db,chat,settings,USER.encode(),None,b'',attachment['data']['id'].encode(),
                           C.byref(delivered)))
    assert outcome['status']=='completed' and delivered.value==1,(outcome,delivered.value)
    last = sdk.take(sdk.lib.dc_messages(db,chat))[-1]
    assert last['content'] == ANSWER, last
    source = dict(chat=chat.decode(), sequence=last['sequence'], sourceHash=last['sourceHash'])
    draft = sdk.get(db,'skills.drafts.create',**source)
    assert draft['source']['toolCalls']==1, draft
    profile = dict(id='owned-proposal', name='Owned proposal model', endpoint=endpoint, model='owned-proposal',
                   maxOutput=2048, protocolName='chat', systemPrompt='PRIVATE_OMIT_PROFILE_PROMPT',
                   authentication='none' if native else 'bearer')
    registry = sdk.get(db,'config.save',revision=0,models=[profile],providers=[])
    return draft, profile, registry['revision']


def verify(sdk, db, draft, profile, revision, peer):
    sdk.lib.dc_open_agent_worker.argtypes, sdk.lib.dc_open_agent_worker.restype = [P],P
    native = sdk.lib.dc_skill_draft_propose
    native.argtypes, native.restype = [P,S,C.c_int64,S,C.c_int64,S,C.POINTER(Hooks)],P
    work = sdk.lib.dc_open_agent_worker(db)
    assert work
    proposal = draft['id'].encode()
    model = profile['id'].encode()
    call_revision = revision

    def run(base=draft['revision'], config=None, secret=b'test-owned-key', hooks=None):
        return sdk.take(native(work,proposal,base,model,call_revision if config is None else config,secret,hooks))

    def reject(result,error):
        assert not result['ok'] and result['error']==error and 'data' not in result,result

    try:
        chat = draft['source']['chat']
        large_request = wire(dict(base_url=profile['endpoint'],model='owned-seed',protocol='chat',
                                  stream=False,desktop_tools='noTools',desktop_input_modalities=['text','image']))
        long_turn = sdk.take(sdk.lib.dc_run(db,chat.encode(),large_request,b'Z'*16385,None))
        assert long_turn['status']=='completed',long_turn
        message = sdk.take(sdk.lib.dc_messages(db,chat.encode()))[-1]
        long_draft = sdk.get(db,'skills.drafts.create',chat=chat,sequence=message['sequence'],
                             sourceHash=message['sourceHash'])
        oversized = sdk.take(native(work,long_draft['id'].encode(),long_draft['revision'],model,
                                    revision,b'test-owned-key',None))
        reject(oversized,'skill_draft_proposal_text_unavailable')
        reject(run(config=revision+1),'skill_draft_model_changed')
        reject(run(base=draft['revision']+1),'skill_draft_changed')
        reject(run(secret=None),'skill_draft_model_credential_unavailable')
        stop = threading.Event()
        callback = Cancel(lambda _: int(stop.is_set()))
        hooks = Hooks(None,None,None,callback)
        stop.set()
        reject(run(hooks=C.byref(hooks)),'skill_draft_proposal_cancelled')
        assert not peer.calls
        result = run()
        assert result==dict(ok=True,data=FIELDS),result
        assert peer.calls[-1][1]=='Bearer test-owned-key'
        assert sdk.get(db,'skills.drafts.get',id=draft['id'])==draft
        assert not sdk.get(db,'skills.list',scope='global',scopeID='')
        for bad in ('not JSON', json.dumps(dict(FIELDS, unexpected='field')),
                    json.dumps(dict(FIELDS, steps=[])), wire(FIELDS).decode()+'{}',
                    wire(FIELDS).decode().replace('"title":','"title":"duplicate","title":'),
                    json.dumps(dict(FIELDS,title='x'*129))):
            peer.output = bad
            reject(run(),'invalid_skill_draft_proposal_reply')
        peer.output = wire(FIELDS).decode()
        peer.reject = True
        previous = len(peer.calls)
        reject(run(),'skill_draft_proposal_provider_failed')
        assert len(peer.calls)==previous+1
        peer.reject = False

        def race(base, mutate, error, hooks=None):
            peer.started.clear()
            peer.release.clear()
            peer.pause = True
            result = []
            thread = threading.Thread(target=lambda: result.append(run(base=base,hooks=hooks)))
            thread.start()
            try:
                assert peer.started.wait(10)
                mutate()
            finally:
                peer.release.set()
                thread.join(25)
                peer.pause = False
            assert len(result)==1,result
            reject(result[0],error)

        stop.clear()
        race(draft['revision'],stop.set,'skill_draft_proposal_cancelled',C.byref(hooks))
        race(draft['revision'],lambda:sdk.get(db,'chats.update',id=chat,field='archived',value=True),
             'skill_draft_source_unavailable')
        sdk.get(db,'chats.update',id=chat,field='archived',value=False)
        race(draft['revision'],lambda:sdk.get(db,'config.save',revision=revision,
             models=[dict(profile,name='Owned renamed model')],providers=[]),'skill_draft_model_changed')
        call_revision += 1
        edited = []
        def edit():
            edited.append(sdk.get(db,'skills.drafts.update',id=draft['id'],revision=draft['revision'],
                                  **dict(FIELDS,title='Owned concurrent manual edit')))
        race(draft['revision'],edit,'skill_draft_changed')
        assert sdk.get(db,'skills.drafts.get',id=draft['id'])==edited[0]
        sdk.get(db,'skills.drafts.approve',id=draft['id'],revision=edited[0]['revision'])
        previous = len(peer.calls)
        reject(run(base=edited[0]['revision']),'skill_draft_changed')
        assert len(peer.calls)==previous and not peer.errors,peer.errors
    finally:
        sdk.lib.dc_close(work)


def gui(peer, root, backend, binary, log, draft):
    config = dict(os.environ, HOME=str(root/'home'), XDG_CONFIG_HOME=str(root/'config'),
                  XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
                  GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    command = [str(binary), '--data-dir', str(root/'data')]
    if backend == 'macos':
        command.extend(('--draft', draft['id']))
    with log.open('wb') as output:
        process = subprocess.Popen(command, env=config, stdout=output, stderr=output)
        try:
            if backend == 'macos':
                assert process.wait(timeout=75)==0
                assert len(peer.calls)==2
                return
            assert backend == 'gtk'
            controls = GtkCatalogControls(process)
            controls.click('设置…')
            controls.click('Skills')
            controls.click('私有草稿…')
            draft_window, editor, approval = '私有 Skill 草稿','Skill 草稿','发送所选回合的文字？'
            controls.click('打开',dialog=draft_window)
            controls.click('生成拟稿…',dialog=editor)
            controls.click('取消',dialog=approval)
            assert not peer.calls
            peer.pause = True
            controls.click('生成拟稿…',dialog=editor)
            controls.click('发送并拟稿',dialog=approval)
            try:
                assert peer.started.wait(10)
                controls.click('取消拟稿',dialog=editor)
            finally:
                peer.release.set()
                peer.pause = False
            controls.find('已取消拟稿。',dialog=editor)
            assert len(peer.calls)==1
            controls.click('生成拟稿…',dialog=editor)
            controls.click('发送并拟稿',dialog=approval)
            controls.find('拟稿已填入。请检查内容后保存。',dialog=editor)
            assert len(peer.calls)==2
            controls.click('关闭',dialog=editor)
            controls.find('未命名草稿',dialog=draft_window)
            controls.click('打开',dialog=draft_window)
            controls.click('生成拟稿…',dialog=editor)
            controls.click('发送并拟稿',dialog=approval)
            controls.find('拟稿已填入。请检查内容后保存。',dialog=editor)
            controls.click('保存草稿',dialog=editor)
            controls.find('草稿已保存。',dialog=editor)
            controls.click('关闭',dialog=editor)
            controls.find(FIELDS['title'],dialog=draft_window)
            assert len(peer.calls)==3
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)


def main():
    sdk = SDK(sys.argv[1])
    backend = sys.argv[2]
    if backend=='baseline':
        assert not hasattr(sdk.lib,'dc_skill_draft_propose')
        print('Observed pre-change API missing')
        return
    with tempfile.TemporaryDirectory(prefix='dunlin-draft-proposal-') as path, Server(('127.0.0.1',0),Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever,daemon=True)
        peer.calls, peer.errors = [], []
        peer.image_seen = False
        peer.output, peer.reject, peer.pause = wire(FIELDS).decode(), False, False
        peer.started, peer.release = threading.Event(), threading.Event()
        thread.start()
        try:
            root = Path(path)
            state, home, work = root/'data', root/'home', root/'work'
            for folder in (state,home,work):
                folder.mkdir(mode=0o700)
            native = backend in ('gtk','macos')
            if native:
                identities = sdk.lib.dc_identity_open(os.fsencode(state))
                assert identities
                try:
                    listing = sdk.take(sdk.lib.dc_identity_request(identities,b'{"op":"list"}'))
                    assert listing['ok'],listing
                    selected, = [item for item in listing['data'] if item['selected']]
                    state = Path(selected['directory'])
                finally:
                    sdk.lib.dc_identity_close(identities)
            db = sdk.lib.dc_open(os.fsencode(state))
            assert db
            try:
                draft, profile, revision = seed(sdk,db,work,'http://127.0.0.1:{}/v1'.format(peer.server_port),native)
                if not native:
                    verify(sdk,db,draft,profile,revision,peer)
            finally:
                sdk.lib.dc_close(db)
            if native:
                gui(peer,root,backend,Path(sys.argv[3]).resolve(),Path(sys.argv[4]).resolve(),draft)
                db = sdk.lib.dc_open(os.fsencode(state))
                assert db
                try:
                    saved = sdk.get(db,'skills.drafts.get',id=draft['id'])
                    assert saved['revision']==draft['revision']+1 and not saved['approved'],saved
                    assert all(saved[key]==expected for key,expected in FIELDS.items()),saved
                    assert not sdk.get(db,'skills.list',scope='global',scopeID='')
                finally:
                    sdk.lib.dc_close(db)
            assert not peer.errors and peer.image_seen,peer.errors
        finally:
            peer.shutdown()
            thread.join()
    print('PASS {} explicit source-only model proposal and private editor save boundary'.format(backend))


if __name__=='__main__':
    main()
