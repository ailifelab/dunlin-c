#!/usr/bin/env python3
"""Independent owner exercising the confined PTC worker and native C transport."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


P, S = C.c_void_p, C.c_char_p
CALLBACK = C.CFUNCTYPE(P, P, S, P)
CANCEL = C.CFUNCTYPE(C.c_int, P)
sdk = C.CDLL(sys.argv[1])
assets, node = (Path(value).resolve() for value in sys.argv[2:4])
cache = Path(sys.argv[4]).resolve() if len(sys.argv)>4 else None
allocator = C.CDLL(None)
allocator.strdup.argtypes = [S]
allocator.strdup.restype = P
allocator.free.argtypes = [P]


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', CANCEL)]


for name, args, result in (
    ('dc_ptc_worker_open_runtime', [S,S,S,S,C.c_uint,P,C.POINTER(P)], P),
    ('dc_dsh_ptc_worker_open', [S,S,S,S,C.c_uint,P,C.POINTER(P)], P),
    ('dc_worker_capabilities', [P], P), ('dc_worker_call_native', [P,S,S,P,CALLBACK,P], P),
    ('dc_worker_alive', [P], C.c_int), ('dc_worker_close', [P], None),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def parse(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        allocator.free(pointer)


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def configuration(source, calls=8, output=4096, sync=250, defs=None):
    definitions = [dict(name=name, description='Owned fixture binding', parameters=dict(type='object'))
                   for name in ('lookup','record','restricted')]
    return dict(code=source, tools=definitions if defs is None else defs,
                limits=dict(maxCalls=calls,maxOutputBytes=output,syncTimeoutMs=sync))


def children():
    table = subprocess.check_output(['ps','-ax','-o','pid=','-o','ppid=','-o','comm='], universal_newlines=True)
    return {int(pid) for pid, ppid, command in (line.split(maxsplit=2) for line in table.splitlines())
            if int(ppid)==os.getpid() and Path(command).name!='ps'}


with tempfile.TemporaryDirectory(prefix='ptc-owner-') as directory:
    root = Path(directory)
    errors, invoked, recorded = [], [], []
    stop_on_reply = False
    stop = False
    unknown = False

    @CANCEL
    def cancelled(_):
        return int(stop)

    hooks = Hooks(None,None,None,cancelled)

    @CALLBACK
    def owner(_, raw, _hooks):
        global stop
        try:
            frame = json.loads(raw)
            assert frame['method']=='ptc.invoke', frame
            action = frame['arguments']
            assert set(action)=={'call','name','arguments'} and isinstance(action['arguments'],dict), action
            assert action['call']==len(invoked)+1, action
            invoked.append(action)
            name, args = action['name'], action['arguments']
            if name=='lookup':
                assert args=={'key':'fixture'}, args
                result=dict(status='completed',value=dict(amount=19))
            elif name=='record':
                assert args=={'note':'fixture-19'}, args
                recorded.append(args['note'])
                result=dict(status='unknown',error='receipt lost') if unknown else dict(status='completed',value=None)
            elif name=='restricted':
                assert args=={}, args
                result=dict(status='denied',error='Owner denied this operation')
            else:
                raise AssertionError(name)
            if stop_on_reply:
                stop = True
            return allocator.strdup(encode(dict(ok=True,data=result)))
        except BaseException as error:
            errors.append(repr(error))
            return allocator.strdup(b'{"ok":false}')

    def open_worker(timeout=3500, home=None, launch_assets=assets):
        error=P()
        if home is None:
            home=Path(tempfile.mkdtemp(dir=root))
            assert home.stat().st_mode&0o777==0o700
        paths = (os.fsencode(node),os.fsencode(launch_assets),os.fsencode(home))
        if cache:
            worker=sdk.dc_dsh_ptc_worker_open(*paths,os.fsencode(cache),timeout,None,C.byref(error))
        else:
            worker=sdk.dc_ptc_worker_open_runtime(*paths,None,timeout,None,C.byref(error))
        diagnostic=C.string_at(error).decode() if error else None
        allocator.free(error)
        return worker,diagnostic

    def call(worker, init, method=b'ptc.run', monitor=None):
        return parse(sdk.dc_worker_call_native(worker,method,encode(init),monitor,owner,None))

    initial_children=children()
    assert open_worker(home=assets)[0] is None
    launch, diagnostic=open_worker()
    assert launch,diagnostic
    try:
        facts=parse(sdk.dc_worker_capabilities(launch))
        assert facts['runtime']=={'kind':'node-dsh-ptc.v1','node':'26.13.0'} and facts['methods']==['ptc.run']
        assert not call(launch,configuration('return 1'),b'workflow.run')['ok']
        bad=configuration('return 1')
        bad['tools'].append(dict(bad['tools'][0]))
        assert call(launch,bad)['error']=='worker_method_error'
        reserved=configuration('return 1',defs=[dict(name='workflow',description='reserved',parameters={})])
        assert call(launch,reserved)['error']=='worker_method_error'
        assert not invoked
        actual=call(launch,configuration("""
            const amount: number = (await tools.lookup({key:'fixture'})).amount
            await tools.record({note:'fixture-'+amount})
            inspect('sample', {amount})
            let denied: string
            try { await tools.restricted() } catch (failure) { denied = failure.status }
            return {amount, denied, functions:Object.keys(tools), frozen:Object.isFrozen(tools),
              hidden:[typeof process,typeof require,typeof __dunlinDispatch,typeof tools.missing]}
        """))
        assert actual['ok'],actual
        assert actual['data']==dict(stopReason='completed',calls=3,
            value=dict(amount=19,denied='denied',functions=['lookup','record','restricted'],frozen=True,
                hidden=['undefined']*4),
            output=[dict(type='text',text='sample'),dict(type='text',text='{"amount":19}')]),actual
        assert recorded==['fixture-19'] and not errors, (recorded, errors)
        assert call(launch,configuration('return 2'))['error']=='worker_method_error'
        assert len(invoked)==3
    finally:
        sdk.dc_worker_close(launch)
    print('PASS fixed TypeScript process, immutable registered SDK, ordered owned dispatch, denied tool and one-run handshake',flush=True)

    def run(source, timeout=3500, monitor=None, **limits):
        invoked.clear()
        worker,error=open_worker(timeout)
        assert worker,error
        try:
            return call(worker,configuration(source,**limits),monitor=monitor)
        finally:
            sdk.dc_worker_close(worker)
            assert children()==initial_children

    typed=run("enum Status { Complete }; return Status.Complete")
    assert typed['data']['stopReason']=='error' and not invoked,typed
    invalid=run(r"""
        const cycle = {}; cycle.self = cycle
        const candidates = [{bad:undefined}, {bad:NaN}, {bad:-0}, {bad:1n}, {bad:cycle},
          {bad:[,1]}, {get key(){ throw new Error('must not run') }}, {bad:'\u0000'}, {bad:'\ud800'}]
        let failures = 0
        for(const value of candidates) try { await tools.lookup(value) } catch {
          failures += 1
        }
        return failures
    """)
    assert invalid['data']['value']==9 and not invoked,invalid
    hidden=run("return (await import('node:fs')).existsSync('/')")
    assert hidden['data']['stopReason']=='error' and not invoked,hidden
    bounded=run("""
        await tools.lookup({key:'fixture'})
        await tools.lookup({key:'fixture'})
        try { await tools.lookup({key:'fixture'}) } catch (failure) { return failure.status }
    """,calls=2)
    assert bounded['data']['value']=='budget' and len(invoked)==2,bounded
    oversized=run("inspect('prefix'); return '界'.repeat(500)",output=240)
    assert oversized['data']['stopReason']=='error' and oversized['data']['output']==[dict(type='text',text='prefix')],oversized
    for value in ("'界'.repeat(80)",r"'\u0001'.repeat(50)"):
        cutoff=run("""
            inspect('prefix')
            try { inspect(%s) } catch {}
            try { await tools.record({note:'fixture-19'}) } catch {}
            return 'must not settle as success'
        """ % value,output=240)
        assert cutoff['data']==dict(value=None,output=[dict(type='text',text='prefix')],
            stopReason='error',error='budget',calls=0) and not invoked,cutoff
    oversized_failure=run(r"inspect('prefix'); throw new Error('\u0001'.repeat(500))",output=128)
    assert len(json.dumps(oversized_failure['data'],ensure_ascii=False,separators=(',',':')).encode())<=128
    assert oversized_failure['data']['output']==[dict(type='text',text='prefix')]
    assert oversized_failure['data']['stopReason']=='error'
    undersized=run("await tools.record({note:'fixture-19'})",output=64)
    assert undersized['error']=='worker_method_error' and not invoked,undersized
    synchronous=run("while (true) {}",sync=30)
    assert synchronous['data']['stopReason']=='error' and not invoked,synchronous
    print('PASS rejects unsupported TypeScript, dynamic import and lossy values; enforces call, output and sync bounds',flush=True)

    unknown=True
    caught=run("""
        try { await tools.record({note:'fixture-19'}) } catch {}
        try { await tools.lookup({key:'fixture'}) } catch {}
        return 'success'
    """)
    unknown=False
    assert caught['data']['stopReason']=='error' and caught['data']['error']=='unknown'
    assert caught['data']['value'] is None and [call['name'] for call in invoked]==['record'],caught
    before=time.monotonic()
    external=run("await tools.lookup({key:'fixture'}); for (;;) { await Promise.resolve() }",timeout=850)
    assert not external['ok'] and external['effectState']=='unknown' and len(invoked)==1,external
    assert time.monotonic()-before<5
    stop_on_reply=True
    cut=run("await tools.lookup({key:'fixture'}); await tools.record({note:'fixture-19'})",monitor=C.byref(hooks))
    assert not cut['ok'] and cut['effectState']=='unknown' and len(invoked)==1,(cut,invoked)
    assert not errors,errors
    print('PASS unknown owner receipt latches dispatch; async timeout and cancellation close and reap without callback replay',flush=True)
