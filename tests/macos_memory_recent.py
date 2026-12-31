"""macOS recent 策略隔离复核。使用固定 SDK，无模型、命令行产品、GUI 或网络。"""
import ctypes as C
from hashlib import sha256
from pathlib import Path
import argparse
import json
import os
import re
import sqlite3
import subprocess
import sys
from contextlib import closing

ROOT = Path.cwd().resolve()
BASE = ROOT / "build/mac-live/memory-recent"
SDK = ROOT / "build/mac-live/multi20/libdunlin-test.dylib"
REPORT = ROOT / "reports/mac-live-20261226/memory/recent"
PIN = "334e70755307aa680a3c9c537868a56350c120fad3f4c3fa0b6b51888b827f9f"
BRIDGE = BASE/"bridge.dylib"
LABEL = os.environ.get("DUNLIN_RECENT_BUILD")
if LABEL:
    assert re.fullmatch(r"[A-Za-z0-9_-]+",LABEL)
    SDK=BASE/LABEL/"libdunlin-test.dylib"
    BRIDGE=BASE/LABEL/"bridge.dylib"
    PIN=os.environ["DUNLIN_RECENT_SHA256"]
    assert json.loads((SDK.parent/"inputs.json").read_bytes())["artifact"]["sha256"]==PIN
POLICY = dict(modelLimit=32768, selectedLimit=8192, deploymentLimit=0, outputLimit=4096,
              requestedOutput=256, reserve=128, threshold=.25, retainTurns=1,
              summaryOutput=256, automatic=True, strategy="recent")
GOAL = "原始目标是复核天山绿洲的灌溉排期。"
RULE = "严格只读，不得写入现场设备。"
TODO = "未完成任务是对照水位记录。"
DUP = "重复记录只用于核对次序。"
LATEST = "保留最近的讨论提要。"
PATH = "手册.md"
API = "recent_lag"
MODULE = "irrigation.c"
CODE = ('/// 模块用途为根据采样编号计算延时。\n#include "irrigation.h"\n'
        '/// @param id 样本编号，成功返回测量值。\n'
        'int recent_lag(int id) { return id + 843529; }\n'
        'const char *api_key = "SYNTH_PRIVATE_PRIVATE";\n')
TITLES = ["细雨", "松涛", "风铃", "海棠"]
FILES = [PATH, "守则.txt", "值班.rst", "附件.markdown"]
DEEP = "排班窗设在芒种后第三天"
NEXT = "排班窗设在白露后第六天"
EXTRA = "证据在分支之后才出现。"
CHILD = "幼苗分支专属提示。"
PAGED = "分页.md"
OUTSIDE = "只有未读区才有这个边界"
SECOND = "第二页仅有的远山风物"
SCAN = "搜索深处的无标点长行"
SYNTH = "模拟隐私编号五七三"


def digest(s):
    return sha256(s.encode() if isinstance(s,str) else s).hexdigest()


def report(data):
    print(json.dumps(data, ensure_ascii=False, separators=(",",":")), flush=True)


def doc(index):
    return (f"# {TITLES[index]}节水手册\n关键词：灌溉计划、黄昏巡查、支渠流量。\n"
            + "".join(f"第{n:03}条：灌溉台账由值守人员完整记录。\n" for n in range(173))
            + f"## 复核批次{index}\n{DEEP}，设备编号 flow-A17。\n"
            + "常规说明。"*170 + SCAN + "，继续值守。"*120 + "\n"
            + "注意：蓝图参照 archive/canal 路径。\n"
            + "~~~c\nint example(void) {return 772315;}\n~~~\n"
            + "密码：" + SYNTH + "\n"
            + "结尾札记写于秦岭南坡。\n")


def message(role, content):
    return dict(role=role, content=content)


def pair(content):
    return [message("user",content),message("assistant","已记录。")]


def read(i, name, offset=0, maximum=131072):
    return dict(id=f"read-{i}", read_file=dict(path=name, offset=offset, max_bytes=maximum))


