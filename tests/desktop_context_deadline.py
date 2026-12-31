"""使用真实库检查传输前耗尽截止、正常主动取消和不设整轮时限，所有审批均拒绝。"""
import ctypes as C
import json, os, sys, tempfile, threading, time
from pathlib import Path
from desktop_context_summary_timeout import (
    ANSWER, FILES, PROMPT, SECRET, SDK, SYSTEM, PARTIAL, SMALLER_LIMIT,
    ThreadServer, TimeoutPeer, check_transport, receipt_state, verify_trace, wire,
)
from desktop_plan_review import Hooks, EVENT, APPROVE, CANCEL


def drive(sdk,root,case):
    state=root/case/'state'
    work=root/case/'work'
    state.mkdir(parents=True,mode=0o700)
    work.mkdir(mode=0o700)
    for key,text in FILES.items():
        file=work/key
        file.write_text(text)
        file.chmod(0o444)
    with ThreadServer(('127.0.0.1',0),TimeoutPeer) as peer:
        peer.mode,peer.requests,peer.errors='recover',[],[]
        peer.summarized_facts,peer.full_receipts,peer.covered=set(),[],{}
        peer.arrivals=[]
        peer.release,peer.stalled=threading.Event(),threading.Event()
        gate=threading.Event()
        approvals,pauses,attempts=[],[],[]
        worker=threading.Thread(target=peer.serve_forever,daemon=True)
        worker.start()
        try:
            @EVENT
            def event(_,name,value):
                if name in (b'context.model.metrics',b'context.model.end'):
                    attempts.append((name.decode(),json.loads(value)))
                if case=='delayed-trace' and name==b'context.model.request':
                    gate.set()
                    time.sleep(1.7)

            @CANCEL
            def cancel(_):
                if case=='cancel':
                    return int(peer.stalled.is_set())
                if gate.is_set() and not pauses:
                    pauses.append(round(1000*(time.monotonic()-peer.started)))
                    time.sleep(2.1)
                    pauses.append(round(1000*(time.monotonic()-peer.started)))
                return 0

            hooks=Hooks(None,event,APPROVE(lambda _,name,args: approvals.append(name) or 0),cancel)
            model_ms,task_ms={'delayed-trace':(5000,1500),'cancel':(5000,8000),'unlimited':(600,0)}[case]
            cfg=wire(dict(base_url='http://127.0.0.1:%d/v1'%peer.server_port,model='owned-context',protocol='chat',
                          stream=True,desktop_tools='readOnly',max_tokens=128,system_prompt=SYSTEM,
                          enable_thinking=False,timeout_ms=model_ms,task_timeout_ms=task_ms))
            store=sdk.lib.dc_open(os.fsencode(state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store,b'owned',b'Owned timeout boundary',os.fsencode(work))
                peer.started=time.monotonic()
                result=sdk.take(sdk.lib.dc_run_with_secret(store,b'owned',cfg,PROMPT.encode(),C.byref(hooks),SECRET))
            finally:
                sdk.lib.dc_close(store)
                peer.release.set()
            assert not peer.errors and not approvals, (peer.errors,approvals)
            phases=[r['phase'] for r in peer.requests]
            print(json.dumps(dict(case=case,phases=phases,status=result['status'],arrivedMs=peer.arrivals,
                                poll=pauses,streamFlags=check_transport(peer.requests),approvals=len(approvals))))
            assert phases[:5]==['read']*4+['overflow'],phases
            assert [x[0] for x in attempts]==['context.model.metrics','context.model.end']*(len(attempts)//2)
            if case=='delayed-trace':
                print('summary attempts',attempts)
                assert len(pauses)==2 and pauses[0]<task_ms<pauses[1]
                assert result['status']=='timeout' and len(phases)==5
                assert len(attempts)==2 and attempts[0][1]['request_bytes']==attempts[0][1]['response_bytes']==0
                assert attempts[1][1]['status']==5 and not attempts[1][1]['accepted']
                def read(op,**args):
                    reply=sdk.take(sdk.lib.dc_read_trajectory(os.fsencode(state),wire(dict(op=op,chat='owned',**args))))
                    assert reply['ok']
                    return reply['data']
                segment,=read('trace.segments')['items']
                trace=read('trace.export',segment=segment['id'])
                assert not trace['more'] and segment['status']=='timeout'
                # 一个摘要已进入轨迹，传输前截止。不能把一次本地尝试计作 HTTP。
                rows=[e for e in trace['items'] if e['kind'].startswith('context.model.')]
                assert sorted(e['kind'] for e in rows)==['context.model.end','context.model.metrics','context.model.request']
                assert len({e['attempt'] for e in rows})==1
                assert next(e for e in rows if e['kind']=='context.model.metrics')['body']['request_bytes']==0
            else:
                if case=='cancel':
                    assert result['status']=='cancelled' and phases[5:]==['summary-timeout']
                else:
                    assert result['status']=='completed' and result['text']==ANSWER
                    assert phases[5]=='summary-timeout' and phases[-1]=='final' and phases[6:-1]
                    assert all(row['phase']=='summary' and row['bytes']<=SMALLER_LIMIT for row in peer.requests[6:-1])
                trace=verify_trace(sdk,state,peer.requests,result['status'])
            receipt=receipt_state(state,peer.full_receipts,'recover')
            assert PARTIAL not in receipt[0]+json.dumps(trace)+json.dumps(result)
            assert {p.name:p.read_text() for p in work.iterdir()}==FILES
            print('PASS',case,'HTTP',len(phases),'committed reads',len(receipt[2]))
        finally:
            peer.release.set()
            peer.shutdown()
            worker.join()


if __name__ == "__main__":
    sdk = SDK(sys.argv[1])
    P, S = C.c_void_p, C.c_char_p
    for fn, params in [(sdk.lib.dc_run_with_secret, [P, S, S, S, P, S]),
                       (sdk.lib.dc_read_trajectory, [S, S])]:
        fn.argtypes, fn.restype = params, P
    with tempfile.TemporaryDirectory(prefix='context-deadline-') as tmp:
        for name in sys.argv[2:] or ['delayed-trace', 'cancel', 'unlimited']:
            drive(sdk, Path(tmp), name)
