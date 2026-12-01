"""Pinned upstream plugin in the native Node worker, with an owned loopback only."""
import ctypes as C
import json
import os
import shutil
import subprocess
from pathlib import Path
import sys
import tempfile
import time
import urllib.error
import urllib.request

P, S = C.c_void_p, C.c_char_p
NATIVE = C.CFUNCTYPE(P,P,S,P)
PROVIDERS = {'our-free-model'}


def encoded(value):
    return json.dumps(value,ensure_ascii=False).encode()


class Worker:
    def __init__(self, sdk, assets, hosts, home, node):
        self.lib = C.CDLL(str(sdk))
        for name, args, result in (
            ('dc_worker_open',[S,P,C.POINTER(P)],P),
            ('dc_worker_call',[P,S,S,P],P), ('dc_worker_close',[P],None),
            ('dc_worker_call_native',[P,S,S,P,NATIVE,P],P),
            ('dc_free',[P],None),
            ('dc_ofm_read_settings',[S,S,C.POINTER(P),C.POINTER(P)],C.c_int),
            ('dc_ofm_free_key',[P],None),
        ):
            method = getattr(self.lib,name)
            method.argtypes,method.restype = args,result
        details = P()
        config = dict(executable=str(node),home=str(home),nativeBridge=True,timeoutMs=16000,
                      args=[str(hosts/'worker.mjs'),str(assets/'compat/dsh'),str(assets/'toolchain')])
        self.worker = self.lib.dc_worker_open(encoded(config),None,C.byref(details))
        try:
            assert self.worker,C.string_at(details) if details else 'Cannot start compatibility worker'
        finally:
            self.lib.dc_free(details)

    def command(self, method, **fields):
        raw = self.lib.dc_worker_call(self.worker,method.encode(),encoded(fields),None)
        try:
            return json.loads(C.string_at(raw))
        finally:
            self.lib.dc_free(raw)

    def call(self, method, **fields):
        response = self.command(method,**fields)
        assert response['ok'],response.get('error')
        return response.get('data')

    def projected_native_provider(self):
        runtime = C.CDLL(None)
        runtime.strdup.argtypes,runtime.strdup.restype = [S],P
        observed = []

        @NATIVE
        def dispatch(_, request, hooks):
            method = json.loads(request)['method']
            observed.append(method)
            response = dict(ok=False,error='owned_fixture_refusal')
            if method=='helper.models':
                response = dict(ok=True,data=[dict(id='native-owned',name='Native fixture',capabilities=[])])
            return runtime.strdup(encoded(response))

        args = dict(plugin='owned-probe',command='owned-probe:where-native',arguments={},nativeCall='owned-projection')
        raw = self.lib.dc_worker_call_native(self.worker,b'plugins.command',encoded(args),None,dispatch,None)
        try:
            result = json.loads(C.string_at(raw))
        finally:
            self.lib.dc_free(raw)
        assert result['ok'],result
        assert observed==['helper.models'],observed
        return result['data']

    def close(self):
        self.lib.dc_worker_close(self.worker)

    def read_key(self, settings, port):
        return read_key(self.lib,settings,port)


def read_key(library, settings, port):
    endpoint, key = P(), P()
    address = 'http://127.0.0.1:{}/v1'.format(port)
    try:
        status = library.dc_ofm_read_settings(os.fsencode(settings),address.encode(),C.byref(endpoint),C.byref(key))
        assert status==0,status
        assert C.string_at(endpoint)==address.encode()
        token = C.string_at(key).decode()
        assert token.startswith('ofm-')
        return address,token
    finally:
        library.dc_free(endpoint)
        library.dc_ofm_free_key(key)


def model_status(base, token=None):
    headers = {'Authorization':'Bearer '+token} if token else {}
    request = urllib.request.Request(base+'/models',headers=headers)
    try:
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(request,timeout=2) as response:
            return response.status,json.load(response)
    except urllib.error.HTTPError as error:
        return error.code,None
    except (OSError,urllib.error.URLError):
        return 0,None


def seed_probe(directory):
    directory.mkdir(mode=0o700)
    (directory/'package.json').write_text('{"name":"owned-compat-registry","version":"1.0.0","type":"module","main":"index.js"}')
    (directory/'index.js').write_text("""
export const inject=['llm','dunlin'];
export function apply(ctx){
  const adapter={
   providerInfo(id){return {id,name:'Owned test adapter'}},
   providerRetryPolicy(){return undefined},
   async listModels(provider){return [{provider,id:'owned-model',name:'Owned model'}]},
  };
  let reserved=false;
  try {ctx.llm.registerAdapter(['dunlin-native'],adapter)} catch(error) {
    if(error?.code!=='DUNLIN_RESERVED_PROVIDER')throw error;
    reserved=true;
  }
  const registration=ctx.llm.registerAdapter(['owned-probe'],adapter);
  let replacementRefused=false;
  try {registration.replace(['owned-probe','dunlin-native'])} catch(error) {
    if(error?.code!=='DUNLIN_RESERVED_PROVIDER')throw error;
    replacementRefused=true;
  }
  ctx.dunlin.registerCommand(ctx,'where',async()=>({
    reserved,replacementRefused,
    providers:ctx.llm.listProviders().map(p=>p.id),
    models:await ctx.llm.listModels('owned-probe')
  }));
  ctx.dunlin.registerCommand(ctx,'where-native',async()=>{
    const providers=ctx.llm.listProviders().map(p=>p.id);
    const models=await ctx.llm.listModels('dunlin-native');
    let unrelated=false;
    try {await ctx.llm.listModels('owned-probe')} catch {unrelated=true}
    return {providers,models,unrelated};
  });
}
""")