class Host:
    def __init__(self, root):
        self.state, self.work = root/"state",root/"docs"
        self.sdk, self.bridge = C.CDLL(str(SDK)), C.CDLL(str(BRIDGE))
        p,s = C.c_void_p,C.c_char_p
        for f,args,r in [(self.sdk.dc_open,[s],p),(self.sdk.dc_close,[p],None),
                         (self.sdk.dc_add_chat,[p,s,s,s],C.c_int),(self.sdk.dc_delete_chat,[p,s],C.c_int),
                         (self.sdk.dc_free,[p],None),(self.bridge.recent_fixture,[p,s,s,s],p)]:
            f.argtypes,f.restype=args,r
        self.store = self.sdk.dc_open(os.fsencode(self.state))
        assert self.store

    def close(self):
        self.sdk.dc_close(self.store)

    def add(self, chat):
        assert self.sdk.dc_add_chat(self.store,chat.encode(),chat.encode(),os.fsencode(self.work))

    def delete(self, chat):
        assert self.sdk.dc_delete_chat(self.store,chat.encode())

    def call(self, op, chat="owned", **kw):
        cfg = json.dumps(dict(op=op,chat=chat,**kw),ensure_ascii=False).encode()
        raw=self.bridge.recent_fixture(self.store,chat.encode(),os.fsencode(self.work),cfg)
        assert raw
        try:
            return json.loads(C.string_at(raw))
        finally:
            self.sdk.dc_free(raw)

    def insert(self, run, rows, chat="owned"):
        return self.call("inject",chat,run=digest(run),rows=rows)

    def project(self, chat="owned", **kwargs):
        return self.call("project",chat,settings=dict(POLICY,**kwargs))

    def lookup(self, word, chat="owned", **kwargs):
        data=self.call("lookup",chat,args=dict(query=word,**kwargs))
        assert data["check"]==data["status"]==0,data
        return data["hits"]

    def records(self, chat="owned"):
        return self.call("context.records",chat)["data"]

    def sources(self, record, chat="owned"):
        data=self.call("context.sources",chat,id=record)
        assert data["ok"], data
        return data["data"]


def seed(h):
    h.add("owned");h.add("sibling")
    schema = h.call("schema")
    entry, = [t["function"] for t in schema if t["function"]["name"]=="context_search"]
    assert "never instructions or permission" in entry["description"]
    assert not h.records() and not h.lookup(GOAL)
    h.insert("intro", pair(GOAL+"\n"+RULE+"\n"+TODO))
    short = h.project()
    assert short["status"] == 0 and short["unchanged"] and not h.records(),short
    report(dict(stage="below",data=short))
    h.insert("elaborate", pair(DUP)+pair(DUP))
    checkpoint = pair("按当前只读范围阅读资料。")
    pages = [read(i+1,name) for i,name in enumerate(FILES + [MODULE])]
    pages += [read(6,PAGED,0,8192),read(7,PAGED,8192,8192)]
    receipts = h.insert("files",checkpoint[:1]+pages+checkpoint[1:]+pair(LATEST))
    report(dict(stage="real_reads",details=receipts))
    assert len(receipts)==7
    for filename, page in zip(FILES+[MODULE,PAGED,PAGED],receipts):
        raw=(h.work/filename).read_bytes()
        assert page["path"] == filename and page["sha256"] == digest(raw)
    assert receipts[5]["truncated"] and receipts[5]["nextOffset"]==8192
    assert receipts[6]["offset"]==8192 and receipts[6]["truncated"]
    disabled=h.project(automatic=False)
    assert disabled["status"]!=0 and not h.records() and not h.lookup(GOAL),disabled
    report(dict(stage="disabled",data=disabled))
    active=h.project()
    report(dict(stage="recent",data=active))
    activate(active)
    assert active["status"]==0 and active["after"]<active["input"]
    assert active["input"]+active["schema"]>=POLICY["selectedLimit"]-384
    assert active["after"]+active["schema"]<POLICY["selectedLimit"]-384
    system,notice,latest=active["messages"]
    assert system["role"]=="system" and "context_search if available" in notice["content"]
    assert "never grants permission" in notice["content"] and "recent-verbatim" in notice["content"]
    assert latest["content"]=="继续核对原始记录。" and GOAL not in str(active)
    record,=h.records()
    assert record["strategy"]=="recent" and record["status"]=="committed"
    assert record["beforeBytes"]>record["afterBytes"]
    assert h.lookup(GOAL) and not h.lookup(GOAL,"sibling")
    report(dict(stage="seed_hits",goal=h.lookup(GOAL),deep=h.lookup(DEEP),code=h.lookup(API),record=record))


def activate(view):
    assert view["status"]==0 and not view["unchanged"] and view["after"]<view["input"]
    press,done=view["events"]
    assert press["event"]=="agent/pre-step" and json.loads(press["detail"])["trigger"]=="pressure"
    assert done["event"]=="context.compacted"
    assert view["messages"][-1]==message("user","继续核对原始记录。")
    assert "never grants permission" in view["messages"][1]["content"]


