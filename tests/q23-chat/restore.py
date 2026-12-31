"""只使用隔离本地身份和自写计划，不建立任何模型连接。"""
import ctypes as C, hashlib, os, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_controls import sdk, data, encode, invoke
from desktop_fixture_sqlite import connect

def run(approved,temp):
    print("SCENARIO","approved" if approved else "returned")
    home=Path(temp).resolve()
    path=home/"profiles"
    path.mkdir(mode=0o700)
    work=home/"work"
    work.mkdir(mode=0o700)
    catalog=sdk.dc_identity_open(bytes(path))
    owner=sdk.dc_open(bytes(path))
    assert catalog and owner
    sdk.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p]
    assert sdk.dc_bind_identity(owner,b"local")
    def req(op,chat,**fields):
        return data(sdk.dc_workspace_request(owner,encode(dict(op=op,chat=chat,**fields))))
    def call(*args,**kwargs):
        result=invoke(path,"--identity","local","--json",*args,**kwargs)
        print("CLI",args,result)
        return result
    source="# 旧计划\n\n仅恢复正文。\n"
    digest=hashlib.sha256(source.encode()).hexdigest()
    try:
        for chat,count in (("a",22),("b",1)):
            assert sdk.dc_add_chat(owner,chat.encode(),chat.encode(),bytes(work))
            req("permissions.set",chat,mode="request")
            req("plan.set",chat,revision=0,enabled=True)
            for i in range(count):
                body=source if i==0 else "# history "+str(i)
                req("plan.draft.save",chat,draftRevision=i,plan=body)
                row=req("plan.draft.submit",chat,draftRevision=i+1)
                if approved and i==0 and chat=="a":
                    req("plan.draft.decide",chat,review=row["id"],draftRevision=i+1,
                        sha256=row["sha256"],decision="approved")
                    req("plan.set",chat,revision=2,enabled=True)
                else:
                    req("plan.draft.decide",chat,review=row["id"],draftRevision=i+1,
                        sha256=row["sha256"],decision="returned",feedback="原反馈")
            print("SEED",chat,count,req("plan.draft.get",chat))
    finally:
        sdk.dc_close(owner)
        sdk.dc_identity_close(catalog)
    # 只污染合成库中的一条历史记录，验证不能仅依赖存储的摘要字段。
    with connect(path/"conversations.sqlite") as db:
        assert db.execute("UPDATE chat_plan_reviews SET body='# Changed' WHERE chat='a' AND id=22").rowcount==1
    original=call("plan-review","a","1")
    assert original["sha256"]==digest and original["plan"]==source
    assert original["state"]==("approved" if approved else "returned")
    other=call("plan-draft","b")
    mode=call("plan-status","a")
    env=dict(os.environ,HOME=str(home),CFFIXED_USER_HOME=str(home),TMPDIR=str(home)+"/",XDG_CONFIG_HOME=str(home),XDG_DATA_HOME=str(home))
    cmd=[sys.argv[3],"--data-dir",str(path)]
    print("RUN",cmd)
    subprocess.run(cmd,env=env,timeout=45,check=True)
    saved=call("plan-draft","a")
    assert saved["draftRevision"]==23 and saved["plan"]==source and saved["pendingReview"]["id"]==24
    assert call("plan-review","a","1")==original and call("plan-status","a")==mode
    assert call("plan-draft","b")==other
    for chat in ("a","b"):
        def read(op):return data(sdk.dc_read_view(bytes(path),encode(dict(op=op,chat=chat))))
        assert read("permissions.get")["mode"]=="request" and not read("grants.list")
        assert call("messages",chat)["messages"]==[]
    assert not list(work.iterdir())
    print("PASS CLI persisted new revision, original review and feedback, unchanged mode, chat b, request permissions, zero grants/messages/files")

for approved in (False,True):
    with tempfile.TemporaryDirectory(prefix="restore-") as temp:
        run(approved,temp)
