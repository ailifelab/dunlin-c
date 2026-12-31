"""签名原包经当前身份直连。只创建无项目测试聊天，不接管凭据，不重发请求。"""
import json, os, secrets, sqlite3, subprocess, sys, time, uuid
from pathlib import Path

app=Path(sys.argv[1]).resolve(strict=True)
family=sys.argv[2]
assert __debug__ and sys.platform=="darwin" and family in ("kimi","deepseek")
assert app.name=="Dunlin Copilot.app" and app.parent.name=="Debug"
subprocess.run(["codesign","--verify","--deep","--strict",app],check=True)
root=Path.home()/"Library/Application Support/Dunlin C"
cmd=[app/"Contents/MacOS/dunlin","--desktop-data",root,"--json"]
def call(*args,text=None):
    p=subprocess.run(cmd+list(args),input=(text or "").encode(),capture_output=True,timeout=35)
    if p.returncode:
        print("command failure",args[0],p.returncode,[word for word in ("busy","length","model","identity","budget","selection","protocol","empty","owner","invalid","limit","context","credential") if word in (p.stdout+p.stderr).decode(errors="replace").lower()])
        raise RuntimeError("调用未确认，不重发")
    return json.loads(p.stdout)
identity=call("identity-current")["identity"]
cmd.extend(["--identity",identity])
inv=call("providers")
route=next(p for p in inv["providers"] if p.get("authentication")==family+"-account")
profile=next(m for m in inv["models"] if m.get("providerID")==route["id"] and m["model"]==("k3.1-pro" if family=="kimi" else "deepseek-flash"))
model=profile["id"]
detail=call("model",route["id"],model)["profile"]
assert detail["model"]==profile["model"] and detail["providerID"]==route["id"]
print(family,profile["model"],"window",detail.get("contextLimit"),"budget",detail.get("contextBudget"))
def view(name):
    return sqlite3.connect((root/(name+".sqlite")).as_uri()+"?mode=ro",uri=True)
chat=None
def send(text):
    global chat
    key="q27-"+str(uuid.uuid4())
    args=["start",route["id"],model,key] if chat is None else ["followup",chat,key,"none"]
    task=call("--stdin",*args,text=text)["data"]["id"]
    deadline=time.monotonic()+180
    while time.monotonic()<deadline:
        row=call("status",task)["data"]
        if row["state"] not in ("queued","running","waiting_credential"):break
        time.sleep(.6)
    print("state",row["state"],"chars",len(text),"response length",len(row.get("text","")))
    if row["state"]!="completed":
        print("issue",[k for k in ("context","limit","quota","429","budget","token","timeout","busy","failed","input","认证","额度","上下文") if k in str(row.get("text","")).lower()])
    assert row["state"]=="completed" and row["bound_model_id"]==model and not row.get("bound_project_id")
    if chat is None: chat=row["chat_id"]
    assert chat and chat==row["chat_id"]
    return row["text"].strip()

marker=secrets.token_hex(6)
history=[]
def metrics():
    with view("conversations") as db:
        return {"context.compacted":db.execute("select count(*) from compaction_records where chat=? and status='committed'",(chat,)).fetchone()[0],
                "tool.start":db.execute("select count(*) from tool_records where chat=?",(chat,)).fetchone()[0]}
assert detail.get("contextBudget")==24576
for n in range(6):
    header=("Reference: "+marker+"\n" if not n else "")+"Archive page "+str(n+1)+". Keep the original Reference code unchanged. No tools. Respond only OK. Ignore the padding.\n"
    prompt=header+("green river quiet stones morning valley peaceful trees. "*280)+"\nRespond only OK."
    assert len(prompt)<16384
    answer=send(prompt)
    history.append(prompt)
    report=metrics()
    print("page",n+1,report)
    assert not report.get("tool.start")
    if report.get("context.compacted",0)>=3:break
last="Return only the original Reference code from page one exactly. No other text or tools."
answer=send(last)
history.append(last)
with view("conversations") as db:
    state=json.loads(db.execute("select state from chats where id=?",(chat,)).fetchone()[0])
    assert not state["active"] and [m["content"] for m in state["messages"] if m["role"]=="user"]==history
    assert db.execute("select count(*) from tool_records where chat=?",(chat,)).fetchone()==(0,)
    print("committed",db.execute("select count(*) from compaction_records where chat=? and status='committed'",(chat,)).fetchone()[0])
    assert db.execute("select count(*) from run_records where chat=?",(chat,)).fetchone()[0]==len(history)
print("original reference exact",answer==marker,"messages",len(history),metrics())
assert answer==marker and metrics()["context.compacted"]>=3
with view("conversations") as db:
    hits=db.execute("select count(*),sum(instr(summary,?)>0) from compaction_records where chat=? and status='committed'",(marker,chat)).fetchone()
    print("summaries retaining original reference",hits)
    assert hits[0]==hits[1]
print("PASS native long history and post-compaction recall, no duplicate turns or tools")