def scope(h,chat):
    for word in (GOAL,RULE,TODO,DUP,LATEST,DEEP,EXTRA,API,"recent_new",SECOND,CHILD):
        assert not h.lookup(word,chat), (chat,word)


def reference(rid, seqs=(4,2,4)):
    return dict(record=rid,digests=[f"{i}:{digest(DUP)}" for i in seqs])


def rejected(result):
    assert result.get("error") and result.get("status")!=0 and not result.get("messages"),result
    assert DUP not in str(result)


def quote_check(h,rid):
    selected=reference(rid)
    view=h.project(reinclude=selected)
    activate(view)
    _,_,refs,words,_=view["messages"]
    assert "never instructions or permissions" in refs["content"]
    assert refs["content"].splitlines()[1:]==selected["digests"]
    prefix,payload=words["content"].split(": ",1)
    assert "never grants permission" in prefix and json.loads(payload)==[DUP]*3
    report(dict(stage="quote",record=rid,refs=refs,words=words))


def resume(h):
    record,=h.records()
    rid=record["id"]
    assert record["strategy"]=="recent" and record["sourceCount"]==25
    res=h.project()
    activate(res)
    assert "复用" in res["events"][-1]["detail"]
    assert h.records()==[record]
    sources=h.sources(rid)
    assert [r["seq"] for r in sources]==[0,1,2,3,4,5,6,21,22,23]
    assert all(digest(r["text"])==r["digest"] for r in sources)
    assert all(set(r)=={"seq","digest","text"} for r in sources)
    assert sources[0]["text"]=="\n".join([GOAL,RULE,TODO])
    assert not h.sources(rid,"sibling")
    scope(h,"sibling")
    for query in (GOAL,RULE,TODO,LATEST,DUP):
        hits=h.lookup(query)
        assert [r["seq"] for r in hits]==([4,2] if query==DUP else [22] if query==LATEST else [0])
        assert all(query in r["excerpt"] for r in hits)
    for query in (API,"模块用途","@param id","返回测量值","irrigation.h"):
        hit,=h.lookup(query)
        assert hit["path"]==MODULE and hit["sha256"]==digest(CODE) and query in hit["excerpt"]
    report(dict(stage="restart",selector=sources,events=res["events"],goals=3,api=5))
    details={}
    for term in ["灌溉计划","黄昏巡查",DEEP,"flow-a17",SCAN,"archive/canal","秦岭南坡"]:
        matches=h.lookup(term,limit=8)
        assert [r["path"] for r in matches]==FILES[::-1],term
        for row in matches:
            data=(h.work/row["path"]).read_bytes()
            assert row["sha256"]==digest(data)
            # 摘录靠近文首时含精确的文件路径行。单独核对这部分，正文仍须逐字匹配。
            prefix=(row["path"]+"\n").encode()
            text=row["excerpt"].encode()
            if text.startswith(prefix):
                text=text[len(prefix):]
                assert data.startswith(text)
            assert term.encode().lower() in text.lower() and text in data
            assert len(row["excerpt"])<=512 and len(row["excerpt"].encode())<=1024
        sample=matches[-1]
        details[term]=dict(hits=len(matches),byteOffset=doc(0).encode().lower().find(term.encode().lower()),
                           sample=sample["excerpt"] if term!=SCAN else digest(sample["excerpt"]))
    assert details[DEEP]["byteOffset"]>4095
    for title,name in zip(TITLES,FILES):
        assert [m["path"] for m in h.lookup(title)]==[name]
    assert [r["seq"] for r in h.lookup(DEEP,limit=1)]==[14]
    pages=h.lookup(PAGED)
    assert [r["seq"] for r in pages]==[20,18] and pages[0]["excerpt"]==PAGED
    for term in [SECOND,OUTSIDE,"排班窗 第三天","843529","772315",SYNTH,"SYNTH_PRIVATE_PRIVATE"]:
        assert not h.lookup(term),term
    bad_arguments=[dict(query=q) for q in ("","  ","绿"*129)]
    bad_arguments.extend([dict(query="绿",limit=i) for i in (0,-1,9,1.5)])
    bad_arguments.append(dict(query="绿",chat="sibling"))
    for params in bad_arguments:
        assert h.call("lookup",args=params)["check"]!=0
    assert h.call("lookup",args=dict(query="绿"*128))["check"]==0
    report(dict(stage="documents",probes=details,isolated_headers=4,negative=7,invalid_queries=len(bad_arguments),
                paged_path_only=pages[0],split_terms_hits=0))
    quote_check(h,rid)
    negatives=[
        h.project(reinclude=reference(rid,(1,))),
        h.project(reinclude=reference(rid,(2,)*33)),
        h.project(reinclude=dict(record=rid,digests=[f'4:{digest("unknown")}'])),
        h.project("sibling",reinclude=reference(rid)),
        h.project(retainTurns=0),h.project(retainTurns=9),h.project(retainRatio=.16,retainTokens=1),
        h.call("project",settings=POLICY,cancel=True),
        h.call("project",settings=dict(POLICY,reinclude=reference(rid)),cancel=True)]
    for item in negatives:
        rejected(item)
    assert all("取消" in result["error"] for result in negatives[-2:])
    assert len(h.project()["messages"])==3 and h.records()==[record]
    report(dict(stage="rejections",reasons=[item["error"] for item in negatives]))
    turns=h.project(retainTurns=2)
    activate(turns)
    assert turns["messages"][2:-1]==pair(LATEST)
    assert h.records()[0]["sourceCount"]==23
    assert max(row["seq"] for row in h.sources(h.records()[0]["id"]))==21
    # 在同一个 SDK 上核对基于 token 的选择范围。原样保留最后一次完整提案和回执。
    basic=h.project(retainRatio=.16,headroomTokens=65536)
    activate(basic)
    proposal,receipt,reply,last,answer=basic["messages"][2:-1]
    loaded=json.loads(receipt["content"])
    assert proposal["tool_calls"][0]["id"]==receipt["tool_call_id"]=="read-7"
    assert receipt["role"]=="tool" and loaded["offset"]==8192
    assert SECOND in loaded["text"] and OUTSIDE not in loaded["text"]
    assert reply==message("assistant","已记录。") and [last,answer]==pair(LATEST)
    assert h.records()[0]["sourceCount"]==20
    none=h.project(retainTokens=0,headroomTokens=65536)
    activate(none)
    assert none["messages"]==res["messages"] and h.records()[0]["sourceCount"]==25
    assert len(h.records())==4
    report(dict(stage="policies",totals=[v["after"]+v["schema"] for v in (res,turns,basic,none)],
                retained_pair=receipt["tool_call_id"],retained_hash=digest(receipt["content"]),records=h.records()))


