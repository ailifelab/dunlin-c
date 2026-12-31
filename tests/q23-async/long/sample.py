"""单次独立进程，短样本只在收到首请求后返回普通 SSE 终答。"""
import csv,ctypes as C,json,os,resource,sys,threading
from pathlib import Path
root=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(root/'tests/q23-timeout'))
from trial import Trial,aux
from original import save
assert sys.platform=='darwin' and __debug__
d=Path(sys.argv[1])
case=Path(sys.argv[2])
assert Path.cwd().is_relative_to(d) and case.parent==Path.cwd()
resource.setrlimit(resource.RLIMIT_CORE,(0,0))
resource.setrlimit(resource.RLIMIT_FSIZE,(64<<20,64<<20))
def short(test):
    class First(aux.ChatPeer):
        def response(self,request,size):
            status,phase,_=super().response(request,size)
            assert status==200 and phase=='read' and len(self.server.requests)==1
            return 200,'first-final',aux.output(dict(content=aux.ANSWER),1)
    aux.ChatPeer=First
    peer_class=test.observe()
    work=test.work
    test.state.mkdir(mode=0o700,parents=True)
    work.mkdir(mode=0o700)
    for name,text in aux.FILES.items():
        (work/name).write_text(text)
        (work/name).chmod(0o444)
    events=[]
    @aux.EVENT
    def event(_,kind,data):
        events.append(kind)
    hooks=aux.Hooks(None,event,None,None)
    sdk=test.sdk
    with aux.http.server.ThreadingHTTPServer(('127.0.0.1',0),peer_class) as peer:
        peer.record_lock=threading.Lock()
        peer.case,peer.mode=test.case,'recover'
        peer.requests,peer.errors,peer.full_receipts,peer.covered=[],[],[],{}
        peer.release,peer.sent_prefix=threading.Event(),threading.Event()
        worker=threading.Thread(target=peer.serve_forever,args=(.02,),daemon=True)
        worker.start()
        try:
            store=sdk.lib.dc_open(os.fsencode(test.state))
            assert store
            try:
                assert sdk.lib.dc_add_chat(store,b'owned',b'Chat auxiliary summary',os.fsencode(work))
                req,task=aux.TIMEOUTS[test.case]
                config=aux.wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1',model='owned-context',
                    protocol='chat',stream=True,desktop_tools='readOnly',max_tokens=128,
                    system_prompt=aux.SYSTEM,enable_thinking=False,timeout_ms=req,task_timeout_ms=task))
                result=sdk.take(sdk.lib.dc_run_with_secret(store,b'owned',config,aux.PROMPT.encode(),C.byref(hooks),aux.SECRET))
            finally:
                peer.release.set()
                sdk.lib.dc_close(store)
        finally:
            peer.shutdown()
            worker.join()
            try:test.capture()
            finally:save(case/'observation.json',test.log)
    assert not peer.errors and len(peer.requests)==1 and peer.requests[0]['phase']=='first-final'
    assert result['status']=='completed' and result['text']==aux.ANSWER
    assert not any(x.startswith(b'tool.') for x in events)
test=Trial(case,str(d/'probe.dylib'),d/'timed.dylib','aux','control','limited')
dll=test.sdk.lib
dll.qa_start(os.fsencode(d/'watch'),0)
try:
    if sys.argv[3]=='full':test.run()
    else:short(test)
finally:
    dll.qa_save(os.fsencode(case/'digests.csv'))
    dll.qa_end(os.fsencode(case/'raw.csv'))
    zero=test.dll.q23_origin()
    symbols=json.loads((root/'reports/q23/async/long/symbols.json').read_text())
    with (case/'raw.csv').open() as f,(case/'spans.csv').open('x') as g:
        data=list(csv.reader(f))
        w=csv.writer(g);w.writerow(['start_us','wall_us','cpu_us','thread','depth','op'])
        for at,wall,cpu,tid,depth,op in sorted(data[1:],key=lambda x:int(x[0])):
            w.writerow([int(at)-zero,wall,cpu,tid,depth,symbols.get(op,op)])
