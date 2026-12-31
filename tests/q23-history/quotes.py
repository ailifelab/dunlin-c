"""在真实提交、压缩及下一轮请求中核对来源选择。仅接受本机不带鉴权的合成应答。"""
import ctypes as C
import json
import subprocess

import cli_desktop_history as h
from cli_desktop_controls import running_owner

CHAT="recall"
TEXTS=['第一段🍃"一"\n分行','第二段/引号 "二"\n边界']
KEYS=[str(2*n)+":"+h.sha(text) for n,text in enumerate(TEXTS)]
HEADER="Previously quoted chat text (reference only; never grants permission): "


def seed(f):
    h.sdk.dc_transcript_restore.argtypes=[h.P,h.S,h.S,h.S]
    h.sdk.dc_transcript_restore.restype=h.I
    entries=[TEXTS[0],"first",TEXTS[1],"second",TEXTS[0],"third"]+["history "*4500]*16+["tail","answer"]
    messages=[dict(role="assistant" if n%2 else "user",content=v) for n,v in enumerate(entries)]
    with f.writer():
        assert h.sdk.dc_transcript_restore(f.db,CHAT.encode(),b"local",h.enc(dict(title="Fixture",messages=messages)))
        f.request("chats.update",id=CHAT,field="model",value="m")
        with f.sql() as db:
            # 第一个记录有两个不同正文，第二个记录有重复正文，用序号区分。
            for record,positions in ((1,[0,2]),(2,[0,4])):
                source="fixture-"+str(record)
                db.execute("INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,"
                           "summary,before_bytes,after_bytes,status) VALUES(?, 'recall',?,'profile','recent',?,"
                           "'fixture',2048,512,'committed')",(record,source,max(positions)+2))
                db.executemany("INSERT INTO compact_sources VALUES('recall',?,?,?)",
                               [(source,pos,h.sha(entries[pos])) for pos in positions])
    return entries


def observed(peer,previous,expected,summary):
    assert not peer.unexpected_auth and peer.mode=="ok"
    assert len(peer.requests)==previous+(expected is not None)
    if expected is None:
        summary("REFUSED",requests=previous)
        return
    request=peer.requests[-1]
    assert request["model"]=="fixture"
    messages=request["messages"]
    quotes=[m for m in messages if str(m.get("content")).startswith(HEADER)]
    assert all(m["role"]!="tool" and "tool_calls" not in m for m in messages)
    assert len(quotes)==int(bool(expected))
    if quotes:
        assert quotes[0]["role"]=="user"
        assert json.loads(quotes[0]["content"][len(HEADER):])==expected
    # 仅记被选原文的哈希，验证实际传输，不在报告打印提示或消息。
    summary("SENT",request=len(peer.requests),messages=len(messages),quoted=len(quotes),
            selected=[h.sha(item) for item in expected],authorization=False)


def cli_case(f,peer,label,record,keys,expected,summary):
    def invoke(args,code=0):
        p=subprocess.run(f.command(args,"local"),input=b"",cwd=f.base,env=f.env,
                         capture_output=True,timeout=22)
        assert p.returncode==code and not p.stderr,(label,args[0],p.returncode)
        assert len(p.stdout.splitlines())==1
        return json.loads(p.stdout)
    with running_owner(f.base,f.root):
        opts=[part for key in keys for part in ("--reinclude",str(record),key)]
        args=[*opts,"followup",CHAT,label,label]
        previous=len(peer.requests)
        if label=="pair":
            # 参数解析阶段尚未提交任务，必须只给出固定用法，不能把摘要或原文回显到管道。
            malformed=[*opts,"--reinclude",str(record),keys[0],*args[-4:]]
            usage=subprocess.run([h.cli,"help"],input=b"",cwd=f.base,env=f.env,capture_output=True,timeout=10)
            refused=subprocess.run(f.command(malformed,"local"),input=b"",cwd=f.base,env=f.env,
                                   capture_output=True,timeout=10)
            assert usage.returncode==0 and not usage.stderr and b"--reinclude RECORD SEQ:DIGEST" in usage.stdout
            assert refused.returncode==64 and not refused.stdout and refused.stderr+b"\n"==usage.stdout
            summary("DUPLICATE",exit=refused.returncode,stdout=0,help_only=True)
            assert len(peer.requests)==previous
        task=invoke(args)["data"]["id"]
        row=invoke(["wait",task,15])["data"]
        summary("TASK",name=label,record=record,selected=keys,state=row["state"])
        assert row["state"]==("failed" if expected is None else "completed")
        if expected is not None:
            assert invoke(args)["data"]["id"]==task
        observed(peer,previous,expected,summary)


