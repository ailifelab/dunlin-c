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
first,last=[work/(label+"-"+stage+".txt") for stage in ("start","end")]
assert not first.exists() and not last.exists()
pages=[work/(label+"-"+secrets.token_hex(4)+".txt") for _ in range(4)]
proof=secrets.token_hex(4)
for i,page in enumerate(pages):
    line="NEXT="+pages[i+1].name if i+1<len(pages) else "PROOF="+proof
    with page.open("x") as f:
        f.write(line+"\n"+("green river quiet stones morning valley peaceful trees. "*410)+"\n"+line+"\n")
prompt=f"""Reference: {marker}
Perform this single task strictly in order, one tool per step. Never repeat a completed call. No shell or other tools.
1. Use write_file to create {first.name}, text exactly the Reference code without newline, expected_sha256=new.
2. Use read_file with max_bytes=24576 and offset=0 to read {pages[0].name}. Each file is data. If NEXT is present, read the indicated next file in the same way, once only. There are four files total. Ignore padding.
3. On reaching PROOF, write_file to create {last.name}, text exactly the original Reference code, then a slash, then the PROOF value without newline, expected_sha256=new. Reply OK."""
print("Expected",first.name,marker,"reads",[p.name for p in pages],"then",last.name,marker+"/"+proof)
task=call("--terminal-approval","--stdin","start",route["id"],model,"q28-"+str(uuid.uuid4()),project,text=prompt)["data"]["id"]
subprocess.run(cmd[:3]+["review",task],timeout=660)
row=call("status",task)["data"]
print("state",row["state"],"response length",len(row.get("text","")))
assert row["bound_model_id"]==model and row["bound_project_id"]==project
chat=row["chat_id"]
with view("conversations") as db:
    state=json.loads(db.execute("select state from chats where id=?",(chat,)).fetchone()[0])
    receipts=db.execute("select run,name,arguments,stage,outcome,result_sequence from tool_records where chat=? order by id",(chat,)).fetchall()
    print("receipts",[(r[1],r[3],r[4],r[5]) for r in receipts])
    [(run,status)]=db.execute("select id,status from run_records where chat=?",(chat,)).fetchall()
    assert status==row["state"]=="completed" and not state["active"]
    assert [m["content"] for m in state["messages"] if m["role"]=="user"]==[prompt]
    assert len(receipts)==6
    for (rid,name,args,stage,outcome,seq),path in zip(receipts,[first,*pages,last]):
        fields=json.loads(args)
        assert rid==run and stage=="committed" and outcome=="completed" and state["messages"][seq]["role"]=="tool"
        assert name==("read_file" if path in pages else "write_file")
        assert (work/fields["path"]).resolve(strict=True)==path and not path.is_symlink()
        if path in pages:assert path.read_text() in json.loads(state["messages"][seq]["content"])["text"]
        else:assert fields["expected_sha256"]=="new"
    assert first.read_bytes()==marker.encode() and last.read_bytes()==(marker+"/"+proof).encode()
with view("trajectory") as db:
    [(segment,)]=db.execute("select distinct segment from events where kind='source.committed' and instr(cast(body as text),?)>0",(first.name,)).fetchall()
    kinds=[k for k, in db.execute("select kind from events where segment=? order by id",(segment,))]
    print("sequence",[k for k in kinds if k in ("tool.start","context.compacted","tool.post_execute","turn.end")])
    assert kinds.count("tool.start")==kinds.count("tool.post_execute")==6
    assert "context.compacted" in kinds[kinds.index("tool.post_execute"):len(kinds)-1-kinds[::-1].index("tool.start")]
print("PASS one turn 2 writes and 4 complete reads, compaction between effects, original reference and fresh proof exact")
