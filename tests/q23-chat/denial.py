"""在刚完成自写计划审核的同一聊天发起新动作，审批回调只会拒绝。"""
import ctypes as C,json,os,pty,select,subprocess,time
from cli_desktop_controls import sdk,take,data,encode,cli,running_owner
from cli_desktop_plans import Suite,YES

P=C.c_void_p
S=C.c_char_p
Review=C.CFUNCTYPE(C.c_int,P,S,S)
class Hooks(C.Structure):
    _fields_=[("user",P),("event",P),("review",Review),("cancel",P)]

def terminal(path,env):
    runner=Suite.__new__(Suite)
    runner.root=path
    runner.base=[cli,"--json","--desktop-data",str(path)]
    runner.env=env
    return runner

def manual(path,env,call):
    call("--revision","0","plan-mode","a","on")
    call("--revision","0","--stdin","plan-save","a",stdin=b"# Q23 manual\n\nLocal only.")
    row=call("--revision","1","plan-submit","a")
    choice=terminal(path,env).cmd("--revision","1","plan-approve","a",str(row["id"]),row["sha256"],tty=YES)
    assert choice["state"]=="approved"
    print("CLI manual plan",choice)

def deny_command(home,path,call):
    # 默认命令入口必须由签名宿主提供。Python 加载的 SDK 不具备应用包和命令助手的身份。
    def read(op):
        return data(sdk.dc_read_view(bytes(path),encode(dict(op=op,chat="a"))))

    def wait(task,states):
        end=time.monotonic()+20
        while time.monotonic()<end:
            row=call("status",task)["data"]
            # 排队阶段尚未绑定会话。出现绑定后逐次核对，在进入审核与结束时要求已绑定。
            assert row["id"]==task and ("chat_id" not in row or row["chat_id"]=="a")
            if row["state"] in states:
                assert row["chat_id"]=="a"
                return row
            assert row["state"] in ("queued","running","waiting_credential","waiting_approval"),row["state"]
            time.sleep(.15)
        raise AssertionError(states)

    assert read("permissions.get")["mode"]=="request" and not read("grants.list")
    with running_owner(home,path):
        task=call("--terminal-approval","followup","a","qa-followup","AFTER_APPROVAL","ask")["data"]["id"]
        wait(task,{"waiting_approval"})
        assert not (home/"one"/"forbidden.txt").exists()
        master,slave=pty.openpty()
        try:
            with subprocess.Popen([cli,"--desktop-data",str(path),"--identity","local","review",task],
                                  cwd=home,stdin=slave,stderr=slave,stdout=subprocess.PIPE) as review:
                try:
                    shown=b""
                    deadline=time.monotonic()+12
                    while b"[y/N]" not in shown:
                        assert review.poll() is None and time.monotonic()<deadline and len(shown)<65536,shown
                        if select.select([master],[],[],.2)[0]:
                            shown+=os.read(master,4096)
                    assert b"shell" in shown and b"printf NO > forbidden.txt" in shown,shown
                    os.write(master,b"no\n")
                    review.wait(timeout=12)
                finally:
                    if review.poll() is None:
                        review.terminate()
                        review.wait(timeout=5)
        finally:
            os.close(master)
            os.close(slave)
        final=wait(task,{"failed"})
        assert final["diagnostic"]["status"]=="denied" and final["diagnostic"]["approvalObserved"]
        action,=call("actions","a")["actions"]
        assert action["name"]=="shell" and action["stage"]==action["outcome"]=="denied"
    audit,=read("grants.list")
    assert audit["tool"]=="shell" and audit["status"]=="denied" and not audit["allowed"]
    assert json.loads(audit["arguments"])["command"]=="printf NO > forbidden.txt"
    print("PASS signed Command rejected shell after plan review",audit["id"])

def deny(home,path,call,server):
    assert call("plan-history","a")["items"][0]["state"]=="approved"
    assert not call("plan-status","a")["active"]
    if server.profile=="default":
        deny_command(home,path,call)
    else:
        assert server.profile=="dsh-rc3"
        deny_file(home,path,server)
    assert len(server.calls)==1
    assert not os.path.lexists(home/"one"/"forbidden.txt")
    assert call("plan-history","a")["items"][0]["state"]=="approved"
    print("PASS independent denial",server.case,server.profile,"one review, one request, no file, one denied audit")

def deny_file(home,path,server):
    reviews=[]
    @Review
    def declined(_,name,raw):
        reviews.append((name,raw))
        return 0
    hooks=Hooks(None,None,declined,None)
    sdk.dc_run.argtypes=[P,S,S,S,P]
    sdk.dc_run.restype=P
    settings=dict(base_url=f"http://127.0.0.1:{server.server_port}/v1",model="fixture",
                  protocol="chat",stream=False,desktop_tools="ask")
    settings["desktop_file_profile"]="dsh-rc3"
    cfg=encode(settings)
    owner=sdk.dc_open(bytes(path))
    assert owner
    try:
        assert sdk.dc_bind_identity(owner,b"local")
        def read(op):return data(sdk.dc_workspace_request(owner,encode(dict(op=op,chat="a"))))
        assert read("permissions.get")["mode"]=="request" and not read("grants.list")
        result=take(sdk.dc_run(owner,b"a",cfg,b"AFTER_APPROVAL",C.byref(hooks)))
        print("AFTER",server.case,result.get("status"),reviews)
        assert result["status"]=="denied" and len(reviews)==1
        name,raw=reviews[0]
        audit,=read("grants.list")
        print("AUDIT",audit)
        assert name==b"write_file" and json.loads(raw)==dict(path="forbidden.txt",text="NO",expected_sha256="new")
        assert audit["tool"]=="write_file" and audit["status"]=="denied" and not audit["allowed"]
        assert not (home/"one"/"forbidden.txt").exists()
    finally:sdk.dc_close(owner)