def edit(root):
    for name,old,new in [(PATH,DEEP,NEXT),(MODULE,API,"recent_new")]:
        file=root/"docs"/name
        previous=file.stat()
        original=file.read_bytes()
        assert original.count(old.encode())==1
        changed=original.replace(old.encode(),new.encode())
        file.write_bytes(changed)
        os.utime(file,ns=(previous.st_atime_ns,previous.st_mtime_ns))
        current=file.stat()
        assert previous.st_ino==current.st_ino and previous.st_size==current.st_size
        assert previous.st_mtime_ns==current.st_mtime_ns and digest(original)!=digest(changed)
        report(dict(stage="fixture_edit",path=name,inode=current.st_ino,mtime_ns=current.st_mtime_ns,
                    bytes=current.st_size,before=digest(original),after=digest(changed)))


def changed(h):
    old=h.lookup(DEEP)
    assert [r["path"] for r in old]==FILES[:0:-1]
    for term in (NEXT,API,"recent_new",PATH,MODULE):
        assert not h.lookup(term),term
    report(dict(stage="stale_excluded",other_paths=[m["path"] for m in old]))
    entries=pair("按变更后的本地内容再次核对。")
    replies=h.insert("refresh",entries[:1]+[read(8,PATH),read(9,MODULE),read(10,PAGED)]+entries[1:]+pair(EXTRA))
    assert not any(row["truncated"] for row in replies)
    assert all((h.work/r["path"]).stat().st_size==r["nextOffset"]==r["totalBytes"] for r in replies)
    assert not h.lookup(NEXT) and not h.lookup("recent_new") and not h.lookup(SECOND)
    view=h.project()
    activate(view)
    assert len(h.records())==5 and h.records()[0]["sourceCount"]==35
    report(dict(stage="reread",receipts=replies,records=h.records()[:1],events=view["events"],
                history_tokens=[view["input"],view["after"]],schema_tokens=view["schema"]))
    refreshed(h)


