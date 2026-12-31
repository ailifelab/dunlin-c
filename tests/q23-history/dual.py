"""在同一私有数据域交替驱动原包 CLI 与原包 Swift 模块。禁止访问测试目录以外的数据。"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / ".tmp/q23-history"
if os.environ.get("Q23_PACKAGE") in ("mac2","mac3"):
    WORK = WORK/os.environ["Q23_PACKAGE"]
assert __debug__ and sys.platform == "darwin" and Path(os.environ["TMPDIR"]) == WORK/"tmp"
assert Path(sys.argv[1]) == Path(os.environ["APP"])/"Contents/MacOS/dunlin"
HOST = Path(sys.argv[3])
assert HOST.resolve() == HOST and HOST.parent.parent == WORK
sys.path.insert(0, str(ROOT/"tests"))
sys.path.insert(0, str(ROOT/"tests/q22-recovery"))
import cli_desktop_history as h
import details

def summary(tag, **values):
    print(tag, json.dumps(values, sort_keys=True, ensure_ascii=False), flush=True)

class Fixture(h.Fixture):
    def call(self, *args, **options):
        result = super().call(*args, **options)
        summary("CLI", args=args, identity=options.get("identity", "local"), exit=options.get("code", 0),
                stdin_sha256=hashlib.sha256(options.get("body",b"")).hexdigest() if "--stdin" in args else None,
                keys=sorted(result), rows=len(result.get("items", [])))
        return result
    def terminal(self, *args, **options):
        result = super().terminal(*args, **options)
        summary("PTY", args=args, exit=options.get("code", 0), keys=sorted(result))
        return result

@contextlib.contextmanager
def fixture():
    with tempfile.TemporaryDirectory(prefix="history-",dir=WORK/"tmp") as path:
        yield Fixture(Path(path))

@contextlib.contextmanager
def gui(f, chat="c"):
    boot = f.base/"boot"
    boot.mkdir(exist_ok=True)
    (boot/"guest.locked").touch()
    command = [str(HOST),"--data-dir",str(boot),str(f.root),chat]
    summary("HOST", command=command, offscreen=True)
    with subprocess.Popen(command, cwd=f.base, env=f.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
        def receive():
            while True:
                assert select.select([p.stdout], [], [], 25)[0], ("timeout",p.poll())
                raw = p.stdout.readline()
                assert raw, ("process exited", p.wait(timeout=5))
                if raw.startswith(b"Q23 "):
                    result = json.loads(raw[4:])
                    assert "fatal" not in result, result
                    return result
        def ask(op, **fields):
            p.stdin.write(h.enc(dict(op=op,**fields))+b"\n")
            p.stdin.flush()
            result = receive()
            summary("SWIFT", op=op, params=sorted(fields), ok=result.get("ok"), error=result.get("error"),
                    page=result if op=="window" else None)
            if op=="window":
                assert result["visible"] is False and result["width"]>0 and result["height"]>0
            return result
        try:
            assert receive() == {"ready":chat,"identity":"local"}
            yield ask
        finally:
            if p.poll() is None:
                p.stdin.close()
                try:
                    p.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
            if sys.exc_info()[0] is None:
                assert p.returncode == 0, p.returncode

def G01():
    chat = details.CHAT
    first = details.BASE
    with fixture() as f:
        with f.writer():
            f.chat(chat,"other")
            details.seed(f)
            with f.sql() as db:
                raw = h.enc(dict(text="different",path="denied.txt")).decode()
                db.execute("UPDATE tool_records SET arguments=? WHERE id=?", (raw,first+1))
                db.execute("UPDATE tool_records SET diagnostic=? WHERE id=?",
                           (json.dumps(dict(cause="timeout",budgetMs=10,waitMs=12)),first))
                calls = [dict(id="private-call"+str(i),type="function",function=dict(name="write_file",arguments=arg))
                         for i,arg in enumerate([db.execute("SELECT arguments FROM tool_records WHERE id=?",(first,)).fetchone()[0],raw])]
                messages = [dict(role="user",content="private-message")]
                for call in calls:
                    messages.extend([dict(role="assistant",content=None,tool_calls=[call]),
                                     dict(role="tool",tool_call_id=call["id"],content="private-response")])
                db.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(dict(active=False,messages=messages)),chat))
                initial = db.execute("SELECT * FROM tool_records ORDER BY id").fetchall()
        with gui(f,chat) as sw:
            tools = f.call("history-tools",chat)["items"]
            entries = sw("tools.list",chat=chat,query="",stage="",before=0)["data"]["items"]
            actions = f.call("actions",chat)["actions"]
            assert len(actions) == len(entries) == len(tools) == 6
            assert [r["id"] for r in entries] == [r["id"] for r in tools] == [r["id"] for r in actions]
            for i in (0,1,2):
                row = sw("tools.detail",chat=chat,id=first+i)
                detail = row["data"]
                cli = f.call("history-tool",chat,first+i)
                assert detail["id"]==first+i and detail["run"]==cli["run"]=="b"*64
                assert detail["stage"]==cli["stage"] and detail["unknownEffect"]==cli["unknownEffect"]==(i==2)
                assert "arguments" not in cli and "result" not in cli
                assert row["status"]==["已完成","授权已拒绝","效果未知"][i]
                if i<2:
                    assert row["approval"]==["单次授权","已拒绝"][i]
                    assert json.loads(detail["arguments"])["path"]==["owned.txt","denied.txt"][i]
                    assert json.loads(detail["approvedArguments"])["text"]=="private-approved"
                    assert "private-response" in detail["result"]
                    assert cli["argumentBytes"]==len(detail["arguments"].encode())
                    assert cli["resultBytes"]==len(detail["result"].encode())
                if not i:
                    assert row["diagnostic"] == cli["diagnostic"]["cause"] == "timeout"
                    assert detail["diagnostic"]["waitMs"]==cli["diagnostic"]["waitMs"]==12
                display, result = details.foreground(f,"history-tool",chat,first+i,"review")
                assert result["id"]==first+i and (b"private-approved" in display)==(i<2)
                summary("TOOL", id=first+i, stage=detail["stage"],status=row["status"], unknown=detail["unknownEffect"],
                        approval=row["approval"], diagnostic=row["diagnostic"],review_tty=True, raw_in_stdout=False)
            for seq in (1,2,3,4):
                found, = sw("tools.locate",chat=chat,sequence=seq)["data"]["items"]
                other, = f.call("history-locate",chat,seq)["items"]
                assert found["id"]==other["id"]==first+(seq-1)//2
            filtered = sw("tools.list",chat=chat,query="write",stage="denied",before=0)["data"]["items"]
            denied, = f.call("--stdin","history-tools",chat,"stage","denied","run","b"*64,body=b"write")["items"]
            assert len(filtered)==1 and filtered[0]["id"]==denied["id"]==first+1
            assert not sw("tools.detail",chat="other",id=first)["ok"]
            f.call("history-tool","other",first,code=1)
            f.call("history-tool",chat,first,"review",code=64,body=b"show\n")
            jump=sw("inspect",sequence=4)
            summary("JUMP", **jump)
            assert jump["page"]=="tools" and jump["target"]==jump["focus"]==4 and 4 in jump["sequences"]
            assert jump["return"]=="chat"
            sw("window",page="tools")
        with f.sql() as db:
            assert db.execute("SELECT * FROM tool_records ORDER BY id").fetchall()==initial
            assert db.execute("SELECT count(*) FROM file_operations").fetchone()==(0,)
        assert not list(f.work.iterdir())
        print("PASS G01 same tool, distinct paths, 64-bit paired sequences, DTO, diagnostics, foreground, actual jump, no action")

def A05():
    import ctypes as C
    h.sdk.dc_transcript_restore.argtypes=[h.P,h.S,h.S,h.S]
    h.sdk.dc_transcript_restore.restype=h.I
    h.sdk.dc_index_pending.argtypes=[h.P,C.c_uint]
    h.sdk.dc_index_pending.restype=h.I
    text="记录 snowfalcon"
    follow="第一次答复"
    with fixture() as f:
        sentinel=f.work/"keep.txt"
        sentinel.write_text("留在项目\n")
        with f.writer():
            f.request("projects.create",id="proj",name="隔离项目",path=str(f.work),model="",policy="readOnly",
                      instructions="",bookmark="",context=[])
            for chat in ("origin","other"):
                body=dict(title="记录"+chat,messages=[dict(role="user",content=text),
                    dict(role="assistant",content=follow),dict(role="user",content="最后一问\n草稿🍃\n"),
                    dict(role="assistant",content="不能重放")])
                assert h.sdk.dc_transcript_restore(f.db,chat.encode(),b"local",h.enc(body))
            f.request("chats.update",id="origin",field="project",value="proj")
            f.request("chats.update",id="origin",field="draft",value="原稿")
            assert h.sdk.dc_index_pending(f.db,100)==0
            # 只修改已索引的第二个聊天，在两端都看得到同文命中之后再加引用。
            first=f.call("session-search","snowfalcon","in","messages")["hits"]
            assert sorted(r["id"] for r in first)==["origin","other"]
            with f.sql() as db:
                state=json.loads(db.execute("SELECT state FROM chats WHERE id='other'").fetchone()[0])
                state["messages"][0]["_dunlin_reference"]=dict(source="synthetic23")
                assert db.execute("UPDATE chats SET state=? WHERE id='other'",(json.dumps(state),)).rowcount==1
                states=db.execute("SELECT id,state FROM chats ORDER BY id").fetchall()
        for phase in ("cached","rebuilt"):
            if phase=="rebuilt":
                f.terminal("history-index","rebuild",reply=b"rebuild\n")
                assert not f.call("history-index","batch",50)["pending"]
            with gui(f,"origin") as sw:
                cli=f.call("session-search","snowfalcon","in","messages")["hits"]
                raw=f.call("--stdin","history-retrieve",body=b"snowfalcon")["items"]
                result=sw("find",query="snowfalcon")
                assert not result["error"]
                def projected(rows,key):
                    return [(r[key],r["sequence"],r["role"]) for r in rows]
                expected=[("origin",0,"user")]
                assert projected(cli,"id")==projected(raw,"chat")==projected(result["hits"],"chat")==expected
                assert raw[0]["digest"]==h.sha(text) and result["hits"][0]["text"]==text
                assert "snowfalcon" not in json.dumps([cli,raw])
                assert sw("index.source",chat="origin",sequence=0,role="user",text=text)["ok"]
                denied=sw("index.source",chat="other",sequence=0,role="user",text=text)
                assert not denied["ok"] and denied["error"]=="source_changed" and not denied["data"]
                f.call("history-source","other",0,h.sha(text),"text",code=1)
                nearby=sw("index.source",chat="other",sequence=1,role="assistant",text=follow)["data"]
                visible=f.call("history-source","other",1,h.sha(follow),"text",private=True)["items"]
                assert [v["sequence"] for v in nearby]==[v["sequence"] for v in visible]==[1,2,3]
                assert "snowfalcon" not in json.dumps([nearby,visible])
                opened=[sw("openRoles",chat=key) for key in ("other","origin")]
                assert [x["roles"][0] for x in opened]==["reference","user"]
                assert all(x["sequences"]==[0,1,2,3] for x in opened)
                summary("REFERENCE",phase=phase,initial=len(first),cli=projected(cli,"id"),
                        history=projected(raw,"chat"),swift=projected(result["hits"],"chat"),
                        opened=opened,denied=denied["error"],nearby=[v["sequence"] for v in nearby])
            with f.writer(),f.sql() as db:
                assert db.execute("SELECT id,state FROM chats ORDER BY id").fetchall()==states
                assert not db.execute("SELECT chat FROM run_records").fetchall()
            assert list(f.work.iterdir())==[sentinel] and sentinel.read_text()=="留在项目\n"
        print("PASS A05 cached and rebuilt, current roles, direct and adjacent excerpts, unchanged chats and project, zero runs")

def G04hidden():
    with fixture() as f:
        text = "visibleanchor 记录"
        rows = [dict(role="user", content="onlyhidden", _dunlin_reference=dict(kind="reference")),
                dict(role="assistant", content=text, _dunlin_time=2000),
                dict(role="user", content="maskedtext", _dunlin_display="visible label", _dunlin_time=2001)]
        with f.writer():
            f.chat("c")
            with f.sql() as db:
                db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(dict(active=False,messages=rows)),))
        f.terminal("history-index","rebuild",reply=b"rebuild\n")
        f.call("history-index","batch",10)
        with gui(f) as sw:
            hit, = f.call("--stdin","history-retrieve",body=b"visibleanchor")["items"]
            cli = f.call("history-source","c",hit["sequence"],hit["digest"],"text",private=True)["items"]
            assert not f.call("--stdin","history-retrieve",body=b"onlyhidden")["items"]
            hidden = sw("find",query="onlyhidden")
            gui_hit, = sw("find",query="visibleanchor")["hits"]
            excerpt = sw("index.source",**{k:gui_hit[k] for k in ("chat","sequence","role","text","time")})
            assert excerpt["ok"]
            visible = excerpt["data"]
            summary("PROBE", cli=[r["sequence"] for r in cli],swift=[r["sequence"] for r in visible],
                    swift_hidden_hits=len(hidden["hits"]), swift_reference_in_excerpt=any(r["text"]=="onlyhidden" for r in visible),
                    swift_masked_in_excerpt=any(r["text"]=="maskedtext" for r in visible))
            assert [r["text"] for r in cli]==[text,"visible label"]
            assert [r["text"] for r in visible]==[text,"visible label"] and not hidden["hits"]
            assert not sw("find",query="maskedtext")["hits"]
            assert not f.call("--stdin","history-retrieve",body=b"maskedtext")["items"]
            label,=sw("find",query="label")["hits"]
            item,=f.call("--stdin","history-retrieve",body=b"label")["items"]
            assert label["sequence"]==item["sequence"]==2 and label["text"]=="visible label"
            assert sw("index.source",chat="c",sequence=2,text=label["text"],role="user")["ok"]
            for index,body in ((0,"onlyhidden"),(2,"maskedtext")):
                blocked=sw("index.source",chat="c",sequence=index,text=body,role="user")
                assert not blocked["ok"] and blocked["error"]=="source_changed" and not blocked["data"]
            f.call("history-source","c",0,h.sha("onlyhidden"),"text",code=1)
            preview=f.call("history-source","c",2,item["digest"],"text",private=True)["items"]
            assert [r["text"] for r in preview]==[text,"visible label"]
            print("PASS G04 adjacent reference hidden on both surfaces")


def G04pages():
    with fixture() as f:
        needle="deepmarker"
        # 两端各放超过一页的命中，避免依赖缓存的排序方向。
        rows=[dict(role="assistant",content="before")]
        rows.extend(dict(role="user",content=needle+" "+str(n)) for n in range(66))
        rows.append(dict(role="user",content="internalbody",_dunlin_display=needle+" visible"))
        rows.extend(dict(role="assistant",content=needle+" "+str(n)) for n in range(66,132))
        rows.extend([dict(role="assistant",content="after"),dict(role="user",content="last")])
        def put(db):
            assert db.execute("UPDATE chats SET state=? WHERE id='origin'",
                              (json.dumps(dict(active=False,messages=rows)),)).rowcount==1
        with f.writer():
            f.chat("origin")
            with f.sql() as db:put(db)
        f.terminal("history-index","rebuild",reply=b"rebuild\n")
        for _ in range(15):
            if not f.call("history-index","batch",50)["moreWork"]:break
        with gui(f,"origin") as sw:
            old=f.call("--stdin","history-retrieve",body=needle.encode())
            early=sw("find",query=needle)["hits"]
            assert old["atLimit"] and len(old["items"])==len(early)==50
        with f.writer(),f.sql() as db:
            for i,r in enumerate(rows):
                if i!=67 and r["content"].startswith(needle):
                    r["_dunlin_reference"]=dict(source="hidden")
            put(db)
        with gui(f,"origin") as sw:
            current=f.call("--stdin","history-retrieve",body=needle.encode())
            projected,=current["items"]
            visible,=sw("find",query=needle)["hits"]
            assert not current["atLimit"] and visible["sequence"]==projected["sequence"]==67
            assert visible["text"]==needle+" visible" and "text" not in projected
            assert not sw("find",query="internalbody")["hits"]
            result=sw("index.source",chat="origin",sequence=67,role="user",text=visible["text"])["data"]
            cli=f.call("history-source","origin",67,projected["digest"],"text",private=True)["items"]
            assert [r["sequence"] for r in cli]==[r["sequence"] for r in result]==[0,67,134,135]
            assert [r["text"] for r in cli]==[r["text"] for r in result]==["before",needle+" visible","after","last"]
            for seq in (1,66,68,133):
                denied=sw("index.source",chat="origin",sequence=seq,role=rows[seq]["role"],text=rows[seq]["content"])
                assert not denied["ok"] and denied["error"]=="source_changed" and not denied["data"]
                f.call("history-source","origin",seq,h.sha(rows[seq]["content"]),"text",code=1)
            summary("PAGES",initial=len(early),hidden=132,visible=[visible["sequence"]],
                    excerpt=[r["sequence"] for r in cli],at_limit=current["atLimit"])
        # 只挪动此例的临时索引。索引不可打开必须报告失败，不能伪装成空结果。
        path=f.root/"history.sqlite"
        assert path.is_file() and not path.is_symlink()
        path.rename(f.base/"fixture-index.sqlite")
        path.mkdir(mode=0o700)
        f.call("--stdin","history-retrieve",body=needle.encode(),code=1)
        with gui(f,"origin") as sw:
            failed=sw("find",query=needle)
            assert not failed["hits"] and failed["error"]
            opened=sw("openRoles",chat="origin")
            assert opened["roles"].count("reference")==132 and opened["roles"][67]=="user"
            assert sw("index.source",chat="origin",sequence=67,role="user",text=visible["text"])["data"]==result
            assert f.call("history-source","origin",67,projected["digest"],"text",private=True)["items"]==cli
        assert path.is_dir()
        with f.sql() as db:
            assert json.loads(db.execute("SELECT state FROM chats WHERE id='origin'").fetchone()[0])["messages"]==rows
            assert not db.execute("SELECT 1 FROM run_records LIMIT 1").fetchone()
        print("PASS G04 page through 132 late references, exact context, unavailable cache distinguished from no hits, intact source")

def outcome(sw,f,chat):
    gui_result = sw("outcomes")
    assert gui_result["error"] == ""
    cmd = f.call("history-outcomes",chat)["items"]
    assert len(gui_result["rows"])==len(cmd)
    for item,card in zip(cmd,gui_result["rows"]):
        for key in ("message","through","status","canContinue","retryRun","resumeRun","requiresRecovery","retryBlocked"):
            assert item.get(key)==card.get(key), key
        assert not {"detail","text"} & item.keys()
        assert card["text"] and "private-message" not in card["text"]
    summary("OUTCOMES",chat=chat, kinds=[r["outcome"] for r in cmd],
            offers=[sorted(k for k in ("resumeRun","retryRun") if k in r) for r in cmd],
            review=gui_result["review"], through=[r["through"] for r in cmd])
    return cmd

def G02():
    with fixture() as f:
        with f.writer():
            messages = h.context_rows(f)
            todos = [dict(status=s,content="private-todo "+str(n))
                     for n,s in enumerate(["completed","in_progress","pending"])]
            call=dict(id="todos",type="function",function=dict(name="todo_write",arguments=json.dumps(dict(todos=todos))))
            messages.extend([dict(role="assistant",content=None,tool_calls=[call]),
                             dict(role="tool",tool_call_id=call["id"],content=json.dumps(dict(todos=todos,
                                    counts=dict(pending=1,inProgress=1,completed=1)))),
                             dict(role="assistant",content="reply")])
            with f.sql() as db:
                db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(dict(active=False,messages=messages)),))
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES(?,'c','fixture','{}','completed')",
                           ("1"*64,))
        with gui(f) as sw:
            progress=f.call("progress","c",private=True)["progress"]
            ui=sw("progress")
            summary("PROGRESS",counts=progress["counts"], completed_reply=progress["runStatus"],
                    unfinished=ui["unfinished"],source=progress["sourceSequence"])
            assert progress==ui["snapshot"] and progress["todos"]==todos and ui["unfinished"]==2
            assert ui["snapshot"]["sourceSequence"]==len(messages)-2
            assert sw("progress",through=3)["snapshot"]["sourceSequence"]==3
            seq=[]
            before=None
            while True:
                kwargs=dict(before=before) if before else {}
                remote=sw("chat.progress.history",chat="c",**kwargs)
                page=remote["data"]
                arg=["history-progress","c"]+(["before",before] if before else [])
                public=f.call(*arg)
                full=f.call(*arg,"text",private=True)
                assert len(public["items"])==len(page["items"])==len(full["items"])
                assert public.get("next_before")==page["nextBefore"]
                for safe,item,rich in zip(public["items"],page["items"],full["items"]):
                    seq.append(item["sourceSequence"])
                    assert "todos" not in safe and rich["todos"]==item["snapshot"]["todos"]
                    for key in ("kind","sourceSequence","proposalSequence","changed"):
                        assert item.get(key)==rich.get(key)==safe.get(key)
                before=page["nextBefore"]
                if not before:break
            summary("HISTORY",sequences=seq)
            assert seq==[len(messages)-2,19,18,16,15,13,12,10,9,7,6,4,3]
            f.call("history-progress","c","before",0,code=64)
            assert not sw("chat.progress.history",chat="c",before=0)["ok"]
            sw("window",page="progress")
        print("PASS G02 current pending/in-progress/completed, unfinished after reply, two pages, clipped cursor, rejected zero")

def G03():
    with fixture() as f:
        first="private-message\n" + "🌊中文片段"*6500
        second="private-message 第二段"
        messages=[dict(role="user",content=first),dict(role="assistant",content=second)]
        original=json.dumps(dict(active=False,messages=messages), ensure_ascii=False)
        with f.writer():
            f.chat("c","empty")
            with f.sql() as db:
                db.execute("UPDATE chats SET state=? WHERE id='c'",(original,))
                db.executemany("INSERT INTO compaction_records(id,chat,source_hash,profile_hash,strategy,source_count,"
                    "summary,before_bytes,after_bytes,status,error) VALUES(?,'c',?,'profile','semantic',2,?,200000,30,'committed','')",
                    [(n,"s"+str(n),"private-summary 中文🌊" if n==102 else "") for n in range(1,103)])
                db.executemany("INSERT INTO compact_sources VALUES('c','s102',?,?)",[(i,h.sha(r["content"])) for i,r in enumerate(messages)])
        with gui(f) as sw:
            assert sw("context.records",chat="empty")["data"]==f.call("history-context","empty")["items"]==[]
            records=sw("context.records",chat="c")["data"]
            safe=f.call("history-context","c")["items"]
            assert [r["id"] for r in records]==[r["id"] for r in safe]==list(range(102,2,-1))
            assert all("summary" not in item and "error" not in item for item in safe)
            for n in (102,101,1):
                raw=sw("context.record",chat="c",id=n)["data"]
                assert f.call("history-summary","c",n,"text",private=True)["summary"]==raw==("private-summary 中文🌊" if n==102 else "")
            assert not sw("context.record",chat="empty",id=102)["ok"]
            f.call("history-summary","empty",102,"text",code=1)
            f.call("history-summary","c",102,code=64)
            for _ in range(2):
                source=sw("context.sources",chat="c",id=102)["data"]
                private=f.call("history-sources","c",102,"text",private=True)["items"]
                safe=f.call("history-sources","c",102)["items"]
                assert len(source)==len(safe)==len(private)==2
                for i,text in enumerate((first,second)):
                    assert source[i]==dict(seq=i,text=text,digest=h.sha(text))
                    assert safe[i]==dict(seq=i,digest=h.sha(text),bytes=len(text.encode()))
                    assert private[i]==dict(safe[i],text=text)
            summary("CONTEXT",available=102,window=len(records),record=102,verified=safe)
            sw("window",page="context")
        with f.writer(),f.sql() as db:
            assert db.execute("SELECT state FROM chats WHERE id='c'").fetchone()==(original,)
            messages[1]["content"]="changed privately"
            db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(dict(active=False,messages=messages)),))
        with gui(f) as sw:
            assert sw("context.sources",chat="c",id=102)["data"]==source[:1]
            assert f.call("history-sources","c",102)["items"]==safe[:1]
        with f.writer(),f.sql() as db:
            messages[0]["content"]="q"*(4*1024*1024)
            db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(dict(active=False,messages=messages)),))
            db.execute("INSERT INTO compact_sources VALUES('c','s101',0,?)",(h.sha(messages[0]["content"]),))
        with gui(f) as sw:
            assert sw("context.sources",chat="c",id=102)["data"]==[]
            f.call("history-sources","c",102,"text",code=1)
            over=sw("context.sources",chat="c",id=101)
            assert not over["ok"] and over["error"]=="context_source_budget"
            f.call("history-sources","c",101,"text",code=1)
            assert sw("context.record",chat="c",id=102)["data"]=="private-summary 中文🌊"
        print("PASS G03 empty, newest 100 of 102, old IDs, UTF-8 paragraphs twice, stale single/all, 4 MiB bound and no partial release")

def G05():
    with fixture() as f:
        with f.writer():
            main, other, receipt, unknown = h.file_rows(f)
        def disk():
            return [h.sha(file.read_text()) if file.exists() else None for file in [main,other]]
        initial=disk()
        with gui(f) as sw:
            list1=f.call("receipt-list","c")
            list2=f.call("receipt-list","c","before",list1["next_before"])
            old=f.call("receipts","c")
            assert [i["cursor"] for i in old["receipts"]]==[i["cursor"] for i in list1["items"]]
            expected=[i["id"] for i in list1["items"]+list2["items"]]
            assert sw("receiptRows")["ids"]==expected[:50]
            assert sw("receiptRows",older=True)["ids"]==expected and len(expected)==51
            assert sw("receipts.status")["data"]["operations"]==f.call("receipt-status")["operations"]==51
            pending, = sw("receipts.pending")["data"]
            assert len(f.call("receipt-pending")["items"])==1 and pending["id"]=="d"*64
            for item in (receipt,unknown):
                row=sw("receipts.detail",chat="c",id=item)
                short=f.call("receipt-detail","c",item)
                cli=f.call("receipt-detail","c",item,"text",private=True)
                assert row["status"]==("效果未决" if item==unknown else "变更已提交")
                for field in ("path","before","after","state","canRestore","unknownAcknowledgementRequired"):
                    assert row["data"].get(field)==cli.get(field),field
                assert row["data"]["beforeHash"]==h.sha(cli["before"]) and row["data"]["afterHash"]==h.sha(cli["after"])
                assert not set(short)&{"before","after","path"}
            assert not sw("receipts.detail",chat="second",id=receipt)["ok"]
            assert sw("receipts.preview",chat="c",id=unknown,acknowledgeUnknown=False)["error"]=="file_unknown_acknowledgement_required"
            f.call("receipt-preview","c",unknown,code=1)
            assert disk()==initial
            def prepare(item=receipt,ack=False):
                res=sw("receipts.preview",chat="c",id=item,acknowledgeUnknown=ack)
                assert res["ok"] and res["data"]["planLifetimeSeconds"]==300
                return res["data"]["plan"]
            def restore(plan,yes=True):
                return sw("receipts.restore",chat="c",plan=plan,confirmed=yes)
            preview=prepare()
            assert restore(preview,False)["error"]=="file_restore_confirmation_required" and disk()==initial
            with f.sql() as db:
                assert db.execute("UPDATE file_restore_plans SET expires=0 WHERE id=?",(preview,)).rowcount==1
            assert restore(preview)["error"]=="file_restore_plan_stale"
            changed=prepare()
            main.write_text("edited after review")
            stale=restore(changed)
            assert not stale["ok"] and main.read_text()=="edited after review"
            assert f.call("receipt-detail","c",receipt)["currentState"]=="conflict"
            main.write_text("private-after")
            assert restore(changed)["error"]=="file_restore_plan_stale"
            plan=prepare()
            restored=restore(plan)
            assert restored["ok"] and main.read_text()=="private-before" and other.read_text()=="private-after"
            op=restored["data"]["operationId"]
            assert restore(plan)["error"]=="file_restore_plan_stale"
            assert f.call("receipt-detail","c",op)["parent"]==receipt
            assert not f.call("receipt-detail","c",receipt)["canRestore"]
            summary("RESTORED",original=initial,after=disk(),operation=op,source=receipt)
            assert sw("receipts.cleanup")["data"]["pendingStages"]==1
            stage = f.work / (".dunlin-"+ "a"*64)
            with f.sql() as db:
                st=f.work.stat()
                db.execute("INSERT INTO file_stage_cleanup(id,root,device,inode,path,after_hash) VALUES(?,?,?,?,?,?)",
                           ("a"*64,str(f.work),str(st.st_dev),str(st.st_ino),other.name,h.sha("private-after")))
            stage.write_text("unrelated")
            assert sw("receipts.cleanup")["data"]["cleaned"]==0 and stage.read_text()=="unrelated"
            stage.write_text("private-a")
            clean=sw("receipts.cleanup")["data"]
            assert clean["cleaned"]==1 and clean["pendingStages"]==1 and not stage.exists()
            assert len(sw("receipts.pending")["data"])==1
            summary("CLEANUP",matching_removed=not stage.exists(),unrelated_preserved=True,remaining=clean["pendingStages"])
            sw("window",page="receipt",id=op)
        def undo_cli(item):
            preview=f.call("receipt-preview","c",item)
            args=("receipt-restore","c",item,preview["review"])
            previous=disk()
            f.terminal(*args,reply=b"cancel\n",code=1)
            assert disk()==previous
            f.terminal("receipt-restore","c",item,"f"*64,reply=b"",prompt=False,code=69)
            back=f.terminal(*args,reply=b"restore\n")
            assert back["parent"]==item and back["state"]=="applied"
            # 状态不再可回退时，在比对复核摘要之前就被拒绝。仍可回退且摘要错误才返回 69。
            after = disk()
            assert not f.call("receipt-detail","c",item)["canRestore"]
            f.terminal(*args,reply=b"",prompt=False,code=1)
            assert disk()==after
            return back["id"]
        reverse=undo_cli(op)
        assert disk()==initial
        with gui(f) as sw:
            assert sw("receipts.detail",chat="c",id=reverse)["data"]["parent"]==op
            consent=sw("receipts.preview",chat="c",id=unknown,acknowledgeUnknown=True)
            assert consent["ok"] and disk()==initial
            gone=sw("receipts.restore",chat="c",plan=consent["data"]["plan"],confirmed=True)
            assert gone["ok"] and not other.exists() and main.read_text()=="private-after"
            remove=gone["data"]["operationId"]
            assert f.call("receipt-detail","c",remove)["parent"]==unknown
            assert sw("receipts.detail",chat="c",id=unknown)["status"]=="效果未决"
            sw("window",page="files")
        undo_cli(remove)
        assert f.terminal("receipt-cleanup",reply=b"cleanup\n")["pendingStages"]==1
        assert disk()==initial and f.call("receipt-status")["operations"]==55
        with f.sql() as db:
            assert db.execute("SELECT count(*) FROM grant_records").fetchone()==(0,)
        summary("FINAL",files=disk(),operations=55,grants=0)
        print("PASS G05 51 paired rows, refusal, expiry, later edit, one-use, GUI restore to CLI inverse twice, staged identity/content checks")


def G04():
    with fixture() as f:
        now=int(time.time()*1000)
        text="needleq23 表情😀"
        rows=[dict(role="user",content="earlier"),dict(role="assistant",content=text,_dunlin_time=now),
              dict(role="user",content="later")]
        original=h.enc(dict(messages=rows,active=False)).decode()
        with f.writer():
            f.chat("c","other")
            h.configuration(f,9,"c")
            f.request("projects.create",id="proj",name="隔离项目",path=str(f.work),model="m",policy="ask",
                      instructions="",context=[])
            f.request("chats.update",id="c",field="project",value="proj")
            with f.sql() as db:
                db.execute("UPDATE chats SET state=? WHERE id='c'",(original,))
        f.terminal("history-index","rebuild",reply=b"rebuild\n")
        for _ in range(6):
            state=f.call("history-index","batch",1)
            if not state["moreWork"]:break
        assert not state["pending"] and state["documents"]>=3
        assert f.terminal("history-index","pause",reply=b"pause\n")["paused"]
        f.call("history-index","batch",101,code=64)
        q=b"needleq23"
        with gui(f) as sw:
            assert sw("index.status")["data"]["paused"]
            assert not sw("index.quota",value=1048575)["ok"]
            assert sw("index.quota",value=2**20)["data"]["quota"]==f.call("history-index","status")["quota"]==2**20
            assert sw("index.pause",value=False)["data"]["paused"] is False
            f.call("history-index","batch",1,code=69)
            assert not f.call("--stdin","history-retrieve","project","other",body=q)["items"]
            assert not sw("find",query=q.decode(),project="other")["hits"]
            hit,=f.call("--stdin","history-retrieve","project","proj","since",now,body=q)["items"]
            assert not f.call("--stdin","history-retrieve","since",now+1,body=q)["items"]
            found=sw("find",query=q.decode(),project="proj",days=1)
            row,=found["hits"]
            assert not found["error"] and found["terms"][0]
            assert row["sequence"]==hit["sequence"]==1 and row["time"]==hit["time"]==now
            assert hit["digest"]==h.sha(text) and row["text"]==text and "text" not in hit
            params=dict(chat="c",role="assistant",sequence=1,time=now,text=text,project="proj")
            source=sw("index.source",**params)
            assert source["ok"] and [x["text"] for x in source["data"]]==[r["content"] for r in rows]
            lines=f.call("history-source","c",1,hit["digest"],"text",private=True)["items"]
            assert [r["text"] for r in lines]==[r["text"] for r in source["data"]]
            for field,value in (("role","user"),("time",now+1),("project","other"),("text","stale"),("sequence",2)):
                assert sw("index.source",**dict(params,**{field:value}))["error"]=="source_changed"
            f.call("history-source","c",1,"e"*64,"text",code=1)
            summary("HIT",digest=hit["digest"],ts=now,lines=[x["sequence"] for x in lines],terms=found["terms"])
        with f.writer():
            f.request("chats.update",id="c",field="project",value="")
        with gui(f) as sw:
            assert sw("index.source",**params)["error"]=="source_changed"
            assert not sw("find",query=q.decode(),project="proj")["hits"]
            assert not f.call("--stdin","history-retrieve","project","proj",body=q)["items"]
            # 精确原文没有项目参数。项目筛选失效后，仍属于同一主体的未改原文可全局访问。
            assert f.call("history-source","c",1,hit["digest"],"text",private=True)["items"]==lines
            params.pop("project")
            assert sw("index.source",**params)["ok"]
        with f.writer(), f.sql() as db:
            rows[1]["content"]="updated"
            db.execute("UPDATE chats SET state=? WHERE id='c'",(h.enc(dict(messages=rows,active=False)).decode(),))
        with gui(f) as sw:
            assert not f.call("--stdin","history-retrieve",body=q)["items"]
            assert not sw("find",query=q.decode())["hits"]
            f.call("history-source","c",1,hit["digest"],"text",code=1)
            assert sw("index.source",**params)["error"]=="source_changed"
            assert sw("index.clear")["ok"]
            cleared=f.call("history-index","status")
            assert cleared["paused"] and not cleared["documents"]
            assert sw("index.rebuild")["ok"]
            for _ in range(25):
                state=sw("index.status")["data"]
                if not state["pending"]:break
                time.sleep(0.05)
            assert state["documents"]>=3 and not state["paused"] and not state["pending"]
            assert len(sw("find",query="updated")["hits"])==1
            updated,=f.call("--stdin","history-retrieve",body=b"updated")["items"]
            assert updated["digest"]==h.sha("updated")
            sw("window",page="index")
        assert f.terminal("history-index","quota",0,reply=b"quota\n")["automaticQuota"]
        f.terminal("history-index","clear",reply=b"cancel\n",code=1)
        assert f.call("history-index","status")["documents"]>=3
        assert f.terminal("history-index","clear",reply=b"clear\n")["paused"]
        with gui(f) as sw:
            final=sw("index.status")["data"]
            assert not final["documents"] and final["paused"] and final["automaticQuota"]
        with f.sql() as db:
            assert json.loads(db.execute("SELECT state FROM chats WHERE id='c'").fetchone()[0])["messages"]==rows
        summary("INDEX",after_rebuild=state["documents"],after_clear=final["documents"],paused=final["paused"])
        print("PASS G04 project and date scoped retrieval, role/digest/age, pause, quota, batch, lease, move, stale, clear/rebuild")


def turn(sw,peer,action,**values):
    result=sw("turn",port=peer.server_port,action=action,**values)
    summary("TURN",action=action,requests=len(peer.requests),**result)
    return result

def stored(f,chat):
    with f.sql() as db:
        return json.loads(db.execute("SELECT state FROM chats WHERE id=?",(chat,)).fetchone()[0])

def verify_text(f,peer,chat):
    assert len(peer.requests)==2 and not peer.unexpected_auth
    assert [m["content"] for m in peer.requests[-1]["messages"] if m["role"]=="user"]==["private-message"]
    assert "transient" not in json.dumps(peer.requests)
    assert not f.call("recovery-inspect",chat)["active"]
    assert [r["content"] for r in f.call("messages",chat,private=True)["messages"]]==["private-message","resumed"]
    assert not f.call("history-tools",chat)["items"] and not f.call("receipt-list",chat)["items"]
    assert not list(f.work.iterdir())
    # 数据库跨进程检查在真正的写宿主仍持锁时完成，避免在冷读前回收 SQLite 共享内存。
    with f.writer(), f.sql() as db:
        assert f.request("config.list")["revision"]==1
        assert db.execute("SELECT count(*) FROM grant_records").fetchone()==(0,)
        runs=db.execute("SELECT status FROM run_records ORDER BY rowid").fetchall()
        summary("SETTLED",states=[r[0] for r in runs],messages=2,grants=0,tools=0,files=0)
        assert runs[-1]==("completed",)

def interop(mode,action,direction):
    chat="c"
    with fixture() as f,h.loopback(f,chat) as peer:
        if direction=="swift":
            run=h.failed_turn(f,peer,chat,mode,tools="ask")
        else:
            peer.mode=mode
            with gui(f) as sw:
                assert turn(sw,peer,"start")["running"]
                assert not turn(sw,peer,"finish")["running"]
                assert len(peer.requests)==1
                card,=outcome(sw,f,chat)
                run=card[action+"Run"]
        args=("--revision",1,"recovery-"+action,chat,run)
        f.terminal(*args[:-1],"f"*64,prompt=False,reply=b"",code=1)
        f.terminal("--revision",0,*args[2:],prompt=False,reply=b"",code=69)
        state=f.call("recovery-inspect",chat)
        assert state["active"]==(action=="resume")
        peer.mode="ok"
        with gui(f) as sw:
            check=sw("recovery.inspect",chat=chat)["data"]
            assert check["stateHash"]==state["stateHash"] and check["run"]==run
            card,=outcome(sw,f,chat)
            assert card[action+"Run"]==run and card["outcome"]=="failed"
            flags=turn(sw,peer,"check")
            assert flags[action]==[True] and len(peer.requests)==1
            f.terminal(*args,reply=(action+"\n").encode(),code=69)
            assert len(peer.requests)==1
            if direction=="swift":
                turn(sw,peer,action,run=run)
                assert len(peer.requests)==2
        if direction=="cli":
            assert len(peer.requests)==1
            result=f.terminal(*args,reply=(action+"\n").encode())
            assert result["status"]=="completed" and (result["run"]==run)==(action=="resume")
        f.terminal(*args,reply=b"",prompt=False,code=1)
        verify_text(f,peer,chat)
        f.terminal(*args,reply=b"",prompt=False,code=1)
        with gui(f) as sw:
            rows=outcome(sw,f,chat)
            assert not any("resumeRun" in x or "retryRun" in x for x in rows)
            assert sw("progress")["snapshot"]["runStatus"]=="completed"
        assert len(peer.requests)==2
        print("PASS G07",direction,action,"cross-host, one local continuation, no carried fragment or replay")

def G07retry(): interop("failure","retry","swift")
def G07resume(): interop("interrupt","resume","swift")
def G07cliRetry(): interop("failure","retry","cli")
def G07cliResume(): interop("interrupt","resume","cli")

class Partial(h.Wire):
    def do_POST(self):
        if self.server.mode!="pause":return super().do_POST()
        req=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert req["stream"] and not self.headers.get("Authorization")
        self.server.requests.append(req)
        frame=h.enc(dict(choices=[dict(index=0,delta=dict(content="transient"),finish_reason=None)]))
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream")
        self.end_headers()
        self.wfile.write(b"data: "+frame+b"\n\n")
        self.wfile.flush()
        self.server.sent.set()
        self.server.release.wait(12)

def G02stop():
    import threading
    with fixture() as f,h.loopback(f,"c") as peer:
        peer.RequestHandlerClass=Partial
        peer.mode="pause"
        peer.sent=threading.Event()
        peer.release=threading.Event()
        try:
            with gui(f) as sw:
                assert turn(sw,peer,"start")["running"]
                assert peer.sent.wait(4)
                assert f.call("progress","c")["progress"]["active"]
                assert sw("progress")["snapshot"]["active"]
                assert not turn(sw,peer,"stop")["running"]
                peer.release.set()
                result,=outcome(sw,f,"c")
                assert result["outcome"]=="cancelled" and result["message"]==result["through"]==0
                assert f.call("progress","c")["progress"]["runStatus"]==sw("progress")["snapshot"]["runStatus"]=="cancelled"
                assert "transient" not in json.dumps(stored(f,"c")["messages"])
                assert len(peer.requests)==1
        finally:
            peer.release.set()
        assert len(f.call("messages","c",private=True)["messages"])==1
        print("PASS G02 Swift stop after visible delta, active and cancelled matched, no transient draft in saved messages")

def G07unknown():
    with fixture() as f,h.loopback(f,"c") as peer:
        marker=f.work/"private-filename.txt"
        marker.write_text("private-before")
        modified=marker.stat().st_mtime_ns
        run="a"*64
        raw=h.enc(dict(path=marker.name,text="private-argument",expected_sha256=h.sha(marker.read_text()))).decode()
        call=dict(id="private-call",type="function",function=dict(name="write_file",arguments=raw))
        messages=[dict(role="user",content="private-message"),dict(role="assistant",content=None,tool_calls=[call])]
        state=dict(active=True,messages=messages,status=5,_dunlin_run=run,pending=call["id"],pending_arguments=raw,detail="private-reason")
        with f.writer(),f.sql() as db:
            db.execute("UPDATE chats SET state=? WHERE id='c'",(json.dumps(state),))
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES(?,'c','m','{}','unknown')",(run,))
            db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,outcome)"
                       "VALUES('c',?,1,?,'write_file',?,'unknown','unknown')",(run,call["id"],raw))
        before=f.call("recovery-inspect","c")
        key=before["stateHash"]
        assert before["pending"] and before["active"]
        f.terminal("recovery-abandon","c",key,reply=b"",prompt=False,code=1)
        f.terminal("recovery-abandon","c",key,"acknowledge-unknown",reply=b"no\n",code=1)
        with gui(f) as sw:
            current=sw("recovery.inspect",chat="c")["data"]
            earlier=before
            before=f.call("recovery-inspect","c")
            key=before["stateHash"]
            summary("INSPECT",startup_changed=key!=earlier["stateHash"],same_hash=current["stateHash"]==key,
                    same_run=current["run"]==run, pending_matches=current["pending"]=="private-call")
            if key!=earlier["stateHash"]:
                old=sw("recovery.abandon",chat="c",stateHash=earlier["stateHash"],acknowledgeUnknown=True)
                assert old["error"]=="recovery_state_changed"
            assert current["stateHash"]==key and current["run"]==run and current["pending"]=="private-call"
            assert current["arguments"]==raw and "arguments" not in before
            card,=outcome(sw,f,"c")
            assert card["outcome"]=="unknown" and card["requiresRecovery"] and not card["canContinue"]
            flags=turn(sw,peer,"blocked",run=run)
            assert flags["retry"]==flags["resume"]==[False] and not peer.requests
            sw("window",page="recovery")
            refused=sw("recovery.abandon",chat="c",stateHash=key,acknowledgeUnknown=False)
            assert refused["error"]=="unknown_acknowledgement_required"
            assert sw("recovery.abandon",chat="c",stateHash="1"*64,acknowledgeUnknown=True)["error"]=="recovery_state_changed"
            assert f.call("recovery-inspect","c")==before
            result=sw("recovery.abandon",chat="c",stateHash=key,acknowledgeUnknown=True)
            saved=result["data"]
            assert result["ok"] and not saved["active"] and saved["unknownCount"]==1
            # 已关闭且无待执行项的回合允许幂等读取，不能再生成一份放弃记录。
            duplicate=sw("recovery.abandon",chat="c",stateHash=key,acknowledgeUnknown=True)
            assert duplicate["ok"] and duplicate["data"]==saved
            assert f.call("recovery-inspect","c")["stateHash"]==saved["stateHash"]!=key
        f.terminal("recovery-abandon","c",key,"acknowledge-unknown",reply=b"",prompt=False,code=69)
        for action in ["recovery-resume","recovery-retry"]:
            f.terminal("--revision",1,action,"c",run,prompt=False,reply=b"",code=1)
        with f.writer(),f.sql() as db:
            assert db.execute("SELECT run,args_hash,state FROM abandoned_effects").fetchall()==[(run,h.sha(raw),"unknown")]
            assert db.execute("SELECT status FROM run_records").fetchall()==[("abandoned_unknown",)]
            assert db.execute("SELECT count(*) FROM grant_records").fetchone()==(0,)
            assert db.execute("SELECT count(*) FROM file_operations").fetchone()==(0,)
        assert not peer.requests and marker.read_text()=="private-before" and marker.stat().st_mtime_ns==modified
        assert stored(f,"c")["messages"][-1]["_dunlin_observation"]=="unknown"
        print("PASS G02/G07 unknown, stale checkpoint and absent acknowledgement blocked, one explicit abandon, zero HTTP/tool/file effect")

def G07paired():
    import stream
    with fixture() as f,h.loopback(f,stream.CHAT) as peer:
        peer.RequestHandlerClass=stream.Wire
        peer.mode="fixture"
        peer.clean=False
        marker=f.work/"owned.txt"
        marker.write_text(stream.READ)
        with f.writer():
            cfg=f.request("config.model",id="m",revision=1)
            cfg.update(stream=True,desktop_tools="readOnly")
            reply=h.unpack(h.sdk.dc_run_message_with_secret(f.db,stream.CHAT.encode(),h.enc(cfg),
                             b"private-message",None,b"",None,None))
            assert reply["status"]=="failed" and len(peer.requests)==2
        run=f.call("recovery-inspect",stream.CHAT)["run"]
        initial,=f.call("history-tools",stream.CHAT)["items"]
        assert initial["stage"]=="committed" and initial["run"]==run
        marker.write_text("modified later")
        peer.mode="ok"
        with gui(f,stream.CHAT) as sw:
            card,=outcome(sw,f,stream.CHAT)
            assert card["resumeRun"]==run
            assert turn(sw,peer,"check")["resume"]==[True]
            turn(sw,peer,"resume",run=run)
            assert len(peer.requests)==3 and stream.READ in peer.requests[-1]["messages"][-1]["content"]
            assert "modified later" not in json.dumps(peer.requests)
            assert stream.PARTIAL not in json.dumps(peer.requests)
            assert f.call("history-tools",stream.CHAT)["items"]==[initial]
        assert marker.read_text()=="modified later"
        assert f.call("messages",stream.CHAT,private=True)["messages"][-1]["content"]=="resumed"
        print("PASS G07 Swift resumes after committed read, no replay despite changed file, only one extra request and one receipt")

def G07waiting():
    from recovery import waiting
    for mode in ("request","agent","full-access"):
        with fixture() as f,waiting(f,mode) as (chat,run,record,peer):
            initial=h.frozen_record(f,chat,run)
            with gui(f,chat) as sw:
                checkpoint=sw("recovery.inspect",chat=chat)["data"]
                assert checkpoint["run"]==run and checkpoint["active"]
                picked,=[r for r in outcome(sw,f,chat) if r.get("resumeRun")==run]
                assert picked["waitingReview"] and "retryRun" not in picked
                assert turn(sw,peer,"check")["resume"][-1] is True
                tool=sw("tools.detail",chat=chat,id=record)
                assert tool["data"]["stage"]=="interrupted" and tool["data"]["started"] is None
                assert len(peer.requests)==2
            denied=f.terminal("--chat-permissions","--revision",1,"recovery-resume",chat,run,reply=b"resume\n",
                decline=h.refuse_write(f,chat,run),code=1,policy=(mode,True))
            assert "denied" in denied["text"]
            with gui(f,chat) as sw:
                final=sw("tools.detail",chat=chat,id=record)
                assert final["status"]=="授权已拒绝" and final["data"]["grantAllowed"] is False
                assert not [r for r in outcome(sw,f,chat) if r.get("resumeRun")==run or r.get("retryRun")==run]
                assert not f.call("receipt-list",chat)["items"]
                with f.sql() as db:
                    assert db.execute("SELECT status,allowed FROM grant_records ORDER BY id").fetchall()==[
                        ("interrupted",0),("denied",0)]
            assert initial==h.frozen_record(f,chat,run)
            print("PASS G07 Swift reopened CLI stop and offered individual review, terminal denial reflected in Swift",mode)


def emit_trace(f,run,enabled=True,large=False):
    import ctypes as C
    for name,args,result in (
         ("dl_trajectory_open",[h.S],h.P),("dl_trajectory_close",[h.P],None),
         ("dl_trajectory_begin",[h.P,h.S,h.S,h.S,h.S,C.c_longlong,h.S],h.P),
         ("dl_trajectory_event",[h.P,h.S,h.S,C.c_size_t],None),
         ("dl_trajectory_finish",[h.P,h.S,C.c_longlong],None)):
        fn=getattr(h.sdk,name)
        fn.argtypes,fn.restype=args,result
    # 独占宿主按正常顺序关闭数据库，避免外部 SQLite 读走冷启动所需的日志文件。
    with f.writer(), f.sql() as db:
        epoch,=db.execute("SELECT epoch FROM trace_chat_epochs WHERE chat='c'").fetchone()
    writer=h.sdk.dl_trajectory_open(os.fsencode(f.root))
    assert writer
    try:
        key=b"synthetic-credential-marker"
        span=h.sdk.dl_trajectory_begin(writer,epoch.encode(),run.encode(),b"loopback",b"chat",0,key)
        assert bool(span)==enabled
        if not enabled:return
        def add(kind,**values):
            body=h.enc(values)
            h.sdk.dl_trajectory_event(span,kind.encode(),body,len(body))
        add("model.request",messages=[dict(content="private-response "+key.decode(),password="forbidden-marker")],
            api_key="forbidden-marker")
        add("reasoning.delta",content="private-reason")
        for i in range(107):
            add("model.progress",sequence=i,content="private-neighbor" if not large else "q"*24576)
        add("model.metrics",input_tokens=17,output_tokens=2,total_tokens=19,usage_present=1)
        add("approval.decision",allowed=False,via="manual",grant=15,wait_ms=30,committed=True)
        h.sdk.dl_trajectory_finish(span,b"completed",1)
    finally:
        h.sdk.dl_trajectory_close(writer)

def trace_review(f,segment,event,answer=b"show\n",expected=0,during=None):
    import pty
    master,slave=pty.openpty()
    try:
        cmd=f.command(("trace-events","c",segment,"review",event),"local")
        child="import os,sys;os.login_tty(int(sys.argv[1]));os.execv(sys.argv[2],sys.argv[2:])"
        with subprocess.Popen([sys.executable,"-IBc",child,str(slave),*cmd],env=f.env,cwd=f.base,
                              pass_fds=(slave,),stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,
                              stderr=subprocess.PIPE) as proc:
            try:
                shown=b""
                sent=False
                os.close(slave)
                slave=-1
                deadline=time.monotonic()+12
                while time.monotonic()<deadline:
                    if not select.select([master],[],[],0.2)[0]:continue
                    block=os.read(master,65536)
                    if not block:break
                    shown+=block
                    if not sent and b"to confirm [cancel]" in shown:
                        assert b"private-" not in shown and str(event).encode() in shown
                        if during:during()
                        os.write(master,answer)
                        sent=True
                assert not proc.communicate(timeout=3)[1] and proc.returncode==expected and sent
                assert not any(b in shown for b in (b"forbidden-marker",b"synthetic-credential-marker",
                                                     b"private-neighbor",b"private-reason"))
                if expected:
                    assert b"private-" not in shown
                else:
                    output=json.loads(shown.splitlines()[-1])
                    assert output["id"]==event and "body" not in output
                summary("REVIEW",segment=segment,event=event,exit=expected,bytes_displayed=len(shown))
                return shown
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
    finally:
        os.close(master)
        if slave>=0:os.close(slave)

def G06():
    with fixture() as f:
        with f.writer():
            f.chat("c","other")
            f.request("trace.segments",chat="c")
        with gui(f) as sw:
            assert sw("trace.status")["data"]["available"]
            assert not sw("trace.config",quota=1048575)["ok"]
            assert sw("trace.config",capture=True,quota=2**21)["data"]["capture"]
            assert f.call("trace-status")["quota"]==2**21
        run="b"*64
        emit_trace(f,run)
        with gui(f) as sw:
            head,=sw("trace.segments",chat="c",run=run)["data"]["items"]
            row,=f.call("trace-segments","c","run",run)["items"]
            seg=row["id"]
            assert head["id"]==seg and row["status"]==head["status"]=="completed"
            def page_all():
                seen=[]
                cursor=None
                while True:
                    params=dict(before=cursor) if cursor else {}
                    page=sw("trace.events",chat="c",segment=seg,query="",kind="",**params)
                    batch=page["data"]
                    cli=f.call("trace-events","c",seg,*(["before",cursor] if cursor else []))
                    assert batch["more"]==cli["has_more"] and batch["nextCursor"]==cli["next_before"]
                    assert [(r["kind"],r["id"]) for r in batch["items"]]==[(r["kind"],r["id"]) for r in cli["items"]]
                    seen+=batch["items"]
                    if not batch["more"]:return seen
                    cursor=batch["nextCursor"]
            seen=page_all()
            ids=[r["id"] for r in seen]
            assert len(seen)>=110 and len(set(ids))==len(seen)
            def follow(last):
                upcoming=[]
                while True:
                    page=f.call("trace-follow","c",seg,*([last] if last else []))
                    upcoming.extend(r["id"] for r in page["items"])
                    if not page["has_more"]:return upcoming
                    last=page["next_after"]
            assert follow(None)==ids[::-1] and not follow(ids[0])
            ui=sw("trace.export",chat="c",segment=seg)
            assert json.loads(ui["formatted"])==ui["data"] and ui["data"]["items"]==seen
            assert "private-response" in ui["formatted"] and "REDACTED" in ui["formatted"]
            for forbidden in ("forbidden-marker","synthetic-credential-marker","private-reason"):
                assert forbidden not in ui["formatted"]
            cli=f.call("trace-export","c",seg)
            assert [r["id"] for r in cli["items"]]==ids and not cli["payloadsIncluded"]
            assert "private-" not in json.dumps(cli) and all("body" not in r for r in cli["items"])
            subset=sw("trace.events",chat="c",segment=seg,kind="approval.",query="manual")
            assert subset["titles"]==["人工确认 · 已拒绝"]
            decision,=f.call("--stdin","trace-events","c",seg,"kind","approval.",body=b"manual")["items"]
            assert not decision["allowed"] and decision["wait_ms"]==30
            assert not sw("trace.export",chat="other",segment=seg)["ok"]
            f.call("trace-export","other",seg,code=1)
            event,=[r["id"] for r in seen if r["kind"]=="model.request"]
            f.call("trace-events","c",seg,"review",event,body=b"show\n",code=64)
            trace_review(f,seg,event,b"no\n",1)
            assert b"private-response" in trace_review(f,seg,event)
            summary("EXPORT",count=len(seen),first=ids[-1],last=ids[0],cli_payloads=False,swift_redaction=True)
            screen=sw("window",page="trace")
            print("TRACE_RENDER",screen["pixelHash"])
            with f.sql("trajectory.sqlite") as db:
                db.executemany("INSERT INTO events(segment,kind,ms,attempt,body,partial) VALUES(?,'source.committed',100,1,?,0)",
                    [(seg,json.dumps(dict(sequence=i))) for i in range(110,169)])
            delta=follow(ids[0])
            assert len(delta)==59 and delta==sorted(set(delta))
            latest=[r["id"] for r in page_all()]
            assert latest==delta[::-1]+ids
            refreshed=sw("refresh",page="trace",busy=True)
            summary("REFRESH",initial=screen["pixelHash"],live=refreshed["pixelHash"],sample=refreshed["ids"][:12],
                    joined=len(latest),tail=delta[-1])
            assert screen["pixelHash"]!=refreshed["pixelHash"]
            sw("refresh",page="trace",busy=False)
            def change():
                with f.sql("trajectory.sqlite") as db:
                    assert db.execute("UPDATE events SET body=? WHERE segment=? AND id=?",(json.dumps(dict(text="new")),seg,event)).rowcount==1
            trace_review(f,seg,event,expected=69,during=change)
        f.terminal("trace-clear","c",reply=b"cancel\n",code=1)
        stale=f.call("trace-status")
        assert stale["segments"]==1
        # 上面的合成更新绕过插入和删除计量，写宿主重开时会校正字节数。首次确认必须失效。
        f.terminal("trace-config","capture","off",reply=b"configure\n",code=69)
        fresh=f.call("trace-status")
        summary("STALE",before=stale["payloadBytes"],after=fresh["payloadBytes"],capture=fresh["capture"])
        assert stale["payloadBytes"]!=fresh["payloadBytes"]
        assert fresh==dict(stale,payloadBytes=fresh["payloadBytes"]) and fresh["capture"]
        assert not f.terminal("trace-config","capture","off",reply=b"configure\n")["capture"]
        emit_trace(f,"d"*64)
        with gui(f) as sw:
            assert not sw("trace.status")["data"]["capture"]
            off,=sw("trace.segments",chat="c",run="d"*64)["data"]["items"]
            omitted,=sw("trace.events",chat="c",segment=off["id"],kind="model.request")["data"]["items"]
            assert omitted["body"]=={"omitted":"detail capture disabled"}
            assert b"unavailable" in trace_review(f,off["id"],omitted["id"])
            assert sw("trace.clear",chat="c")["ok"]
            assert not f.call("trace-status")["segments"]
            assert sw("trace.config",capture=True,quota=2**20)["data"]["quota"]==2**20
        emit_trace(f,"e"*64,large=True)
        partial,=f.call("trace-segments","c")["items"]
        assert partial["partial"]
        with gui(f) as sw:
            status=sw("trace.status")["data"]
            assert status["payloadBytes"]<=status["quota"]==2**20
            assert sw("trace.export",segment=partial["id"],chat="c")["data"]["partial"]
        assert f.terminal("trace-clear","c",reply=b"clear\n")["cleared"]
        assert not f.terminal("trace-config","enabled","off",reply=b"configure\n")["enabled"]
        emit_trace(f,"f"*64,enabled=False)
        with gui(f) as sw:
            state=sw("trace.status")["data"]
            assert not state["enabled"] and not state["segments"]
        print("PASS G06 3-page trace, live window, exact selected event, changed-after-review, private export, capture off, quota and clear")

def G03cli():
    from quotes import verify
    verify("cli",fixture,gui,turn,summary)

def G03swift():
    from quotes import verify
    verify("swift",fixture,gui,turn,summary)

if __name__=="__main__":
    cases=(A05,G01,G02,G02stop,G03,G03cli,G03swift,G04,G04hidden,G04pages,G05,G06,
           G07retry,G07resume,G07cliRetry,G07cliResume,G07paired,G07unknown,G07waiting)
    {fn.__name__:fn for fn in cases}[sys.argv[4]]()
