"""私有终端只回答合成文件的暂存、冻结及本地发送提示。"""
import base64,hashlib,json,os,pty,select,subprocess,time,uuid
from cli_desktop_controls import cli,running_owner

def run(case,home,path,call,server):
    def tty(*args,answer="y",code=0):
        master,slave=pty.openpty()
        cmd=[cli,"--desktop-data",str(path),"--identity","local","--json",*args]
        print("TTY",args,answer)
        try:
            with subprocess.Popen(cmd,stdin=slave,stderr=slave,stdout=subprocess.PIPE,cwd=home) as p:
                try:
                    shown=b""
                    if answer:
                        while b"[y/N]" not in shown:
                            assert select.select([master,p.stdout],[],[],6)[0] and p.poll() is None,(shown,p.poll())
                            if select.select([master],[],[],.1)[0]:shown+=os.read(master,4096)
                        print(shown)
                        prompt={"attachment-add":b"Stage the selected local file","queue-add":b"Queue 1 attachments including 1 images",
                                "attachment-send":b"Upload this selection?", "queue-send":b"Upload this selection?"}[args[0]]
                        assert b"Identity local, chat a." in shown and prompt in shown
                        if args[0].endswith("-send"):assert b"sha256=" in shown and b"pic.png" in shown and b"fixture" in shown
                        os.write(master,answer.encode()+b"\n")
                    out=p.communicate(timeout=10)[0]
                    while select.select([master],[],[],.05)[0]:shown+=os.read(master,4096)
                    print("TTY result",p.returncode,shown,out[:480])
                    assert p.returncode==code
                    return json.loads(out),shown
                finally:
                    if p.poll() is None:p.kill()
        finally:
            os.close(master);os.close(slave)
    multi=case=="cli_multi"
    paths=["one/same.txt","two/same.txt"] if multi else ["pic.png"]
    for item in paths:
        selection,_=tty("attachment-add","a",str(home/item))
    rev=selection["revision"]
    assert call("attachment-list","a")["revision"]==rev
    call("attachment-preview","a",rev,code=1)
    shown=tty("attachment-preview","a",rev,answer=None)[1]
    for item in paths:assert hashlib.sha256((home/item).read_bytes()).hexdigest().encode() in shown
    if multi:assert b"FILE_ONE" in shown and b"FILE_TWO" in shown
    else:assert b"2x2" in shown and b"data:image/png" in shown
    assert not server.calls and call("attachment-list","a")["revision"]==rev
    action=["attachment-send","a","media1",rev,"TITLE"]
    if case=="cli_only":
        row=tty("queue-add","a",str(uuid.uuid4()),rev)[0]["items"][0]
        action=["queue-send","a","media1",row["id"],row["receipt"],row["version"]]
    with running_owner(home,path):
        if multi:result=call(*action)
        else:
            call(*action,stdin=b"yes\n",code=1)
            tty(*action,answer="n",code=1)
            if case=="cli_only":assert call("queue-list","a")["items"]==[row]
            else:assert call("attachment-list","a")["revision"]==rev
            assert not server.calls
            result=tty(*action)[0]
        task=result["data"]["id"]
        for _ in range(100):
            state=call("status",task)["data"]["state"]
            if state in ("completed","failed"):break
            time.sleep(.08)
        assert state=="completed"
        assert call("request","media1")["data"]["id"]==task
    assert len(server.calls)==1
    msgs=str(server.calls[0]["messages"])
    if multi:assert all(msgs.count(t)==1 for t in ("FILE_ONE","FILE_TWO","TITLE"))
    else:
        assert msgs.count("data:image/png;base64,"+base64.b64encode((home/"pic.png").read_bytes()).decode())==1
        assert ("请查看附件。" if case=="cli_only" else "TITLE") in msgs
        print("PNG exact bytes",hashlib.sha256((home/"pic.png").read_bytes()).hexdigest())
    users=[m["content"] for m in call("messages","a")["messages"] if m["role"]=="user"]
    assert users[-1]==("请查看附件。" if case=="cli_only" else "TITLE"),users
    assert call("attachment-list","a")["count"]==call("queue-list","a")["count"]==0
    print("PASS bundled CLI",case,"users",users,"one request")