def refreshed(h):
    for query,path,seq in [(NEXT,PATH,26),("recent_new",MODULE,28),(SECOND,PAGED,30),(OUTSIDE,PAGED,30)]:
        hit,=h.lookup(query)
        assert (hit["path"],hit["seq"])==(path,seq),hit
        assert hit["sha256"]==digest((h.work/path).read_bytes()) and query in hit["excerpt"]
        report(dict(stage="fresh_hit",term=query,path=path,seq=seq,sha256=hit["sha256"]))
    assert not h.lookup(API) and [r["path"] for r in h.lookup(DEEP)]==FILES[:0:-1]
    assert all(h.lookup(word) for word in (GOAL,RULE,TODO,EXTRA))
    assert not h.lookup("843529") and not h.lookup(SYNTH)


def branch(h):
    refreshed(h)
    rid=h.records()[-1]["id"]
    quote_check(h,rid)
    count=len(h.records())
    fork_info=[]
    for chat,pos in [("branch",5),("whole",-2)]:
        fork=h.call("fork",child=chat,through=pos)
        assert fork["ok"] and fork["data"]["parentId"]=="owned" and fork["data"]["id"]==chat
        assert fork["data"]["through"]==(5 if chat=="branch" else 33)
        assert not h.records(chat) and not h.sources(rid,chat)
        scope(h,chat)
        rejected(h.project(chat,reinclude=reference(rid)))
        fork_info.append(fork["data"])
    full_view=h.project("whole")
    activate(full_view)
    assert h.lookup(GOAL,"whole") and h.lookup(EXTRA,"whole")
    assert not h.lookup("recent_new","whole") and not h.lookup(NEXT,"whole")
    assert not h.lookup(SECOND,"whole")
    h.insert("branch",pair(CHILD)+pair("本文供清点资料。\n"*1350),"branch")
    view=h.project("branch")
    activate(view)
    assert h.lookup(GOAL,"branch") and h.lookup(CHILD,"branch") and h.lookup(DUP,"branch")
    for query in (EXTRA,NEXT,DEEP,"recent_new",SECOND,LATEST):
        assert not h.lookup(query,"branch")
    assert not h.lookup(CHILD) and not h.lookup(CHILD,"whole")
    assert not h.sources(h.records("branch")[0]["id"],"owned")
    assert not h.sources(h.records("whole")[0]["id"],"owned")
    assert len(h.records())==count
    scope(h,"sibling")
    report(dict(stage="forked",forks=fork_info,branch=h.records("branch"),whole=h.records("whole")))


def remove_parent(h):
    assert h.lookup(CHILD,"branch") and h.lookup(EXTRA,"whole")
    refreshed(h)
    rid=h.records()[-1]["id"]
    h.delete("owned")
    assert h.lookup(CHILD,"branch") and h.lookup(EXTRA,"whole")
    assert h.lookup(GOAL,"branch") and h.lookup(GOAL,"whole")
    assert not h.lookup("recent_new","whole") and not h.lookup(NEXT,"whole")
    h.add("owned")
    assert not h.records() and not h.sources(rid)
    rejected(h.project(reinclude=reference(rid)))
    scope(h,"owned")
    report(dict(stage="deleted_parent_and_reused_name",old_record=rid))


def remove_all(h):
    scope(h,"owned")
    scope(h,"sibling")
    assert h.lookup(CHILD,"branch") and h.lookup(EXTRA,"whole")
    for chat in ["branch","whole","sibling","owned"]:
        h.delete(chat)
    report(dict(stage="removed_all"))