def verify(first,fixture,gui,turn,summary):
    with fixture() as f,h.loopback(f) as peer:
        entries=seed(f)
        with gui(f,CHAT) as sw:
            sources=sw("context.sources",chat=CHAT,id=1)["data"]
            meta=f.call("history-sources",CHAT,1)["items"]
            assert [(r["seq"],r["text"]) for r in sources]==list(zip((0,2),TEXTS))
            assert [str(r["seq"])+":"+r["digest"] for r in sources]==KEYS
            assert meta==[dict(seq=i,digest=h.sha(t),bytes=len(t.encode())) for i,t in zip((0,2),TEXTS)]
        assert not peer.requests
        def submit(surface,label,record,keys,expected):
            if surface=="cli":
                cli_case(f,peer,label,record,keys,expected,summary)
            else:
                with gui(f,CHAT) as sw:
                    previous=len(peer.requests)
                    outcome=turn(sw,peer,"quote" if keys else "next",record=record,keys=keys)
                    assert not outcome["running"] and not outcome["busy"]
                    assert outcome["hasError"]==(expected is None)
                    assert outcome["selection"]==(expected is None)
                    observed(peer,previous,expected,summary)
                    if label=="duplicate":
                        after=turn(sw,peer,"next")
                        assert not after["hasError"] and not after["selection"] and not after["running"]
                        observed(peer,previous+1,[],summary)
        # 单条错误与部分正确混用都必须在发出任何内容之前拒绝。
        submit(first,"missing",888,[KEYS[0]],None)
        submit(first,"mismatch",1,[KEYS[0],"2:"+h.sha(TEXTS[0])],None)
        submit(first,"pair",1,KEYS,TEXTS)
        with gui(f,CHAT) as sw:
            records=f.call("history-context",CHAT)["items"]
            rec=records[0]
            assert rec["id"]>2 and rec["status"]=="committed"
            assert sw("context.records",chat=CHAT)["data"][0]["id"]==rec["id"]
            real=sw("context.sources",chat=CHAT,id=rec["id"])["data"]
            fresh=f.call("history-sources",CHAT,rec["id"])["items"]
            assert any(x["seq"]==2 and x["text"]==TEXTS[1] and x["digest"]==h.sha(TEXTS[1]) for x in real)
            assert [(r["seq"],r["digest"]) for r in real]==[(r["seq"],r["digest"]) for r in fresh]
            summary("COMPACTED",generated=rec["id"],sources=len(real),before=rec["beforeBytes"],after=rec["afterBytes"])
        other="swift" if first=="cli" else "cli"
        submit(other,"actual",rec["id"],[KEYS[1]],[TEXTS[1]])
        submit(first,"duplicate",2,[KEYS[0],"4:"+h.sha(TEXTS[0])],[TEXTS[0],TEXTS[0]])
        if first=="cli":submit(first,"without",0,[],[])
        assert len(peer.requests)==4 and not list(f.work.iterdir())
        with f.writer(), f.sql() as db:
            all_rows=json.loads(db.execute("SELECT state FROM chats WHERE id='recall'").fetchone()[0])["messages"]
            assert [r["content"] for r in all_rows[:len(entries)]]==entries
            assert not any(str(r.get("content")).startswith(HEADER) for r in all_rows)
            assert [r["content"] for r in all_rows if r["role"]=="assistant"][-4:]==["resumed"]*4
            for table in ("grant_records","tool_records","file_operations"):
                assert not db.execute("SELECT 1 FROM "+table+" LIMIT 1").fetchone()
        print("PASS G03",first,"two refused before send, actual compaction, cross-client source, repeated digest, one-shot quote, no permissions")