def desktop_package(sdk_path, assets, source, node, live_args=None):
    from desktop_skill_draft_management import SDK
    sdk=SDK(sdk_path)
    for name,args,result in (
        ('dc_extensions_call',[P,S,P],P),
        ('dc_ofm_read_settings',[S,S,C.POINTER(P),C.POINTER(P)],C.c_int),
        ('dc_ofm_free_key',[P],None)
    ):
        fn=getattr(sdk.lib,name)
        fn.argtypes,fn.restype=args,result
    with tempfile.TemporaryDirectory(prefix='dunlin-ofm-package-') as directory:
        task=Path(directory)
        data,workspace=task/'data',task/'work'
        data.mkdir(mode=0o700)
        workspace.mkdir(mode=0o700)
        glibc=os.environ.get('DUNLIN_TEST_GLIBC_DEB')
        if glibc:
            arch = {'aarch64': 'arm64', 'x86_64': 'amd64'}[os.uname().machine]
            compatibility=data/'Compatibility'
            compatibility.mkdir(mode=0o700)
            cache=compatibility/'dsh'
            cache.mkdir(mode=0o700)
            archive=cache/('libc6_2.39-0ubuntu8.12_'+arch+'.deb')
            shutil.copyfile(glibc,str(archive))
            archive.chmod(0o600)
        db=sdk.lib.dc_open(os.fsencode(data))
        assert db

        def command(op,**fields):
            return sdk.take(sdk.lib.dc_extensions_call(db,encoded(dict(op=op,**fields)),None))

        def get(op,**fields):
            reply=command(op,**fields)
            assert reply['ok'],(op,reply.get('error'))
            return reply.get('data')

        try:
            assert sdk.lib.dc_add_chat(db,b'owned',b'Owned OFM host chat',os.fsencode(workspace))
            before=sdk.get(db,'config.list')
            get('extensions.assets',path=str(assets))
            get('compat.enable',node=str(node))
            home=data/'Compatibility'/'dsh'/'.dsh'/'our-free-model'
            home.mkdir(mode=0o700)
            settings=home/'settings.json'
            settings.write_bytes(encoded(dict(forward=dict(enabled=True,host='127.0.0.1',port=0,
                                                            lan=dict(enabled=False)))))
            settings.chmod(0o600)

            installed,=[row for row in get('extensions.import',path=str(source)) if row['package']=='dsh-our-free-model']
            ref={k:installed[k] for k in ('source','package','version')}
            assert not installed['active'] and not installed['enabled']
            assert not command('extensions.bind',**ref,enabled=True,acceptHostPermissions=False)['ok']
            rows=get('extensions.bind',**ref,enabled=True,acceptHostPermissions=True)
            assert any(row['active'] for row in rows if row['runtimeID']==installed['runtimeID'])

            def plugin_http(path, method='GET'):
                return get('extensions.command',**ref,chat='owned',command='http',
                    arguments=dict(url='/api/our-free-model'+path,method=method))['data']

            update = plugin_http('/update/status')
            assert update['status']==200 and update['body'].get('managed') is True, (
                'Dunlin must manage updates of the installed package', update['status'])
            assert plugin_http('/update/check','POST')['status']==409
            assert plugin_http('/reload','POST')['status']==409
            print('PASS installed OFM is managed and refuses self-update and hot reload.')

            def gateway():
                for _ in range(80):
                    response=plugin_http('/summary')
                    assert response['status']==200,response['status']
                    port=response['body']['settings']['forward']['actualPort']
                    if port:
                        return read_key(sdk.lib,settings,port)
                    time.sleep(.05)
                raise AssertionError('Installed plugin listener did not start')

            base,key=gateway()
            assert model_status(base,key)[0]==200 and model_status(base)[0]==401
            assert sdk.get(db,'config.list')==before

            sdk.lib.dc_close(db)
            db=sdk.lib.dc_open(os.fsencode(data))
            assert db
            get('extensions.assets',path=str(assets))
            restored=get('extensions.restore')
            assert restored['failed']==0,restored
            base,loaded_key=gateway()
            assert loaded_key==key,'Stored gateway token did not survive a clean host restart'
            assert model_status(base,loaded_key)[0]==200
            live_result = None
            if live_args is not None:
                probe = Path(__file__).with_name('desktop_our_free_model_live.py')
                live_result = subprocess.run([
                    sys.executable, '-B', str(probe), str(sdk_path), str(settings), str(task),
                    '--base-url', base, *live_args,
                ], timeout=240)

            stopped=get('extensions.bind',**ref,enabled=False)
            assert not any(row['active'] for row in stopped if row['runtimeID']==installed['runtimeID'])
            for _ in range(80):
                if not model_status(base,key)[0]:break
                time.sleep(.05)
            else:raise AssertionError('Installed listener survived withdrawal')
            get('extensions.uninstall',source=ref['source'],package=ref['package'])
            assert not command('extensions.bind',**ref,enabled=True,acceptHostPermissions=True)['ok']
            assert sdk.get(db,'config.list')==before
            print('PASS normal Desktop package import and explicit activation, owned summary route and private gateway, restart, disable, uninstall and stable native provider catalog.')
            if live_result is not None:
                live_result.check_returncode()
        finally:
            sdk.lib.dc_close(db)


