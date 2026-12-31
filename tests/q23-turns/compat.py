"""在同一份原文上单独核对旧摘要路径，以及新入口是否已进入随包 CLI。"""
import sys,threading,tempfile,http.server,json
from pathlib import Path
modes=sys.argv[4:]
del sys.argv[4:]
import pair as p

def probe():
    errors=[]
    with p.host():
        rows=p.cmd("history-sources","recall","1")["items"]
        assert [x["digest"] for x in rows]==p.digests
        a,b=p.digests
        for label,record,keys,expected in [
            ("single","1",[a],p.texts[:1]),("double","1",[b,a],p.texts[::-1]),
            ("ambiguous","2",[a],None),("stale","1",["f"*64],None),
            ("position","2",["4:"+a],p.texts[:1]),("wrongpos","2",["1:"+a],None)]:
            options=sum((["--reinclude",record,x] for x in keys),[])
            n=len(p.calls)
            res=p.cmd(*options,"followup","recall",label,label,code=None)
            if not res.get("ok"):
                print("NOT ACCEPTED",label)
                errors.append(label)
                continue
            task=res["data"]["id"]
            row=p.cmd("wait",task,"12")["data"]
            ok=(row["state"]=="failed" and len(p.calls)==n) if not expected else (
                row["state"]=="completed" and len(p.calls)==n+1 and len(p.calls[-1]["quotes"])==1 and
                json.loads(p.calls[-1]["quotes"][0].split(": ",1)[1])==expected)
            print("PASS" if ok else "FAIL",label,row["state"],len(p.calls)-n)
            if not ok:errors.append(label)
        if p.gui:
            p.ui("source","recall","native","1","0:"+a,"2:"+b)
            assert json.loads(p.calls[-1]['quotes'][0].split(': ',1)[1])==p.texts
            p.ui('normal','recall','no-reuse')
            assert not p.calls[-1]['quotes']
            print("PASS Swift explicit selection and no reuse")
    return errors

failed={}
with http.server.ThreadingHTTPServer(('127.0.0.1',0),p.Peer) as p.server:
    threading.Thread(target=p.server.serve_forever,daemon=True).start()
    for mode in modes:
        with tempfile.TemporaryDirectory() as td:
            p.base=Path(td).resolve()
            p.root=p.base/'db'
            p.gui=mode=="gui"
            print('HOST',mode)
            p.epoch=p.setup()
            failed[mode]=probe()
    p.server.shutdown()
print("B04 remaining",failed)
assert not any(failed.values()),failed
