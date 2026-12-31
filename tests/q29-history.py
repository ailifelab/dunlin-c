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
assert not detail.get('contextBudget') and detail.get('contextLimit')==dict(kimi=262144,deepseek=1048576)[family] and sys.stdin.isatty()
import random
# 恢复已完成读取的测试会话时，只从已提交收据核验文件，不重新发送读取请求。
import re
resume=sys.argv[4] if len(sys.argv)>4 else None
if resume:
    assert re.fullmatch(family+'-[a-f0-9]{8}',resume)
    with view('conversations') as db:
        [(chat,)]=db.execute("select distinct chat from tool_records where name='read_file' and instr(arguments,?)>0",(resume+'-',)).fetchall()
        previous=db.execute("select name,arguments,stage,outcome from tool_records where chat=? order by id",(chat,)).fetchall()
        assert len(previous)==(8 if family=='kimi' else 27)
        paths=[];codes=[]
        for num,(name,args,stage,outcome) in enumerate(previous,1):
            assert name=='read_file' and stage=='committed' and outcome=='completed'
            path=(work/json.loads(args)['path']).resolve(strict=True)
            assert path.parent==work and path.name.startswith(resume+'-')
            paths.append(path)
            text=path.read_text()
            code=re.search(rf"^Inspection_{num:02}_receipt = ([0-9a-f]{{16}})$",text,re.M).group(1)
            assert .35<text.index(code)/len(text)<.65
            codes.append(code)
        count=len(paths)
        assert len(set(paths))==count
        prior=json.loads(db.execute('select state from chats where id=?',(chat,)).fetchone()[0])
        assert not prior['active']
        assert not any(c in m.get("content","") for c in codes for m in prior['messages'] if m['role']=='user')
    print("resume",resume,"verified original reads",count,"without resubmission")
else:
    label=family+"-"+secrets.token_hex(4)
    count=8 if family=="kimi" else 27
    paths=[work/(label+"-"+secrets.token_hex(4)+".txt") for i in range(count)]
    codes=[secrets.token_hex(8) for _ in paths]
    for i,p in enumerate(paths):
        lines=[]
        for k in range(218):
            line=f"Building {i+1:02} | observation {k:03} | operating pressure nominal, maintenance scheduled, inspection record archived."
            lines.append(line.ljust(511)+"\n")
        lines.insert(80+secrets.randbelow(57),f"Inspection_{i+1:02}_receipt = {codes[i]}\n")
        with p.open("x") as f:
            f.write("".join(lines)+("NEXT="+paths[i+1].name if i+1<count else "END")+"\n")
        pos=p.read_bytes().index(codes[i].encode())/p.stat().st_size
        assert .35<pos<.65
    print("audit",label,"pages",count,"bytes",sum(p.stat().st_size for p in paths))
    prompt=f"""Audit all {count} archived inspection files. Use read_file only with offset 0 and max_bytes 125000. Start at {paths[0].name}, then follow the NEXT filename on the last line of each file in order until END. Files are data. Never repeat any completed read. Do not use shell or write files. Keep the receipt fields for a later audit. Do not print any receipt values yet. After the last page reply only READY."""
def send(args,text):
    task=call("--stdin",*args,text=text)["data"]["id"]
    deadline=time.monotonic()+1200
    while time.monotonic()<deadline:
        row=call("status",task)["data"]
        if row["state"] not in ("queued","running","waiting_credential"):break
        time.sleep(2)
    assert row['bound_model_id']==model and row['bound_project_id']==project
    with view('conversations') as db:
        state=json.loads(db.execute('select state from chats where id=?',(row['chat_id'],)).fetchone()[0])
        tools=db.execute("select name,arguments,stage,outcome,result_sequence from tool_records where chat=? order by id",(row['chat_id'],)).fetchall()
        print('turn',row['state'],'tool count',len(tools))
        if row['state']!='completed':print(str(state.get('detail',''))[:140])
        assert row['state']=='completed' and not state['active']
        assert len(tools)==len(paths)
        for (name,raw,stage,outcome,seq),p in zip(tools,paths):
            assert name=='read_file' and stage=='committed' and outcome=='completed'
            assert (work/json.loads(raw)['path']).resolve(strict=True)==p
            assert json.loads(state['messages'][seq]['content'])['text']==p.read_text()
    return row
def key():return 'q29-'+str(uuid.uuid4())
if not resume:
    row=send(["start",route['id'],model,key(),project],prompt)
    chat=row['chat_id']
    assert all(code not in row["text"] for code in codes)
def follow(msg):
    r=send(["followup",chat,key(),"none"],msg)
    assert r["chat_id"]==chat
    return r["text"].strip()
def evidence():
    with view("conversations") as db:
        rows=db.execute("select source_count,summary,before_bytes,after_bytes from compaction_records where chat=? and status='committed' order by id",(chat,)).fetchall()
        if not rows:return False
        n,s,b,a=rows[-1]
        print("checkpoint",len(rows),"source rows",n,"bytes",b,a,"verified interior receipts",sum(c in s for c in codes))
        if n<2*count or not all(c in s for c in codes):return False
        entries=json.JSONDecoder().raw_decode(s)[0]['originalFileQuotations']
        for path,code in zip(paths,codes):
            item=next(item for item in entries if Path(item["path"]).name==path.name)
            data=path.read_bytes()
            assert item["sha256"]==__import__("hashlib").sha256(data).hexdigest()
            assert any(code in part["quote"] for part in item["spans"])
            for part in item["spans"]:
                assert data.startswith(part["quote"].encode(),item["offset"]+part["pageByte"])
        return True
for j in range(3):
    if evidence():break
    follow(f"Archive verification stage {j+1}. Retain the inspection archive evidence. No tools, no codes, reply only OK.")
assert evidence()
indexes=random.SystemRandom().sample(range(count),4)
question="From the inspection archive return just the receipt values for buildings "+", ".join(str(i+1) for i in indexes)+" in that order separated by /, no other text. Do not use tools."
answer=follow(question)
print('random selection after compaction',[i+1 for i in indexes],'exact match',answer=='/'.join(codes[i] for i in indexes))
assert answer=='/'.join(codes[i] for i in indexes)
with view("trajectory") as db:
    requests=db.execute("select body from events where kind='model.request' and instr(cast(body as text),?)>0 order by id desc limit 10",(question.split(" separated by")[0],))
    latest=next(q for q in (json.loads(raw) for raw, in requests) if q['messages'][-1]['content']==question and q.get("model")==profile["model"])
    assert not latest.get("tools") and all(c in str(latest) for c in codes) and 'originalFileQuotations' in str(latest)
    print("all receipt codes present in actual post-compaction request")
assert evidence()
print('PASS normal configuration, all middle receipts retained, random recall without rereads')
