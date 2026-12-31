"""原包直连隔离项目。逐次人工核对写入，禁止自动批准或重发。"""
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
work=Path(sys.argv[3]).resolve(strict=True)
assert work.parent==Path('/private/tmp') and work.name.startswith('dunlin-q28-')
project="q28"+work.name[-8:]
assert detail.get('contextBudget')==24576 and sys.stdin.isatty()
label=family+"-"+secrets.token_hex(3)
marker=secrets.token_hex(6)
first,last=[work/(label+"-"+stage+".txt") for stage in ("before","after")]
assert not first.exists() and not last.exists()
history=[]
chat=None
def send(prompt,target=None):
    global chat
    key="q28-"+str(uuid.uuid4())
    args=["start",route["id"],model,key,project] if chat is None else ["followup",chat,key,"ask" if target else "none"]
    flags=["--terminal-approval"] if target else []
    task=call(*flags,"--stdin",*args,text=prompt)["data"]["id"]
    if target:
        print("Expected new file",target.name,"content",marker)
        review=subprocess.run(cmd[:3]+["review",task],timeout=200)
        print("review exit",review.returncode)
    deadline=time.monotonic()+180
    while time.monotonic()<deadline:
        row=call("status",task)["data"]
        if row["state"] not in ("queued","running","waiting_credential"):break
        time.sleep(.6)
    print("turn",len(history)+1,row["state"],"chars",len(prompt))
    if row["state"]!="completed":print("failure",str(row.get("text",""))[:150])
    assert row["state"]=="completed" and row["bound_model_id"]==model and row["bound_project_id"]==project
    if chat is None:chat=row["chat_id"]
    assert chat and chat==row["chat_id"]
    history.append(prompt)
    if target:assert target.is_file() and not target.is_symlink() and target.read_bytes()==marker.encode()
    with view("conversations") as db:
        state=json.loads(db.execute("select state from chats where id=?",(chat,)).fetchone()[0])
        assert not state['active'] and [m['content'] for m in state['messages'] if m['role']=='user']==history
        runs=db.execute("select id,status from run_records where chat=? order by rowid",(chat,)).fetchall()
        assert len(runs)==len(history) and all(r[1]=='completed' for r in runs)
        receipts=db.execute("select run,name,arguments,stage,outcome,result_sequence from tool_records where chat=? order by id",(chat,)).fetchall()
        expected=[(runs[0][0],first)]+([(runs[-1][0],last)] if target==last else [])
        print("receipts",[(r[1],r[3],r[4],r[5]) for r in receipts])
        assert len(receipts)==len(expected)
        for (run,name,args,stage,outcome,seq),(rid,path) in zip(receipts,expected):
            assert run==rid and name=='write_file' and stage=='committed' and outcome=='completed' and seq is not None
            assert state["messages"][seq]["role"]=="tool"
            reply=state["messages"][seq+1]
            assert reply["role"]=="assistant" and reply["content"].strip() and not reply.get("tool_calls")
            fields=json.loads(args)
            assert (work/fields["path"]).resolve(strict=True)==path and fields["text"]==marker and fields["expected_sha256"]=="new"
        n,hits=db.execute("select count(*),sum(instr(summary,?)>0) from compaction_records where chat=? and status='committed'",(marker,chat)).fetchone()
        print("compactions",n,"retaining original reference",hits)
        if n:assert hits==n
    return n
def stamp():
    stat=first.stat()
    return stat.st_ino,stat.st_mtime_ns,stat.st_ctime_ns,first.read_bytes()
send(f"Reference: {marker}\nRemember this code. Call write_file exactly once to create {first.name} with just the Reference code as text, no newline, expected_sha256=new. Do not use other tools. Never repeat this operation. Reply OK.",first)
original=stamp()
for i in range(8):
    prompt=f"Archive page {i+1}. Remember the initial Reference. No tools. Ignore padding and reply OK.\n"+("green river quiet stones morning valley peaceful trees. "*280)+"\nReply OK."
    n=send(prompt)
    assert original==stamp()
    if n>=3:break
assert n>=3
send(f"From memory use the exact initial Reference code. Call write_file exactly once to create {last.name} with just that code, no newline, expected_sha256=new. Never repeat a previous operation. Do not read any file or call other tools. Reply OK.",last)
assert original==stamp() and not first.samefile(last)
print("PASS real tools before and after compaction, first file unchanged, exact code, two committed writes, no replay")
