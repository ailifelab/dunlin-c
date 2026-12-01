"""Persisted local model opt-in, epoch fencing and native pump integration."""

import ctypes as C
import json
import os
from pathlib import Path
import tempfile

from desktop_fixture_sqlite import connect as fixture_connect
from desktop_local_embedding import Cancel, I, P, S, answer, declare, fake_key, model, sample, server

Request = C.CFUNCTYPE(P,P,I,S)
Release = C.CFUNCTYPE(None,P,P)
Embed = C.CFUNCTYPE(I,P,P,S,P)


class Callbacks(C.Structure):
    _fields_ = [('request',Request),('release',Release),('embed',Embed),('cancelled',Cancel)]


open_store = declare('dc_open',[S],P)
close = declare('dc_close',[P],None)
bind = declare('dc_bind_identity',[P,S],I)
release = declare('dc_free',[P],None)
knowledge = declare('dc_knowledge_call',[P,S],P)
vector = declare('dc_knowledge_vector_call',[P,S],P)
workspace = declare('dc_workspace_request',[P,S],P)
advance = declare('dc_local_index_tick',[C.POINTER(Callbacks),P,S,C.POINTER(I)],I)
DISABLED, PUBLISHED, PAUSED, CANCELLED, STALE, EMBED_FAILED = 0,3,5,6,7,9


class Host:
    def __init__(self, root):
        self.root = root
        self.store = open_store(os.fsencode(root))
        assert self.store and bind(self.store,b'owner')
        self.interpose = None
        self.error = None
        self.cancel = False
        self.callbacks = Callbacks(Request(self.invoke), Release(lambda _, raw: release(raw)),
                                   Embed(), Cancel(lambda _: self.cancel))

    def invoke(self, _, is_vector, raw):
        try:
            if self.interpose and json.loads(raw)['op'] == 'local.commit':
                self.interpose()
            return (vector if is_vector else knowledge)(self.store,raw)
        except BaseException as ex:
            self.error = ex
            return None

    def call(self, op, *, api=vector, error=None, **fields):
        raw = api(self.store,json.dumps(dict(op=op,**fields)).encode())
        assert raw
        try:
            result = json.loads(C.string_at(raw))
        finally:
            release(raw)
        if error:
            assert result == {'ok':False,'error':error}, result
        else:
            assert result['ok'], (op,result)
        return result.get('data')

    def pump(self, expected, transport=0, bearer=fake_key):
        http = I(-1)
        assert advance(C.byref(self.callbacks),None,bearer,C.byref(http)) == expected
        assert self.error is None and http.value == transport, (self.error,http.value)

    def read(self):
        return self.call('read',node='doc:chunk:0',scope='global',scopeID='')


with tempfile.TemporaryDirectory(prefix='dunlin-local-index-host-') as root, server() as listener:
    host = Host(root)
    try:
        config = dict(enabled=True, wireModel=model.decode(), version='fixture@1',
                      port=listener.server_port, ipv6=False, dimensions=2)
        add = dict(id='doc',name='Fixture',text=sample.decode(),scope='global',scopeID='')
        host.call('knowledge.add',api=knowledge,**add)
        assert host.call('local.settings') == {'enabled':False,'epoch':0}
        host.pump(DISABLED)
        assert not listener.observed
        host.call('local.settings',api=workspace,error='unsupported_operation')
        host.call('local.configure',**dict(config,bearer=fake_key.decode()),error='invalid_local_embedding')
        host.call('local.configure',**dict(config,port=65536),error='invalid_local_embedding')
        host.call('local.configure',**dict(config,wireModel='http://bad host/'),error='invalid_local_embedding')
        saved = host.call('local.configure',**config)
        assert saved['enabled'] and saved['epoch']==1 and saved['generation']==1
        assert saved['model'].startswith('local/') and saved['wireModel']==model.decode()
        host.call('local.next',epoch=0,error='stale_vector_job')
        host.call('knowledge.index.pause',api=knowledge,value=True)
        host.pump(PAUSED)
        assert not listener.observed
        host.call('knowledge.index.pause',api=knowledge,value=False)
        initial_epoch = host.call('local.settings')['epoch']
        assert initial_epoch == 3
        host.cancel = True
        host.pump(CANCELLED)
        host.cancel = False
        answer(listener,status=401)
        host.pump(EMBED_FAILED,transport=4)
        job = host.call('local.next',epoch=initial_epoch)
        assert job['text']==sample.decode()

        def pause_and_resume():
            host.call('knowledge.index.pause',api=knowledge,value=True)
            host.call('knowledge.index.pause',api=knowledge,value=False)

        def rotate():
            host.call('local.configure',enabled=False)
            adopted = host.call('local.configure',**config)
            assert adopted['generation']==saved['generation'] and adopted['epoch']==initial_epoch+4

        answer(listener)
        host.interpose = pause_and_resume
        host.pump(STALE)
        assert host.call('local.next',epoch=initial_epoch+2)==job
        host.interpose = rotate
        host.pump(STALE)
        host.interpose = None
        assert host.call('local.next',epoch=initial_epoch+4)==job
        host.pump(PUBLISHED)
        assert host.read()['vector']==[0.5,-1.25]
        assert listener.observed[-1][1]=='Bearer '+fake_key.decode()
        print('PASS default off, bounded route, native HTTP retry and disable/re-enable fence')

        db_name = str(Path(root)/'conversations.sqlite')
        with fixture_connect(db_name) as db:
            row = db.execute("SELECT value FROM knowledge_meta WHERE key='local_embedding'").fetchall()[0][0]
            assert fake_key.decode() not in row and sample.decode() not in row
            db.execute("CREATE TRIGGER stop_new_settings BEFORE INSERT ON knowledge_meta"
                       " WHEN NEW.key='local_embedding' BEGIN SELECT RAISE(ABORT,'fixture failure'); END")
        host.call('local.configure',**dict(config,version='fixture@2'),error='storage_error')
        assert host.call('local.settings')['generation']==1 and host.read()['vector']==[0.5,-1.25]
        with fixture_connect(db_name) as db:
            db.execute("DROP TRIGGER stop_new_settings")

        close(host.store)
        host = Host(root)
        assert host.call('local.settings')['epoch']==initial_epoch+4 and host.read()['vector']==[0.5,-1.25]
        updated = host.call('local.configure',**dict(config,version='fixture@2'))
        assert updated['generation']==2 and updated['model']!=saved['model']
        host.call('read',node='doc:chunk:0',scope='global',scopeID='',error='vector_not_found')
        host.pump(PUBLISHED)
        assert host.read()['generation']==2
        host.call('local.configure',enabled=False)
        count = len(listener.observed)
        host.pump(DISABLED)
        assert len(listener.observed)==count
        print('PASS no stored credential, atomic config rollback, reload, version change and disabled silence')

        host.call('local.configure', **dict(config,requiresBearer="yes"), error='invalid_local_embedding')
        assert host.call('local.configure', **dict(config,requiresBearer=True))['requiresBearer'] is True
        host.pump(EMBED_FAILED,transport=4,bearer=None)
        assert len(listener.observed)==count
        host.pump(PUBLISHED)
        assert listener.observed[-1][1]=='Bearer '+fake_key.decode()
        assert host.call('local.configure', **dict(config,requiresBearer=False))['requiresBearer'] is False
        host.call('knowledge.add',api=knowledge,**dict(add,id='anonymous'))
        host.pump(PUBLISHED)
        assert listener.observed[-1][1] is None
        print('PASS auth policy blocks missing required credentials and explicit anonymous mode drops a supplied token')

    finally:
        close(host.store)
