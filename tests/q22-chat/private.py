"""隔离身份的本地队列查看，正文只允许进入同一个已确认终端。"""
import ctypes as c, hashlib, json, os, pty, select, subprocess, sys, tempfile, uuid
lib=c.CDLL(sys.argv[1])
P,S,I=c.c_void_p,c.c_char_p,c.c_int
def api(name,out,*args):
    f=getattr(lib,'dc_'+name)
    f.restype=out
    f.argtypes=args
    return f
with tempfile.TemporaryDirectory() as folder:
    folder=os.path.realpath(folder)
    path=os.fsencode(folder)
    catalog=api("identity_open",P,S)(path)
    handle=api("open",P,S)(path)
    assert catalog and handle and api("bind_identity",I,P,S)(handle,b"local")
    assert api("add_chat",I,P,S,S,S)(handle,b"a",b"A",b"")
    fd=os.open(folder,os.O_RDONLY)
    def inbox(**kw):
        raw=api("desktop_command_inbox",P,P,I,S)(handle,fd,json.dumps(dict(chat="a",**kw)).encode())
        result=json.loads(c.string_at(raw))
        api("free",None,P)(raw)
        assert result["ok"]
        return result["data"]
    bodies=["HEAD_PRIVATE","SECOND_PRIVATE"+"文"*500+"\x1b[2J\n\u202eTAIL_PRIVATE"]
    for body in bodies:
        item=inbox(op="queue.post",id=str(uuid.uuid4()),text=body)
    cmd=[sys.argv[2],"--desktop-data",folder,"--json","--identity","local"]
    def listing():
        raw=subprocess.check_output(cmd+["queue-list","a"])
        assert b"PRIVATE" not in raw and b"preview" not in raw and b'"text"' not in raw
        return json.loads(raw)
    before=listing()
    assert before["count"]==2 and before["items"][1]["id"]==item["id"]
    args=cmd+["queue-show","a",item["id"],item["receipt"],item["version"]]
    print("PASS default queue-list redacted")
    proc=subprocess.run(args,input=b"yes\n",capture_output=True)
    assert proc.returncode and b'PRIVATE' not in proc.stdout+proc.stderr
    def review(answer,change=lambda:None,want=True):
        m,s=pty.openpty()
        try:
            p=subprocess.Popen(args,stdin=s,stderr=s,stdout=subprocess.PIPE)
            out=b""
            while b"[y/N]" not in out:
                ready=select.select([m,p.stdout],[],[],5)[0]
                if m not in ready:break
                out+=os.read(m,8192)
            assert b'PRIVATE' not in out
            assert (b"[y/N]" in out)==want,(p.poll(),out[:240])
            if want:
                change()
                os.write(m,answer)
            while m in select.select([m,p.stdout],[],[],5)[0]:out+=os.read(m,8192)
            stdout=p.communicate(timeout=4)[0]
            assert b"PRIVATE" not in stdout
            return p.returncode,out
        finally:
            if p.poll() is None:p.kill();p.wait()
            os.close(s);os.close(m)
    for pos,replacement in ((-1,"f"*64),(-2,"999999"),(-3,str(uuid.uuid4()))):
        saved=args[pos]
        args[pos]=replacement
        code,out=review(None,want=False)
        assert code and b"PRIVATE" not in out
        args[pos]=saved
    master,slave=pty.openpty()
    try:
        proc=subprocess.run(args,stdin=slave,capture_output=True,timeout=5)
        assert proc.returncode and b"PRIVATE" not in proc.stdout+proc.stderr
        second,other=pty.openpty()
        try:
            proc=subprocess.run(args,stdin=slave,stderr=other,stdout=subprocess.PIPE,timeout=5)
            assert proc.returncode and b"PRIVATE" not in proc.stdout
            assert not select.select([second],[],[],0)[0]
        finally:
            os.close(second);os.close(other)
    finally:
        os.close(master);os.close(slave)
    print("PASS wrong UUID / receipt / version, redirected output and distinct terminals denied")
    code,out=review(b"n\n")
    assert code and b"PRIVATE" not in out
    code,out=review(b"yes\n")
    assert not code and b"HEAD_PRIVATE" not in out and b"SECOND_PRIVATE" in out and b"TAIL_PRIVATE" in out
    assert b"\x1b" not in out and "\u202e".encode() not in out and listing()==before
    print("PASS non-head full text, no stdout body, control escaping, no mutation, pipe and decline denied")
    code,out=review(b"y\n",lambda:inbox(op="queue.edit",id=item["id"],receipt=item["receipt"],version=item["version"],text="CHANGED_PRIVATE"))
    assert code and b"PRIVATE" not in out
    code,out=review(None,want=False)
    assert code and b"PRIVATE" not in out
    args[-1]=hashlib.sha256(b"CHANGED_PRIVATE").hexdigest()
    def block():
        open(folder+"/guest.locked","xb").close()
    code,out=review(b"y\n",block)
    assert code and b"PRIVATE" not in out
    print("PASS stale selection before and during prompt, guest lock during prompt")
    os.close(fd)
    api("close",None,P)(handle)
    os.unlink(folder+"/guest.locked")
    def identity(**kw):
        raw=api("identity_request",P,P,S)(catalog,json.dumps(kw).encode())
        result=json.loads(c.string_at(raw))
        api("free",None,P)(raw)
        assert result["ok"]
        return result["data"]
    rows=identity(op="create",id="other",name="Other",kind="person",members=[])
    def switch_back():
        current=rows
        for name in ("other","local"):
            epoch=next(r["epoch"] for r in current if r["id"]==name)
            current=identity(op="select",id=name,epoch=epoch)
    code,out=review(b"yes\n",switch_back)
    assert code==69 and b"PRIVATE" not in out
    print("PASS identity switched away and back during confirmation")
    api("identity_close",None,P)(catalog)
