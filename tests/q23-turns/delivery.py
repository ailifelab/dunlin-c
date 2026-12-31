"""仅检查 B04 同一份原文选择在另外两种续问入口的实际请求。"""
import sys,threading,tempfile,http.server,json,uuid
from pathlib import Path
modes=sys.argv[4:]
del sys.argv[4:]
import pair as p
with http.server.ThreadingHTTPServer(('127.0.0.1',0),p.Peer) as p.server:
    threading.Thread(target=p.server.serve_forever,daemon=True).start()
    for mode in modes:
        with tempfile.TemporaryDirectory() as td:
            p.base=Path(td).resolve()
            p.root=p.base/'db'
            p.gui=mode=='gui'
            print("HOST",mode)
            p.epoch=p.setup()
            with p.host():
                assert p.task("followup","recall","warm","warm")["state"]=="completed"
            item=p.cmd('--stdin','queue-add','recall',str(uuid.uuid4()),body=b'queued-original')['items'][-1]
            attachment=p.cmd('--stdin','attachment-add','recall','sample.txt',body=b'owned-clip')
            with p.host():
                for op,parts in [('queue-send',[item['id'],item['receipt'],item['version']]),
                                 ('attachment-send',[attachment['revision'],'caption'])]:
                    before=len(p.calls)
                    row=p.task('--reinclude','1',p.digests[1],op,'recall',op,*parts)
                    print(op,row['state'],len(p.calls)-before)
                    assert row['state']=='completed' and len(p.calls)==before+1
                    assert json.loads(p.calls[-1]['quotes'][0].split(': ',1)[1])==p.texts[1:]
                    print("PASS B04",op,"quoted only second source")
    p.server.shutdown()
