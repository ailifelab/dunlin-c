"""只切换合成聊天的模型配置，不生成内容或执行动作。"""
import ctypes as C, os, pty, select, subprocess, sys, json
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_models as m
root=Path(sys.argv[3])/"meter"
root.mkdir()
lib=m.sdk
lib.dc_transcript_restore.argtypes=[m.P,m.S,m.S,m.S]
lib.dc_messages.argtypes,lib.dc_messages.restype=[m.P,m.S],m.P
def history(db):
    p=lib.dc_messages(db,b"long")
    try:return json.loads(C.string_at(p))
    finally:lib.dc_free(p)
def meta(db,name):
    return m.request(db,"chats.metadata",id=name)
with m.writer(root) as (_,db):
    assert lib.dc_bind_identity(db,b"local")
    target=dict(id="target",name="small",endpoint="http://127.0.0.1:9/v1",model="small",protocolName="chat",
                authentication="none",maxOutput=128,deploymentLimit=1024,contextBudget=1024,contextReserve=128)
    original=dict(target,id="source",model="source",name="large",deploymentLimit=32768,contextBudget=32768)
    m.request(db,"config.save",revision=0,models=[target,original],providers=[])
    for name in ("long","peer"):
        assert lib.dc_transcript_restore(db,name.encode(),b"local",m.encode(dict(title=name,messages=[
            dict(role="user",content="x"*4500),dict(role="assistant",content="OK")])))
        m.request(db,"chats.update",id=name,field="model",value="source")
    before,peer=history(db),meta(db,"peer")
    plan=m.request(db,"chats.model.preview",chat="long",target="target",revision=1)
    print("E03 preview",plan)
    assert plan["contextFit"]=="requires_compaction" and plan["historyEstimateTokens"]>=plan["inputBudget"]
for n in (767,768,1142):
    budget=m.call(root,"profile-budget","target",str(n))
    print("E03 protected",n,budget)
    assert budget["canFit"]==(n<768)
for answer in [b"n\n",b"yes\n"]:
    a,b=pty.openpty()
    try:
        with subprocess.Popen(m.command(root,("switch-model","long","target"),1),stdin=b,stderr=b,stdout=subprocess.PIPE) as proc:
            prompt=b""
            while b"[y/N]" not in prompt:
                ready=select.select([a,proc.stdout],[],[],8)[0]
                if a not in ready:break
                prompt+=os.read(a,4096)
            print("E03 prompt",prompt)
            if b"[y/N]" in prompt:
                assert b"long" in prompt and b"target" in prompt and b"Switch next turn" in prompt
                os.write(a,answer)
            output=proc.communicate(timeout=8)[0]
            print("E03 result",answer.strip(),proc.returncode,output[:220])
    finally:os.close(a);os.close(b)
    with m.writer(root) as (_,db):
        assert before==history(db) and meta(db,"peer")==peer
        current=meta(db,"long")["model"]
        print("E03 durable",current,"history unchanged, peer unchanged")
        if answer.startswith(b"n"):assert current=="source"
        if current!="source" and b"compact" not in prompt.lower():
            print("FAIL E03 over-budget switch without compaction warning")
            sys.exit(1)
        assert b"Estimated history 1142 tokens, input budget 768 tokens" in prompt
        assert b"Summaries may omit details" in prompt and b"will not be replayed" in prompt
        assert b"continuation state" in prompt and b"Original history stays saved" in prompt
        assert (proc.returncode,current)==((1,"source") if answer.startswith(b"n") else (0,"target"))
draft=m.call(root,"--stdin","history-budget","long","target",rev=1,body=b"x"*4500)
print("E03 protected draft",draft)
assert not draft["canFit"] and draft["protectedInput"]>=768 and draft["minimumWindow"]>1024
with m.writer(root) as (_,db):
    assert history(db)==before and meta(db,"peer")==peer and meta(db,"long")["model"]=="target"
print("PASS E03 compaction notice, decline and apply, protected floor at 768")
# 插入测试专用的不可计量续接片段，仅验证预览与拒绝，禁止回显私有内容。
from contextlib import closing
def preview_notice(expected,absent):
    a,b=pty.openpty()
    try:
        with subprocess.Popen(m.command(root,("switch-model","long","source"),1),stdin=b,stderr=b,stdout=subprocess.PIPE) as proc:
            prompt=b""
            while b"[y/N]" not in prompt:
                assert a in select.select([a,proc.stdout],[],[],8)[0]
                prompt+=os.read(a,4096)
            print("E03 review",prompt)
            assert expected in prompt and absent not in prompt and b"private-opaque" not in prompt
            os.write(a,b"n\n")
            proc.communicate(timeout=10)
            assert proc.returncode==1
    finally:
        os.close(a);os.close(b)
    with m.writer(root) as (_,db):
        assert meta(db,"long")["model"]=="target" and meta(db,"peer")==peer
preview_notice(b"Estimated history",b"Compact history")
with m.writer(root),closing(m.fixture_connect(root/"conversations.sqlite")) as db:
    state=json.loads(db.execute("select state from chats where id='long'").fetchone()[0])
    state["messages"][1]["_dunlin_provider"]={"version":1,"protocol":"responses","reasoning":{"encrypted_content":"private-opaque"}}
    raw=json.dumps(state)
    db.execute("update chats set state=? where id='long'",(raw,))
    db.commit()
preview_notice(b"History is unmeasured",b"Estimated history")
with m.writer(root),closing(m.fixture_connect(root/"conversations.sqlite")) as db:
    assert db.execute("select state from chats where id='long'").fetchone()[0]==raw
print("PASS E03 within budget and unmeasured capsule, decline preserves exact state")