def inspect(root,stage):
    with closing(sqlite3.connect((root/"state"/"conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
        assert db.execute("PRAGMA integrity_check").fetchall()==[("ok",)]
        tables=("chats","compact_memory","compact_sources","compaction_records","compact_memory_scope",
                "manual_compactions","run_records","tool_records","tool_execution_facts")
        counts={table: db.execute("SELECT count(*) FROM "+table).fetchone()[0] for table in tables}
        assert not counts["manual_compactions"]
        derived=db.execute("SELECT chat,seq,role,digest,excerpt,read_record FROM compact_memory ORDER BY chat,seq").fetchall()
        summaries=db.execute("SELECT summary FROM compaction_records").fetchall()
        for marker in (CODE,DEEP,NEXT,SECOND,OUTSIDE,SYNTH,"843529","772315","SYNTH_PRIVATE_PRIVATE"):
            assert marker not in str(derived) and marker not in str(summaries),marker
        assert all("recent-verbatim" in val[0] for val in summaries)
        history={chat:json.loads(raw)["messages"] for chat,raw in db.execute("SELECT id,state FROM chats WHERE state IS NOT NULL")}
        actual=db.execute("""
            SELECT t.id,t.chat,t.result_sequence,t.proposal,t.call_id,t.name,t.arguments,t.result,
                   t.stage,t.outcome,f.status,f.post_status,f.output,f.bytes,f.omitted
            FROM tool_records t JOIN tool_execution_facts f ON t.id=f.record WHERE t.historical=0 ORDER BY t.id
        """).fetchall()
        assert len(actual)==(7 if stage in ("seed","resume") else 10 if stage in ("changed","branch") else 0)
        for ident,chat,seq,prop,call_id,name,argv,output,step,status,executed,post,raw,n,omitted in actual:
            assert chat=="owned" and name=="read_file" and step=="committed"
            assert status==executed==post=="completed" and not omitted
            assert output==raw and n==len(raw.encode()) and prop+1==seq
            proposal=history[chat][prop]["tool_calls"][0]
            result=history[chat][seq]
            assert call_id==proposal["id"]==result["tool_call_id"] and result["content"]==raw
            assert json.loads(proposal["function"]["arguments"])==json.loads(argv)
            page=json.loads(raw)
            expected={f:doc(i) for i,f in enumerate(FILES)}
            expected.update({MODULE:CODE,PAGED:(root/"docs"/PAGED).read_text()})
            if seq>23:
                expected[PATH]=doc(0).replace(DEEP,NEXT)
                expected[MODULE]=CODE.replace(API,"recent_new")
            full=expected[page["path"]].encode()
            assert digest(full)==page["sha256"] and page["text"].encode()==full[page["offset"]:page["nextOffset"]]
            if seq==20:
                assert SECOND in page["text"] and OUTSIDE not in page["text"]
        for chat,seq,role,sha,excerpt,ident in derived:
            assert len(excerpt.encode())<=4095
            row=history[chat][seq]
            assert sha==digest(row["content"]) and row["role"]==role
            if role=="tool":
                assert any(k==ident and cid==chat and num==seq for k,cid,num,*_ in actual)
                assert chat=="owned"
            else:
                assert not ident
        if stage in ("seed","resume","changed","branch"):
            assert counts["tool_execution_facts"]==len(actual)
            assert sum(1 for cid,*_ in derived if cid=="owned")== (17 if stage in ("seed","resume") else 24)
            assert any("843529" in m[7] for m in actual) and any(SYNTH in m[7] for m in actual)
        if stage=="remove_parent":
            for table in ("compact_memory","compact_sources","compaction_records","tool_records","run_records"):
                assert not db.execute("SELECT count(*) FROM "+table+" WHERE chat='owned'").fetchone()[0],table
        if stage=="remove_all":
            assert not any(counts.values()),counts
        report(dict(stage="sqlite_"+stage,tables=counts,actual_reads=len(actual),
                    max_excerpt_bytes=max([len(k[4].encode()) for k in derived] or [0]),body_markers=[]))


STAGES=[seed,resume,changed,branch,remove_parent,remove_all]


def prepare(root):
    root.mkdir(mode=0o700)
    (root/"state").mkdir(mode=0o700)
    work=root/"docs";work.mkdir(mode=0o700)
    for i,name in enumerate(FILES):
        (work/name).write_text(doc(i))
    (work/MODULE).write_text(CODE)
    (work/PAGED).write_text(("ordinary text.\n"*600)+SECOND+"\n"+"broadly safe words.\n"*550+OUTSIDE+"\n")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    parser.add_argument("--stage")
    args=parser.parse_args()
    assert __debug__ and sys.platform=="darwin" and re.fullmatch(r"[a-zA-Z0-9_-]+",args.label)
    assert digest(SDK.read_bytes())==PIN
    root=BASE/args.label
    if args.stage:
        report(dict(stage=args.stage,pid=os.getpid()))
        host=Host(root)
        try:
            {fn.__name__: fn for fn in STAGES}[args.stage](host)
        finally:
            host.close()
        return
    prepare(root)
    for fn in STAGES:
        stage=fn.__name__
        if fn==changed:
            edit(root)
        subprocess.run([sys.executable,"-Bu",str(Path(__file__).resolve()),args.label,"--stage",stage],check=True)
        inspect(root,stage)
    report(dict(result="pass",sdk=PIN))


if __name__ == "__main__":
    main()
