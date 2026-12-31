"""在真实 Mac 写者持有回合时从包内 CLI 投递，并重开同一隔离数据目录。"""
import ctypes as C,http.server,os,subprocess,sys,tempfile,threading,time,uuid
from pathlib import Path
sys.path.insert(0,str(Path("tests").resolve()))
from cli_desktop_controls import sdk,cli,data,encode,invoke
from cli_desktop_inbox import withdraw
from peer import Peer
from denial import terminal
from cli_desktop_plans import YES,NO

with tempfile.TemporaryDirectory(prefix="reverse-") as tmp,http.server.ThreadingHTTPServer(("127.0.0.1",0),Peer) as peer:
    home=Path(tmp).resolve()
    path=home/"profiles"
    path.mkdir(mode=0o700)
    work=home/"work"
    work.mkdir(mode=0o700)
    env=dict(os.environ,HOME=str(home),CFFIXED_USER_HOME=str(home),TMPDIR=str(home)+"/",XDG_CONFIG_HOME=str(home),XDG_DATA_HOME=str(home))
    catalog=sdk.dc_identity_open(bytes(path))
    db=sdk.dc_open(bytes(path))
    assert db and catalog
    sdk.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p]
    assert sdk.dc_bind_identity(db,b"local")
    def req(op,**kw):return data(sdk.dc_workspace_request(db,encode(dict(op=op,**kw))))
    model=dict(id="fixture",name="profile",authentication="none",maxOutput=256,model="fixture",
               protocolName="chat",inputModalities=["text"],endpoint=f"http://127.0.0.1:{peer.server_port}/v1")
    req("config.save",revision=0,models=[model],providers=[])
    for name in ("a","b"):
        assert sdk.dc_add_chat(db,name.encode(),name.encode(),bytes(work))
        req("chats.update",id=name,field="model",value="fixture")
        req("permissions.set",chat=name,mode="request")
    sdk.dc_close(db)
    sdk.dc_identity_close(catalog)
    def call(*args,**kw):
        result=invoke(path,"--identity","local","--json",*args,**kw)
        print("CLI",args,kw,result)
        return result
    def uid():return str(uuid.uuid4())
    insert=[]
    def change(mode,run,revision,reply,code):
        args=("--revision",str(revision),"plan-mode","a",mode,run)
        result=terminal(path,env).cmd(*args,tty=reply,code=code)
        print("LIVE MODE",args,"exit",code,result)
        return result
    def before():
        run=call("queue-live","a")["run"]
        change("on",run,0,NO,1)
        assert call("plan-status","a")["revision"]==0
        status=change("on",run,0,YES,0)
        assert status["wanted"] and not status["active"] and status["revision"]==1 and status["run"]==run
        change("off",run,0,YES,1)
        old=call("--stdin","queue-post","a",uid(),stdin=b"DROP")
        changed=call("--stdin","queue-revise","a",old["id"],old["receipt"],old["version"],stdin=b"DROP_EDIT")
        print("STALE",withdraw(path,"a",old,1,"yes"))
        print("DECLINE",withdraw(path,"a",changed,1,"n"))
        assert call("queue-list","a")["count"]==1
        removed=withdraw(path,"a",changed,0,"yes")
        print("WITHDRAW",removed)
        assert removed["state"]=="withdrawn"
        assert call("queue-list","a")["count"]==0
        call("--stdin","queue-post","a",uid(),stdin=b"LATER")
        insert.extend(["--stdin","queue-insert","a",uid(),run])
        row=call(*insert,stdin=b"INSERT")
        assert row["insertRequested"] and row["state"]=="pending"
        assert call(*insert,stdin=b"INSERT")==row
        call(*insert,stdin=b"DIFFERENT",code=1)
        call("--stdin","queue-insert","b",uid(),run,stdin=b"OTHER",code=1)
        assert call("queue-list","a")["count"]==2
        print("PASS stale and declined withdrawals, exact withdrawal, duplicate and cross-chat insert")
    peer.calls=[];peer.home=home;peer.case="live";peer.before=before
    threading.Thread(target=peer.serve_forever,daemon=True).start()
    for phase in ("send","reopen"):
        cmd=[sys.argv[3],"--data-dir",str(path),phase]
        print("HOST",cmd)
        with subprocess.Popen(cmd,env=env) as child:
            try:
                end=time.monotonic()+55
                while not (home/"settled").exists():
                    assert child.poll() is None and time.monotonic()<end,child.poll()
                    time.sleep(.05)
                assert not call("queue-live","a")["available"]
                assert call(*insert,stdin=b"INSERT")["state"]=="committed"
                call("--stdin","queue-insert","a",uid(),insert[-1],stdin=b"LATE",code=1)
                assert call("queue-list","a")["count"]==0
                change("off",insert[-1],1,YES,1)
                mode=call("plan-status","a")
                assert mode["active"] and mode["wanted"] and mode["revision"]==1
                assert call("plan-status","b")["revision"]==0
                assert not data(sdk.dc_read_view(bytes(path),encode(dict(op="grants.list",chat="a"))))
                assert not call("messages","b")["messages"]
                assert [m["content"] for m in call("messages","a")["messages"] if m["role"]=="user"]==["START","INSERT","LATER"]
                (home/"checked").touch()
                assert child.wait(timeout=10)==0
                for flag in ("checked","settled"):(home/flag).unlink()
            finally:
                if child.poll() is None:child.terminate()
        print("PASS",phase,"late refusal and committed retry")
    peer.shutdown()
    assert len(peer.calls)==3
    for i,row in enumerate(peer.calls):
        assert [m["content"] for m in row["messages"] if m["role"]=="user"]==["START","INSERT","LATER"][:i+1]
        assert "DROP_EDIT" not in str(row["messages"])
    assert any(m["role"]=="tool" for m in peer.calls[1]["messages"])
    flags=[any(m["role"]=="system" and "Plan mode is active." in m["content"] for m in r["messages"]) for r in peer.calls]
    print("STEP MODE",flags)
    assert flags==[False,True,True]
    assert not list(work.iterdir())
    print("PASS exactly three model steps, no duplicate IPC delivery or file effect")