def main():
    sdk,assets,hosts,source,node = (Path(arg).resolve() for arg in sys.argv[1:6])
    baseline = '--baseline' in sys.argv[6:]
    if '--desktop' in sys.argv[6:]:
        rest = sys.argv[6:]
        live_args = rest[rest.index('--live') + 1:] if '--live' in rest else None
        desktop_package(sdk,assets,source,node,live_args=live_args)
        return
    with tempfile.TemporaryDirectory(prefix='dunlin-ofm-host-') as directory:
        task = Path(directory)
        home = task/'home'
        config = home/'.dsh'/'our-free-model'
        config.mkdir(mode=0o700,parents=True)
        home.chmod(0o700)
        settings = config/'settings.json'
        settings.write_bytes(encoded(dict(distribution='managed',
            forward=dict(enabled=True,host='127.0.0.1',port=0,lan=dict(enabled=False)))))
        settings.chmod(0o600)
        probe = task/'probe'
        seed_probe(probe)
        worker = Worker(sdk,assets,hosts,home,node)
        plugin = dict(id='owned-ofm',root=str(source),entry='index.js',config={})

        def activate():
            return worker.command('plugins.activate',**plugin)

        def probe_routes():
            return worker.call('plugins.command',plugin='owned-probe',command='owned-probe:where',arguments={})

        def summary():
            response = worker.call('plugins.command',plugin='owned-ofm',command='owned-ofm:http',
                arguments=dict(url='/api/our-free-model/summary',method='GET'))
            assert response['status']==200,response['status']
            return response['body']['settings']['forward']

        def listener():
            for _ in range(100):
                forward = summary()
                if forward['running'] and forward['actualPort']:
                    return forward['actualPort']
                time.sleep(.05)
            raise AssertionError('Owned forwarding listener did not start')

        try:
            result = activate()
            if baseline:
                assert not result['ok'] and result['effectState']=='reported_failure',result
                assert 'TypeError' in result['data'].get('diagnostic',''),result
                print('PREVIOUS: The actual pinned package failed at the required adapter registration.')
                return
            assert result['ok'],result
            worker.call('plugins.activate',id='owned-probe',root=str(probe),entry='index.js',config={})
            observed = probe_routes()
            assert observed['reserved'] and observed['replacementRefused'],observed
            assert PROVIDERS|{'owned-probe'}<=set(observed['providers']),observed['providers']
            assert observed['models']==[dict(provider='owned-probe',id='owned-model',name='Owned model')]
            native = worker.projected_native_provider()
            assert native==dict(providers=['dunlin-native'],models=[dict(id='native-owned',name='Native fixture')],
                                unrelated=True),native
            port = listener()
            base,key = worker.read_key(settings,port)
            assert model_status(base)[0]==401
            status,result = model_status(base,key)
            assert status==200 and result['object']=='list' and isinstance(result['data'],list),status
            print('PASS pinned package activates, real Cordis provider adapters and local dashboard summary appear; gateway key and authentication verified.')
            worker.call('plugins.deactivate',id='owned-ofm')
            for _ in range(100):
                if not model_status(base,key)[0]:
                    break
                time.sleep(.05)
            else:
                raise AssertionError('Plugin listener survived deactivation')
            assert probe_routes()['providers']==['owned-probe']
            assert activate()['ok']
            next_port = listener()
            next_base,next_key = worker.read_key(settings,next_port)
            assert model_status(next_base,next_key)[0]==200
            assert PROVIDERS|{'owned-probe'}<=set(probe_routes()['providers'])
            worker.call('plugins.deactivate',id='owned-ofm')
            assert probe_routes()['providers']==['owned-probe']
            print('PASS teardown withdraws only the owning plugin registrations and listener; actual reactivation serves the durable private settings.')
        finally:
            worker.close()


if __name__=='__main__':
    main()
