"""Xcode Debug 应用模块内的 Swift 宿主与包内 CLI 共用私有目录，检查持久读回。"""
import base64, os, sys, json, subprocess, hashlib, tempfile, http.server, threading, uuid, struct, zlib, time
from pathlib import Path
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_controls import cli,sdk,data,encode,invoke
from peer import Peer
from denial import deny,manual,terminal
from cli_desktop_plans import YES
def png():
    def chunk(k,v):return struct.pack(">I",len(v))+k+v+struct.pack(">I",zlib.crc32(k+v))
    return (b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",2,2,8,6,0,0,0))+
            chunk(b"IDAT",zlib.compress((b"\0"+b"\x17\x2a\x63\xff"*2)*2))+chunk(b"IEND",b""))
def scenario(home,case,server):
    print("SCENARIO",case,flush=True)
    path=home/"profiles";path.mkdir(mode=0o700)
    for child,body in (("one","FILE_ONE"),("two","FILE_TWO")):
        (home/child).mkdir(mode=0o700)
        (home/child/"same.txt").write_text(body)
    (home/"pic.png").write_bytes(png())
    def call(*args,**kw):
        result=invoke(path,"--identity","local","--json",*args,**kw)
        print("CLI",args,"exit",kw.get("code",0),str(result)[:660])
        return result
    catalog=sdk.dc_identity_open(bytes(path))
    owner=sdk.dc_open(bytes(path))
    assert owner and catalog
    import ctypes as C
    sdk.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p]
    assert sdk.dc_bind_identity(owner,b"local")
    def req(op,**kw):
        return data(sdk.dc_workspace_request(owner,encode(dict(op=op,**kw))))
    model=dict(id="fixture",name="profile",authentication="none",maxOutput=256,model="fixture",
               protocolName="chat",inputModalities=["text","image"],endpoint=f"http://127.0.0.1:{server.server_port}/v1")
    req("config.save",revision=0,models=[model],providers=[])
    for name in ["a","b"]:
        assert sdk.dc_add_chat(owner,name.encode(),name.encode(),bytes(home/"one"))
        req("chats.update",id=name,field="model",value="fixture")
        req("permissions.set",chat=name,mode="request")
    if case=="queue":req("chats.update",id="a",field="draft",value="KEEP_DRAFT")
    sdk.dc_close(owner);sdk.dc_identity_close(catalog)
    if case=="queue":
        rev=call("--stdin","attachment-add","a","frozen.txt",stdin=b"FROZEN")["revision"]
        uid=str(uuid.uuid4())
        call("--stdin","queue-add","a",uid,rev,stdin=b"CLI_ORIGINAL")
        call("--stdin","queue-add","a",uid,stdin=b"CONFLICT",code=1)
        call("--stdin","attachment-add","a","keep.txt",stdin=b"KEEP")
    env=dict(os.environ,HOME=str(home),CFFIXED_USER_HOME=str(home),TMPDIR=str(home)+"/",XDG_CONFIG_HOME=str(home),XDG_DATA_HOME=str(home))
    def before():
        if case=="pending":
            runner=terminal(path,env)
            run=call("queue-live","a")["run"]
            before=call("plan-draft","a")
            print("VETO",runner.cmd("--revision","1","plan-mode","a","off",run,tty=YES,code=1))
            assert call("plan-draft","a")==before and before["pendingReview"]
            print("PASS pending CLI",run)
        if case=="live":
            run=call("queue-live","a")["run"]
            row=call("--stdin","queue-post","a",str(uuid.uuid4()),stdin=b"CLI_POST")
            call("--stdin","queue-revise","a",row["id"],row["receipt"],row["version"],stdin=b"CLI_EDIT")
            call("--stdin","queue-insert","a",str(uuid.uuid4()),"0"*64,stdin=b"stale",code=1)
            print("HELD LIVE",run)
    server.before=before;server.home=home;server.case=case
    if case.startswith("cli_"):
        from media import run
        return run(case,home,path,call,server)
    if case=="manual":
        manual(path,env,call)
        return deny(home,path,call,server)
    if case=="restore":
        call("--revision","0","plan-mode","a","on")
        call("--revision","0","--stdin","plan-save","a",stdin=b"# Restore")
        row=call("--revision","1","plan-submit","a")
        rid,sha=str(row["id"]),row["sha256"]
        call("--revision","1","--stdin","plan-return","a",rid,sha,stdin=b"Scope")
        cmd=terminal(path,env).cmd
        cmd("--revision","1","plan-clear","a",tty=YES)
        restored=cmd("--revision","2","plan-restore","a",rid,sha,tty=YES)
        print("CLI plan-restore",rid,sha,restored)
        assert restored["draftRevision"]==3
    cmd=[sys.argv[3],"--data-dir",str(path),case]
    print("RUN",cmd,flush=True)
    proc=subprocess.run(cmd,env=env,timeout=55)
    assert proc.returncode==0,proc.returncode
    if case=="files":
        rows=call("attachment-list","a")
        assert rows["count"]==2 and rows["items"][0]["format"]=="png" and rows["items"][1]["sha256"]==hashlib.sha256(b"FILE_TWO").hexdigest()
        assert not call("attachment-list","b")["items"]
    if case=="plans":
        state=call("plan-status","a")
        assert not state["active"] and not state["wanted"]
        reviews=call("plan-history","a")["items"]
        assert [r["state"] for r in reviews]==["approved","dismissed","returned"]
        before=call("plan-review","a",str(reviews[2]["id"]))
        assert before["feedback"]=="请补充范围" and before["plan"]=="# Q23 复核\n\n仅本地检查。\n"
        assert not data(sdk.dc_read_view(bytes(path),encode(dict(op="grants.list",chat="a"))))
    if case=="queue":
        assert call("attachment-list","a")["items"][0]["name"]=="keep.txt"
        assert call("draft","a")["draft"]=="KEEP_DRAFT" and call("queue-list","a")["count"]==0
    if case=="pending":
        assert call("plan-draft","a")["pendingReview"]["id"]==1
        assert call("plan-status","a")["revision"]==1
        assert len(server.calls)==1
        print("PASS pending preserved")
        return
    if case in ("live","freeze","mode","image","only","multi"):
        rows=call("messages","a")["messages"]
        users=[m["content"] for m in rows if m["role"]=="user"]
        assert call("queue-list","a")["count"]==call("attachment-list","a")["count"]==0
        calls=server.calls
        assert len(calls)==dict(live=4,freeze=2,mode=2).get(case,1)
        if case=="live":
            assert users==["INITIAL_live","MAC_STEER","CLI_EDIT","MAC_FIFO"],users
            assert [m["content"] for m in calls[1]["messages"] if m["role"]=="user"]==users[:2]
            assert any(m["role"]=="tool" for m in calls[1]["messages"])
            for i in (2,3):
                assert calls[i]["messages"][-1]["content"]==users[i]
        if case=="mode":
            assert call("plan-status","a")["wanted"] and call("plan-draft","a")["plan"]=="# Deferred Q23"
        if case in ("image","only"):
            assert str(calls[0]["messages"]).count("data:image/png;base64,"+base64.b64encode(png()).decode())==1
            assert ("请查看附件。" if case=="only" else "TITLE_image") in str(calls[0]["messages"])
            print("PNG exact bytes",hashlib.sha256(png()).hexdigest())
            assert users==([""] if case=="only" else ["TITLE_image"])
        if case in ("multi","freeze"):
            print("MULTI PERSISTED",users)
            assert users.count("[附件] same.txt")==2 and len(users)==(4 if case=="freeze" else 3)
            for text in ("FILE_ONE","FILE_TWO"):
                assert str(calls[-1]["messages"]).count(text)==1 and text not in str(calls[:-1])
            assert users[-1]==("FROZEN_NEXT" if case=="freeze" else "TITLE_multi")
        print("PASS persisted",case,"calls",len(calls),"users",users)
        return
    assert not server.calls and not call("messages","a")["messages"]
    print("PASS app -> CLI persisted",case,"local requests=0 messages=0")
    if case=="plans":deny(home,path,call,server)
errors=[]
def scenarios(cases):
    for case in cases:
        yield case, "default"
        # 两个入口各自从空白聊天开始，不能用前一次拒绝记录代替新的动作审核。
        if case in ("plans", "manual"):
            yield case, "dsh-rc3"

for case,profile in scenarios(sys.argv[4:]):
    with tempfile.TemporaryDirectory(prefix="chat-") as tmp,http.server.ThreadingHTTPServer(("127.0.0.1",0),Peer) as server:
        server.calls=[];server.fail=False
        server.profile=profile
        print("PROFILE",profile,flush=True)
        threading.Thread(target=server.serve_forever,daemon=True).start()
        try:scenario(Path(tmp).resolve(),case,server)
        except Exception as exc:
            import traceback
            traceback.print_exc()
            errors.append((case,profile))
        finally:server.shutdown()
assert not errors,errors
