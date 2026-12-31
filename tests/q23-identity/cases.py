"""同一隔离身份上的真实原包 CLI、Swift 和 SDK 往返，禁止在用户数据根单独执行。"""
from contextlib import closing,contextmanager
from pathlib import Path
import ctypes as C
import hashlib
import json
import os
import stat
import subprocess
import sys
import time

sys.path.insert(0,str(Path(__file__).resolve().parent))
from current import ready,LIB,TESTS
from lab import CLI,WORK,OUT,require,digest,fingerprint
ready()
base=Path.cwd()
root=base/"identity"
folder=base/"project"
host=Path(sys.argv[3])
render,case=sys.argv[4:]
require(sys.flags.optimize==0 and sys.platform=="darwin" and sys.argv[1:3]==[str(CLI),str(LIB)] and
        base.parent==WORK==WORK.resolve() and host.parent.parent==WORK and host==host.resolve() and
        (base/"synthetic23").is_file() and os.environ["HOME"]==str(base/"HOME") and
        os.environ["CFFIXED_USER_HOME"]==str(base/"HOME") and not root.exists(),"测试路径有误")
sys.path.insert(0,str(TESTS))
import cli_desktop_transcript as tr
from cli_desktop_controls import sdk,encode,take,data,S,I,P
from cli_desktop_workspace import read
from cli_desktop_identities import reviewed
from cli_desktop_workspace_plus import ws_apply,ws_terminal
from desktop_fixture_sqlite import connect

sdk.dc_index_pending.argtypes,sdk.dc_index_pending.restype=[P,C.c_uint],I
sdk.dc_identity_knowledge_call.argtypes,sdk.dc_identity_knowledge_call.restype=[P,S,S],P


def event(name,**kw):
    print(json.dumps(dict(event=name,**kw),ensure_ascii=False,sort_keys=True))


def cli(*args,code=0,identity="local",stdin=b""):
    argv=tr.command(root,args,identity)
    p=subprocess.run(argv,input=stdin,capture_output=True,timeout=16)
    event("command",argv=argv,exit=p.returncode,stdin=stdin.decode(),stdout=p.stdout.decode(),stderr=p.stderr.decode())
    assert p.returncode==code,(args,p.returncode,code)
    result=json.loads(p.stdout) if p.stdout else {}
    if not code:
        assert result.get("identity")==identity
    else:
        assert not result or result.get("status")=="error"
    return result


def swift(mode):
    argv=[str(host),"--data-dir",str(root),mode,render]
    event("host",argv=argv)
    p=subprocess.run(argv,stdin=subprocess.DEVNULL,capture_output=True,timeout=32)
    sys.stdout.buffer.write(p.stdout)
    sys.stdout.buffer.write(p.stderr)
    event("return",code=p.returncode)
    assert p.returncode==0,(mode,p.returncode)
    rows=[json.loads(line) for line in p.stdout.splitlines() if line.startswith(b'{')]
    assert rows[-1]==dict(event="complete",mode=mode,host=render)
    return rows


def one(rows,key):
    result,=[r for r in rows if r["event"]==key]
    return result


def init():
    root.mkdir(mode=0o700)
    assert cli("identity-init")["epoch"]==1


def settings(directory,obj):
    raw=encode(obj)
    path=directory/"settings.json"
    path.write_bytes(raw)
    path.chmod(0o600)
    event("settingsInput",path=str(path.relative_to(base)),contents=obj,sha256=digest(raw))
    return path


def legacy():
    init()
    targets=(("local","甲记录","agent"),("cli","乙记录","full-access"),("third","丙记录","request"))
    for who,title,mode in targets:
        if who!="local":
            cli("identity-add",who,title)
        directory=root if who=="local" else root/"Identities"/who
        with stored(directory,who) as h:
            assert sdk.dc_add_chat(h,b"same",title.encode(),b"")
        file=settings(directory,dict(general=dict(defaultPermissionMode=mode)))
        before=file.read_bytes()
        assert read(directory,"permissions.get",chat="same")==dict(mode=mode)
        if who=="local":
            assert cli("settings-show","default-permission")["settings"]["default-permission"]==mode
        assert file.read_bytes()==before
    rows=swift("legacy")
    assert [r["epoch"] for r in rows if r["event"]=="switched"]==[2,3,4]
    assert cli("identity-current")["epoch"]==4
    for who,title,mode in targets:
        directory=root if who=="local" else root/"Identities"/who
        file=directory/"settings.json"
        saved=json.loads(file.read_bytes())
        event("legacyReadback",identity=who,saved=saved,sha256=fingerprint(file),mode=oct(stat.S_IMODE(file.stat().st_mode)))
        assert saved["general"]["defaultPermissionMode"]==mode
        assert stat.S_IMODE(file.stat().st_mode)==0o600
        assert read(directory,"permissions.get",chat="same")==dict(mode=mode)
    assert cli("settings-show","theme")["settings"]["theme"]=="dark"
    assert cli("settings-show","default-permission")["settings"]["default-permission"]=="agent"
    assert cli("session","same")["session"]["title"]=="甲记录"
    cli("session","same",identity="cli",code=69)
    swift("reopen")


@contextmanager
def stored(directory=root,who="local"):
    store=sdk.dc_open(os.fsencode(directory))
    assert store
    try:
        assert sdk.dc_bind_identity(store,who.encode())
        yield store
    finally:
        sdk.dc_close(store)


def corrupt():
    init()
    for obj in ({},{"general":{"defaultPermissionMode":"invalid"}},
                {"showReasoning":1,"general":{"defaultPermissionMode":"full-access"}}):
        path=settings(root,obj)
        original=path.read_bytes()
        cli("settings-show",code=1)
        swift("corrupt")
        assert path.read_bytes()==original


def identity():
    init()
    cli("identity-add","cli","命令甲")
    cli("session-add","same","仅本地")
    rows=swift("identity")
    current=one(rows,"identityFinal")
    assert current["epoch"]==5 and current["current"]=="local"
    added,=[r for r in current["rows"] if r["name"]=="Swift乙"]
    assert cli("identity-current")["epoch"]==5
    assert cli("session","same")["session"]["title"]=="仅本地"
    key=added["id"]
    cli("--revision","5","identity-remove",key)
    pager=cli("identity-list","0","2")
    tail=cli("identity-list","2","2")
    entries=pager["identities"]+tail["identities"]
    assert len(entries)==3 and pager["has_more"] and not tail["has_more"]
    assert {r["id"] for r in entries if r["hidden"]}=={key}
    gui=one(swift("read"),"read")
    assert gui["rows"]==[{k:r[k] for k in gui["rows"][0]} for r in entries]
    cli("--revision","5","identity-restore",key)
    selected=reviewed(root,"local",5,"identity-switch",key,"y",0)
    event("reviewed",command="identity-switch",identity="local",revision=5,target=key,result=selected)
    assert selected["epoch"]==6
    cli("session","same",identity="local",code=69)
    cli("session","same",identity=key,code=1)
    created=one(rows,"createdChat")["chat"]
    assert cli("session",created,identity=key)["session"]["title"]=="新聊天"
    cli("session-add","same","仅乙",identity=key)
    gui=one(swift("read"),"read")
    assert gui["current"]==key and gui["epoch"]==6 and set(gui["chats"])=={"same",created}
    returned=reviewed(root,key,6,"identity-switch","local","y",0)
    event("reviewed",command="identity-switch",identity=key,revision=6,target="local",result=returned)
    assert returned["epoch"]==7 and cli("session","same")["session"]["title"]=="仅本地"


def guest():
    init()
    cli("identity-guest-add",code=64)
    cli("--revision","1","identity-guest-rename","local","测试",code=64)
    cli("--revision","1","identity-guest-promote","local","测试",code=64)
    start=cli("identity-list")
    called=[]
    reject=C.CFUNCTYPE(I,P)
    @reject
    def deny(_):
        called.append(False)
        return 0
    sdk.dc_guest_manage.argtypes,sdk.dc_guest_manage.restype=[P,S,S,C.c_longlong,S,I,reject,P],P
    sdk.dc_guest_bind.argtypes,sdk.dc_guest_bind.restype=[P,S,C.c_longlong],P
    with tr.owner(root) as (catalog,store):
        assert sdk.dc_bind_identity(store,b"local")
        for action in (b"create",b"rename",b"promote"):
            answer=take(sdk.dc_guest_manage(catalog,action,b"unbound",1,b"visitor",int(action==b"promote"),deny,None))
            event("guestDeny",op=action.decode(),denials=len(called),reply=answer)
            assert not answer["ok"] and answer["error"]=="guest_change_denied"
        assert len(called)==3
        assert not sdk.dc_guest_bind(catalog,b"local",1)
    assert cli("identity-list")==start
    (root/"guest.locked").write_bytes(b"locked")
    before={str(p.relative_to(root)):fingerprint(p) for p in root.rglob("*") if p.is_file()}
    for command in ("identity-current","identity-list","sessions","models"):
        cli(command,code=69)
    cli("identity-add","forbidden","未授权",code=69)
    swift("locked")
    assert not (root/"Identities/forbidden").exists()
    assert before=={str(p.relative_to(root)):fingerprint(p) for p in root.rglob("*") if p.is_file()}
    event("guarded",files=len(before),unchanged=True)


@contextmanager
def sql():
    with tr.database(root) as db,db:
        db.create_function("dunlin_attachment_writer_v1",0,lambda:1)
        yield db


def seed():
    init()
    folder.mkdir(mode=0o700)
    (folder/"keep.txt").write_text("留在项目\n")
    with stored() as h:
        def request(op,**kw):
            return data(sdk.dc_workspace_request(h,encode(dict(op=op,**kw))))
        request("projects.create",id="proj",name="隔离项目",path=str(folder),model="",policy="readOnly",
                instructions="",bookmark="",context=[])
        for key in ("origin","other"):
            body=dict(title="记录"+key,messages=[dict(role="user",content="记录 snowfalcon"),
                dict(role="assistant",content="第一次答复"),dict(role="user",content="最后一问\n草稿🍃\n"),
                dict(role="assistant",content="不能重放")])
            assert sdk.dc_transcript_restore(h,key.encode(),b"local",encode(body))
            event("dc_transcript_restore",id=key,input=body)
        request("chats.update",id="origin",field="project",value="proj")
        request("chats.update",id="origin",field="draft",value="原稿")
        assert sdk.dc_index_pending(h,100)==0


def stable():
    assert (folder/"keep.txt").read_text()=="留在项目\n"
    with sql() as db:
        assert not db.execute("SELECT chat FROM run_records").fetchall()
    event("noEffects",runs=0,projectFile=fingerprint(folder/"keep.txt"))


def lookup():
    seed()
    with stored() as h:
        for n in range(103):
            assert sdk.dc_add_chat(h,("extra%d"%n).encode(),b"filler",b"")
        assert sdk.dc_add_chat(h,b"far",b"end",b"")
    # 归档正文没有原消息时间，先确认无日期不会进入时间筛选，再注入带原始毫秒时间的记录。
    query=("session-search","snowfalcon","in","messages")
    now=time.time_ns()//1000000
    assert not cli(*query,"since",str(now-604800000))["hits"]
    with sql() as db:
        for chat,ts in [("origin",now-4000),("other",now-864000000)]:
            state=json.loads(db.execute("SELECT state FROM chats WHERE id=?",(chat,)).fetchone()[0])
            state["messages"][0]["_dunlin_time"]=ts
            db.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(state),chat))
            event("messageTime",chat=chat,time=ts)
    cli("session-pin","origin")
    cli("session-archive","far")
    with sql() as db:
        db.execute("UPDATE chats SET updated=1 WHERE id='far'")
    pages=[cli("sessions",str(start),"100") for start in (0,100,106)]
    assert [len(p["chats"]) for p in pages]==[100,6,0]
    assert len({r["id"] for p in pages for r in p["chats"]})==106
    assert pages[0]["chats"][0]["id"]=="origin" and pages[1]["chats"][-1]["id"]=="far"
    assert cli("session","far")["session"]==pages[1]["chats"][-1]
    filtered=cli("session-search","project","proj","pinned","true","active","false","archived","false")
    assert [r["id"] for r in filtered["chats"]]==["origin"]
    assert not cli("session-search","active","true")["chats"]
    assert not cli("session-search","since",str(2**63-1))["chats"]
    query=("session-search","snowfalcon","in","messages")
    assert {r["id"] for r in cli(*query)["hits"]}=={"origin","other"}
    hits=cli(*query,"project","proj")["hits"]
    assert len(hits)==1 and hits[0]["sequence"]==0 and hits[0]["id"]=="origin"
    assert not cli(*query,"since",str(2**63-1))["hits"]
    rows=swift("lookup")
    text=next(r for r in rows if r["event"]=="chat" and r["id"]=="origin")
    assert text["jump"]==0 and text["texts"]==[r["content"] for r in cli("messages","origin")["messages"]]
    stable()


def metadata():
    seed()
    cli("session-add","cli-chat","临时标题")
    cli("session-add","cli-chat","冲突",code=1)
    cli("--revision","2","session-add","bad","过期","proj",code=1)
    cli("session-rename","cli-chat","命令端标题")
    cli("session-pin","cli-chat")
    cli("session-archive","cli-chat")
    rows=swift("metadata")
    chat=cli("session","cli-chat")["session"]
    assert chat["title"]=="Swift 改名 雨燕" and not chat["pinned"] and not chat["archived"]
    created=[r for r in rows if r["event"]=="createdChat"]
    assert [r["project"] for r in created]==["","proj"]
    for r in created:
        key=r["chat"]
        actual=cli("session",key)["session"]
        assert actual["title"]==r["title"] and actual["project"]==r["project"] and not actual["active"]
        assert not cli("messages",key)["messages"] and read(root,"permissions.get",chat=key)=={"mode":"request"}
    stable()


def active():
    seed()
    chat="ordinary"
    cli("session-add",chat,"未结束")
    with sql() as db:
        state=dict(version=2,active=True,rounds=1,messages=[])
        db.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(state),chat))
    initial=cli("session",chat)["session"]
    assert initial["active"] and not initial["archived"]
    swiftResult=one(swift("active"),"archiveResult")
    persisted=cli("session",chat)["session"]
    assert persisted["active"] and persisted["archived"]==swiftResult["archived"]
    if persisted["archived"]:
        cli("session-unarchive",chat)
    argv=tr.command(root,["session-archive",chat])
    p=subprocess.run(argv,input=b"",capture_output=True,timeout=15)
    event("activeArchive",argv=argv,exit=p.returncode,stdout=p.stdout.decode(),stderr=p.stderr.decode())
    result=cli("session",chat)["session"]
    swift("read")
    stable()
    assert not persisted["archived"] and p.returncode!=0 and not result["archived"] and result["active"],"未结束检查点不应归档"


def draft():
    seed()
    before=cli("messages","origin")
    cli("--stdin","attachment-add","origin","例子.txt",stdin="未发送的文件".encode())
    queue=cli("attachment-list","origin")
    assert len(queue["items"])==1
    first=cli("draft","origin")
    assert first["draft"]=="原稿"
    body="命令草稿\r\n尾行\n".encode()
    saved=cli("--stdin","draft-save","origin",first["etag"],stdin=body)
    assert saved["bytes"]==len(body)
    fresh=cli("draft","origin")
    assert fresh["draft"].encode()==body and fresh["etag"]==saved["etag"]!=first["etag"]
    rows=swift("draft")
    gui=one(rows,"draft")
    current=cli("draft","origin")
    assert current["draft"]==gui["after"] and current["bytes"]==gui["bytes"]
    cli("--stdin","draft-save","origin",saved["etag"],stdin=b"stale",code=1)
    cli("draft-clear","origin",saved["etag"],code=1)
    assert current==cli("draft","origin")
    swift("clear")
    clear=cli("draft","origin")
    assert clear["draft"]=="" and clear["bytes"]==0 and clear["etag"]!=current["etag"]
    assert cli("attachment-list","origin")==queue and cli("messages","origin")==before
    stable()


def branch():
    seed()
    source=cli("messages","origin")["messages"]
    draft=cli("draft","origin")
    result=one(swift("branch"),"branch")
    child=result["child"]
    action=("session-edit","origin","cli-fork")
    plan=cli(*action,"preview")
    created=ws_terminal(root,*action,"confirm",plan["digest"])
    event("reviewed",command=action,digest=plan["digest"],result=created)
    assert created["through"]==1 and created["sent"] is False
    for key in (child,"cli-fork"):
        assert cli("messages",key)["messages"]==source[:2]
        assert cli("draft",key)["draft"]==source[2]["content"]==result["draft"]
        assert read(root,"permissions.get",chat=key)["mode"]=="request"
        assert cli("session",key)["session"]["project"]=="proj"
    assert cli("messages","origin")["messages"]==source and cli("draft","origin")==draft
    assert {child,"cli-fork"}<=set(one(swift("read"),"read")["chats"])
    stable()


def knowledge(op,**fields):
    with stored() as h:
        result=data(sdk.dc_identity_knowledge_call(h,b"local",encode(dict(op=op,scope="global",scopeID="",**fields))))
        event("knowledge",operation=op,request=fields,response=result)
        return result


def single():
    seed()
    for chat in ("origin","other"):
        source=read(root,"chat.messages",chat=chat)[0]
        knowledge("memory.create",id="m-"+chat,subject="local",kind="preference",sourceChat=chat,
                  sourceSequence=0,sourceHash=source["sourceHash"],text="合成来源 "+chat)
    knowledge("memory.create",id="independent",subject="local",kind="preference",text="独立记录")
    initial=knowledge("memory.list")["rows"]
    assert len(initial)==3
    for chat,mode in (("origin","keep-memories"),("other","delete-memories")):
        action=("session-delete",chat,mode)
        preview=cli(*action,"preview")
        assert preview["cleanup"]["preservable"]==preview["cleanup"]["memories"]==1
        reply=ws_terminal(root,*action,"confirm",preview["digest"],reply=b"no\n",code=1)
        event("declined",command=action,digest=preview["digest"],reply=reply)
        assert cli("session",chat)["session"]["id"]==chat
    assert knowledge("memory.list")["rows"]==initial
    rows=swift("single")
    assert len([r for r in rows if r["event"]=="deleted" and r["count"]==1])==2
    retained={r["id"]:r for r in knowledge("memory.list")["rows"]}
    assert set(retained)=={"independent","m-origin"} and retained["m-origin"]["independent"]
    assert retained["independent"]==next(r for r in initial if r["id"]=="independent")
    assert not cli("sessions")["chats"]
    assert not cli("session-search","snowfalcon","in","messages")["hits"]
    stable()


def archive():
    seed()
    plain=tr.VISIBLE
    with stored() as h:
        assert sdk.dc_transcript_restore(h,b"source",b"local",encode(plain))
        data(sdk.dc_workspace_request(h,encode(dict(op="chats.update",id="source",field="draft",value="草稿不可导出"))))
        data(sdk.dc_workspace_request(h,encode(dict(op="chats.update",id="source",field="project",value="proj"))))
    messages=[
        dict(role="system",content="private-system"),
        dict(role="user",content="private-payload",_dunlin_display=plain["messages"][0]["content"]),
        dict(role="user",content="private-reference",_dunlin_reference={"source":"private-reference"}),
        dict(role="assistant",content=None,tool_calls=[dict(id="private-tool",type="function",
             function=dict(name="write_file",arguments='{"path":"must-not-exist","text":"private-tool"}'))]),
        dict(role="tool",content="private-tool",tool_call_id="private-tool"),
        dict(plain["messages"][1],reasoning_content="private-reasoning")]
    state=dict(version=1,active=False,rounds=1,messages=messages)
    event("inputArchive",state=state,visible=plain)
    with sql() as db:
        db.execute("UPDATE chats SET state=? WHERE id='source'",(json.dumps(state),))
    with stored() as h:
        raw=tr.archive(h,"source")
        assert json.loads(raw)==plain
    md=("# 备份 / chat\n\n## 用户\n\nprivate-body 🐦\n下一行\n\n\n"
        "## 助手\n\nprivate-answer / 保留标点。\r\n\n").encode()
    for cmd,filename,buf in ((tr.EXPORT,"cli.json",raw),(tr.MARKDOWN,"cli.md",md)):
        output=base/filename
        result=tr.terminal(root,cmd,"source",output,expected=buf)
        assert output.read_bytes()==buf and result["sha256"]==digest(buf)
        event("reviewed",command=[cmd,"source",str(output)],result=result,contents=buf.decode())
    before=cli("sessions")
    (base/"link.json").symlink_to(base/"cli.json")
    (base/"invalid.json").write_bytes(b'{"messages":[{"role":"system","content":"hidden"}],"title":"foo"}')
    (base/"nul.json").write_bytes(raw+b"\x00")
    with (base/"large.json").open("xb") as file:
        file.write(raw)
        file.truncate(8388609)
    for source in ("invalid.json","nul.json","large.json","link.json","cli.md"):
        cli(tr.PREVIEW,base/source,code=1)
    cancelled=tr.terminal(root,tr.RESTORE,"cancelled",base/"cli.json",answer=b"cancel\n",code=1)
    event("declined",command=[tr.RESTORE,"cancelled","cli.json"],reply=cancelled)
    assert before==cli("sessions")
    rows=swift("archive")
    restored=one(rows,"import")["id"]
    assert (base/"cli.json").read_bytes()==b"{}"
    for filename,buf in [("swift.json",raw),("swift.md",md)]:
        file=base/filename
        assert file.read_bytes()==buf
        event("file",filename=filename,contents=buf.decode(),bytes=len(buf),sha256=digest(buf),
              mode=oct(stat.S_IMODE(file.stat().st_mode)))
    assert cli(tr.PREVIEW,base/"swift.json")==tr.summary(raw)
    reply=tr.terminal(root,tr.RESTORE,"cli-copy",base/"swift.json",expected=raw)
    event("reviewed",command=[tr.RESTORE,"cli-copy","swift.json"],result=reply)
    assert reply==tr.summary(raw,"cli-copy")
    assert len(cli("sessions")["chats"])==len(before["chats"])+2
    with stored() as h:
        for chat in ("source",restored,"cli-copy"):
            assert tr.archive(h,chat)==raw
    for chat in (restored,"cli-copy"):
        assert read(root,"permissions.get",chat=chat)["mode"]=="request"
        assert not cli("draft",chat)["draft"] and not cli("session",chat)["session"]["project"]
        with sql() as db:
            checkpoint,workspace=db.execute("SELECT state,workspace FROM chats WHERE id=?",(chat,)).fetchone()
            assert json.loads(checkpoint)==dict(version=1,rounds=0,active=False,messages=plain["messages"])
            assert Path(workspace)==root/"Chat Workspace"
    assert cli("draft","source")["draft"]=="草稿不可导出"
    assert not list(base.rglob("must-not-exist"))
    stable()


def batch():
    seed()
    for chat in ("first","second","third"):
        cli("session-add",chat,chat)
    cli("session-archive","third")
    changes=root/"changes"
    changes.mkdir(exist_ok=True)
    for key in ("origin","other","third"):
        (changes/(key+".json")).write_bytes(b"owned")
    with sql() as db:
        for key,flags in [("first",dict(active=True)),("second",dict(pending_operation="owned")),("third",dict(pending="owned"))]:
            state=dict(version=2,active=False,rounds=1,messages=[])
            state.update(flags)
            db.execute("UPDATE chats SET state=? WHERE id=?",(json.dumps(state),key))
            event("protected",chat=key,state=state)
        db.execute("CREATE TRIGGER stop_one BEFORE DELETE ON chats WHEN OLD.id='origin' "
                   "BEGIN SELECT RAISE(ABORT,'synthetic abort'); END")
    plan=cli("session-delete-batch","preview")
    assert plan["protected"]==3 and plan["eligible"]==2 and plan["archived"]==1
    if case in ("protected","protectedarchive","protectedone"):
        for key in ("first","second","third"):
            cli("session-delete",key,"delete-memories","preview",code=1)
        observed=one(swift(case),"committed")
        cold=cli("sessions")["chats"]
        left={r["id"] for r in cold}
        assert left==set(observed["left"])
        event("afterDeletion",cold=sorted(left),changes=sorted(p.name for p in changes.glob("*.json")))
        stable()
        if case=="protectedone":
            assert observed["target"]==["first"] and left-{"first"}=={"second","third","origin","other"}
        else:
            expected={"first","second","third","origin"}
            if case=="protectedarchive":
                expected.add("other")
            assert left==expected,"批量删除不得清理预览保护的未决检查点"
        return
    swift("partial")
    assert {r["id"] for r in cli("sessions")["chats"]}=={"first","second","third","origin"}
    assert {f.name for f in changes.glob("*.json")}=={"origin.json","third.json"}
    assert len(cli("messages","origin")["messages"])==4
    with sql() as db:
        db.execute("DROP TRIGGER stop_one")
        db.execute("UPDATE chats SET state=NULL")
    swift("finish")
    assert not cli("sessions")["chats"] and not list(changes.glob("*.json"))
    stable()


def migration():
    init()
    with stored():
        pass
    def compare(kind,exists):
        result=cli("session-migration")
        row=one(swift("migration"),"migration")
        assert result==dict(identity="local",**{k:v for k,v in row.items() if k!="event"})
        assert result["kind"]==kind and result["backupExists"] is exists and result["created"]>0
        assert result["version"]==1
    compare("initial_format",False)
    cli("session-migration","ignored",code=64)
    cli("--revision","1","session-migration",code=64)
    cli("session-migration",identity="someone",code=69)
    path="Backups/before-chat-workspaces-v1-Q23abc.sqlite"
    target=root/path
    target.parent.mkdir(mode=0o700,exist_ok=True)
    target.write_bytes(b"test")
    with sql() as db:
        db.execute("UPDATE desktop_workspace_migration SET kind='upgrade_backup',backup=?,backup_bytes=4",(path,))
    compare("upgrade_backup",True)
    target.write_bytes(b"other")
    compare("upgrade_backup",False)
    assert target.read_bytes()==b"other"
    with sql() as db:
        db.execute("UPDATE desktop_workspace_migration SET kind='prior_guard_record_missing',backup='',backup_bytes=0")
    compare("prior_guard_record_missing",False)


def indexfault():
    seed()
    path=root/"history.sqlite"
    assert path.is_file()
    path.rename(base/"history-private.sqlite")
    path.mkdir(mode=0o700)
    cli("session-search","snowfalcon","in","messages",code=1)
    assert len(cli("messages","origin")["messages"])==4
    swift("indexfault")
    assert path.is_dir()
    stable()


def reference():
    seed()
    with sql() as db:
        state=json.loads(db.execute("SELECT state FROM chats WHERE id='other'").fetchone()[0])
        state["messages"][0]["_dunlin_reference"]=dict(source="synthetic23")
        db.execute("UPDATE chats SET state=? WHERE id='other'",(json.dumps(state),))
    hits=cli("session-search","snowfalcon","in","messages")["hits"]
    assert [r["id"] for r in hits]==["origin"]
    rows=swift("reference")
    observed=one(rows,"referenceSearch")
    assert one(rows,"chat")["roles"][0]=="reference"
    stable()
    assert {r["chat"] for r in observed["hits"]}=={"origin"},"引用被显示为用户正文命中"


def rich():
    seed()
    attachment=cli("--stdin","attachment-add","origin","proof.txt",stdin=b"held attachment\n")["items"][0]
    latest=dict(role="user",content="hidden payload",_dunlin_display="带附件的问题\n",
                _dunlin_attachments=[dict(attachment,mime="text/plain; charset=utf-8")])
    sdk.dunlin_json_parse.argtypes,sdk.dunlin_json_parse.restype=[S,C.c_size_t],P
    sdk.dc_attachment_message_hash.argtypes,sdk.dc_attachment_message_hash.restype=[P,S],I
    sdk.json_object_put.argtypes,sdk.json_object_put.restype=[P],I
    encoded=encode(latest)
    msg=sdk.dunlin_json_parse(encoded,len(encoded))
    assert msg
    key=C.create_string_buffer(65)
    try:
        assert sdk.dc_attachment_message_hash(msg,key)==1
    finally:
        sdk.json_object_put(msg)
    # 只造已提交的历史记录，资源由包内命令写入。原件哈希经 C 实现计算，禁止实际派发工具。
    tool=dict(role="assistant",content=None,tool_calls=[dict(id="recorded",type="function",
        function=dict(name="read_file",arguments='{"path":"sample.txt"}'))])
    state=dict(version=1,rounds=1,active=False,messages=[
        dict(role="user",content="记录 snowfalcon"),tool,
        dict(role="tool",content="已记录的结果",tool_call_id="recorded"),
        dict(role="assistant",content="工具之后的答复"),latest,
        dict(role="assistant",content="不能重放")])
    event("richInput",state=state,attachmentHash=key.value.decode())
    with sql() as db:
        assert db.execute("INSERT INTO attachment_messages(scope,owner,seq,id,sha,name,kind,source_hash) "
            "SELECT scope,owner,4,id,sha,name,kind,? FROM attachment_drafts WHERE scope=1 AND owner='origin'",
            (key.value.decode(),)).rowcount==1
        assert db.execute("DELETE FROM attachment_drafts WHERE scope=1 AND owner='origin'").rowcount==1
        db.execute("UPDATE chats SET state=? WHERE id='origin'",(json.dumps(state),))
    before=read(root,"chat.messages",chat="origin")
    assert before[-2]["attachment"]["sha256"]==attachment["sha256"]
    old=cli("draft","origin")
    result=one(swift("rich"),"rich")
    action=("session-edit","origin","terminal")
    plan=cli(*action,"preview")
    created=ws_terminal(root,*action,"confirm",plan["digest"])
    event("reviewed",command=action,digest=plan["digest"],result=created)
    assert created["through"]==result["through"]==3 and created["sent"] is False
    for child in (result["child"],"terminal"):
        assert read(root,"chat.messages",chat=child)==[m for m in before if m["sequence"]<4]
        assert cli("draft",child)["draft"]==latest["_dunlin_display"]==result["draft"]
        assert not cli("attachment-list",child)["items"]
        assert read(root,"permissions.get",chat=child)["mode"]=="request"
    assert cli("draft","origin")==old and read(root,"chat.messages",chat="origin")==before
    with sql() as db:
        assert db.execute("SELECT owner,seq,id FROM attachment_messages").fetchall()==[("origin",4,attachment["id"])]
        assert db.execute("SELECT data FROM attachment_resources WHERE sha=?",(attachment["sha256"],)).fetchone()[0]==b"held attachment\n"
    stable()


def queued():
    seed()
    # 仅创建待处理的记录，未启动执行器，无密钥，无服务端。
    with stored() as h:
        model=dict(endpoint="http://127.0.0.1:9/v1",authentication="none",protocolName="chat",
                   id="m",name="未调用",model="synthetic",maxOutput=512,contextLimit=8192)
        config=data(sdk.dc_workspace_request(h,encode(dict(op="config.save",models=[model],providers=[],revision=0))))
        assert config["revision"]==1
    assert not cli("agent-list")["jobs"]
    job=cli("--revision","1","--stdin","agent-create","hold","proj","m",stdin="仅存排队记录".encode())["job"]
    assert job["state"]=="queued" and job["chat"]=="agent-hold"
    assert cli("agent-list")["jobs"]==[job]
    cli("session-archive","other")
    sessions=cli("sessions")["chats"]
    assert {r["id"] for r in sessions}=={"origin","other",job["chat"]}
    plan=cli("session-delete-batch","preview")
    assert plan["sessions"]==plan["eligible"]==3 and plan["archived"]==1
    ui=one(swift("read"),"read")
    assert set(ui["chats"])=={r["id"] for r in sessions}
    assert cli("agent-list")["jobs"]==[job]
    action=("session-delete-batch","confirm",plan["digest"])
    for answer in (b"no\n",b"yes\nno\n"):
        result=ws_terminal(root,*action,reply=answer,code=1)
        event("declineBatch",args=action,answers=answer.decode(),result=result)
        assert cli("sessions")["chats"]==sessions and cli("agent-list")["jobs"]==[job]
    result=ws_terminal(root,*action,reply=b"yes\nyes\n")
    event("confirmBatch",args=action,result=result)
    assert result["deleted"]==3 and result["remaining"]==0 and result["complete"]
    assert not cli("sessions")["chats"] and not cli("agent-list")["jobs"]
    stable()


def screen():
    seed()
    cli("identity-add","cli","命令甲")
    cli("session-archive","other")
    rows=swift(case)
    if case=="screen":
        assert len([r for r in rows if r["event"]=="layout"])==4
        assert cli("identity-current")["identity"]=="local"
    else:
        assert cli("identity-current",identity="cli")["epoch"]==2


def guestbound():
    init()
    import offline
    assert offline.LIB==LIB
    offline.api()
    person,guest=offline.guests(root)
    entries=cli("identity-list")["identities"]
    assert any(r["id"]==person["id"] and r["kind"]=="person" for r in entries)
    assert any(r["id"]==guest["id"] and r["kind"]=="guest" for r in entries)
    cli("sessions",identity=guest["id"],code=69)
    cli("--revision",str(guest["guestRevision"]),"identity-guest-rename",guest["id"],"取消",code=64)
    cli("--revision",str(guest["guestRevision"]),"identity-guest-promote",guest["id"],"取消",code=64)
    assert cli("identity-list")["identities"]==entries
    rows=swift("guestbound")
    result=one(rows,"guestHistoryRead")
    assert result["lines"]==["乙访客","乙访客答复"] and result["id"]==guest["id"]
    assert result["locked"] and not result["ordinary"] and not result["authentication"]
    assert (root/"guest.locked").is_file()
    for command in ["sessions","identity-current","identity-list"]:
        cli(command,code=69)
    swift("locked")
    for row in [person,guest]:
        with offline.sql(Path(row["directory"])) as db:
            assert not db.execute("SELECT id FROM run_records").fetchall()
            assert db.execute("SELECT id FROM chats").fetchall()==[("guest-chat",)]
    event("guestColdReopen",guest=guest["id"],owner=person["id"],runs=0)


def stopped():
    import offline
    assert offline.LIB==LIB
    seed()
    cli("session-add","tick","合成中断调度")
    with sql() as db:
        offline.schedule_fixture(db,"tick")
        before=offline.snapshot(db,"tick")
    for option in ["keep-memories","delete-memories"]:
        result=cli("session-delete","tick",option,"preview",code=1)
        assert "stopped schedule" in str(result) and "Dunlin Copilot" in str(result)
    plan=cli("session-delete-batch","preview")
    assert plan["protected"]==1 and plan["eligible"]==2
    with sql() as db:
        assert before==offline.snapshot(db,"tick")
        assert db.execute("SELECT run,state FROM session_schedule_receipts").fetchall()==[("tick",5)]
    rows=swift("stopped")
    assert [r["count"] for r in rows if r["event"]=="stoppedCommit"]==[0,0,1]
    assert {r["id"] for r in cli("sessions")["chats"]}=={"origin","other"}
    with sql() as db:
        assert not db.execute("SELECT run FROM session_schedule_receipts").fetchall()
        assert not db.execute("SELECT id FROM session_schedules").fetchall()
    stable()


def batchreview():
    init()
    changes=root/"changes"
    changes.mkdir(exist_ok=True)
    for key in ["free","pending","changed","outside"]:
        cli("session-add",key,key)
        (changes/(key+".json")).write_bytes(b"owned")
        if key!="outside":cli("session-archive",key)
    with sql() as db:
        db.execute("UPDATE chat_properties SET draft='甲甲' WHERE chat='changed'")
        state=json.dumps(dict(version=2,messages=[],active=False,pending_operation="held"))
        db.execute("UPDATE chats SET state=? WHERE id='pending'",(state,))
    plan=cli("session-delete-batch","preview")
    assert plan["protected"]==1 and plan["archived"]==3 and plan["eligible"]==3
    cli("session-delete","pending","delete-memories","preview",code=1)
    result=one(swift("batchreview"),"batchCommit")
    expected={"outside","pending","changed"}
    assert result["count"]==1 and set(result["kept"])==expected
    assert {r["id"] for r in cli("sessions")["chats"]}==expected
    assert {r.stem for r in changes.glob("*.json")}==expected
    with sql() as db:
        assert db.execute("SELECT state FROM chats WHERE id='pending'").fetchone()==(state,)
        assert db.execute("SELECT draft FROM chat_properties WHERE chat='changed'").fetchone()==("乙乙",)
    event("coldRead",ids=sorted(expected),draft="乙乙",pending=True,changes=sorted(expected))


def pendingarchive():
    from archive_probe import pendingarchive as exercise_archive
    exercise_archive(root,init,cli,sql,tr.command,event)


def livearchive():
    from archive_probe import readonly
    init()
    ids=["grant","issued","lease","revoking","free"]
    for name in ids:cli("session-add",name,name)
    def observed():
        with readonly(root) as db:
            flags=dict(db.execute("SELECT chat,archived FROM chat_properties").fetchall())
            grants=db.execute("SELECT * FROM grant_records ORDER BY id").fetchall()
            leases=db.execute("SELECT * FROM capability_leases ORDER BY id").fetchall()
        event("retainedState",flags=flags,grants=grants,leases=leases)
        return flags,grants,leases
    argv=[str(host),"--data-dir",str(root),"livearchive",render]
    event("host",argv=argv)
    with subprocess.Popen(argv,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as p:
        try:
            end=time.monotonic()+16
            while not (base/"writer-open").exists():
                assert p.poll() is None and time.monotonic()<end
                time.sleep(0.02)
            # 唯一写宿主在 Swift 进程内。只从专用测试连接布置待决记录，防止额外开库触发恢复。
            with closing(connect(root/"conversations.sqlite")) as db,db:
                for key,status in [("grant","awaiting"),("issued","issued_once")]:
                    db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES(?,'none','{}','test',?)",
                               (key,status))
                for key,status in [("lease","active"),("revoking","revoking")]:
                    db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state)"
                               " VALUES(?,'local',?,'test','test','test',1,99999999999,?)",(key,key,status))
            flags,grants,leases=observed()
            assert flags==dict.fromkeys(ids,0) and len(grants)==len(leases)==2
            cli("session-archive","free",code=69)
            assert observed()==(flags,grants,leases)
            (base/"fixture-ready").touch(exist_ok=False)
            output,_=p.communicate(timeout=30)
            sys.stdout.buffer.write(output)
            assert p.returncode==0
        finally:
            if p.poll() is None:
                p.terminate()
                sys.stdout.buffer.write(p.communicate(timeout=5)[0])
    results=[json.loads(line) for line in output.splitlines() if line.startswith(b"{")]
    assert results[-1]==dict(event="complete",mode="livearchive",host=render)
    assert [(r["id"],r["archived"]) for r in results if r["event"]=="liveArchive"]==[(k,k=="free") for k in ids]
    flags["free"]=1
    assert observed()==(flags,grants,leases)
    for k in ids:assert cli("session",k)["session"]["archived"]==(k=="free")
    assert observed()==(flags,grants,leases)


def crossstop():
    import offline,stopcli
    from archive_probe import readonly
    assert stopcli.LIB==offline.LIB==LIB
    stopcli.cli,stopcli.root=CLI,root
    seed()
    cli("session-add","tick","合成中断调度")
    with sql() as db:
        offline.schedule_fixture(db,"tick")
        receipt=db.execute("SELECT * FROM session_schedule_receipts").fetchall()
        assert len(receipt)==1
    digest=stopcli.preview("tick")
    def pin():
        rows=swift("pinreview")
        assert set(one(rows,"opened")["chats"])=={"tick","origin","other"}
        assert [r["eligible"] for r in rows if r["event"]=="batchPreview"]==[[]]
        stamps=[r["review"] for r in rows if r["event"]=="stoppedPreview"]
        assert len(stamps)==len(set(stamps))==2
        assert one(rows,"changedWhileReviewing")==dict(event="changedWhileReviewing",id="tick",pinned=True,deleted=False)
    stopcli.terminal("tick",stopcli.DROP,digest,["yes","yes"],69,pin)
    initial=cli("session","tick")["session"]
    assert initial["pinned"] and initial["active"]
    with readonly(root) as db:
        assert db.execute("SELECT * FROM session_schedule_receipts").fetchall()==receipt
    fresh=stopcli.preview("tick")
    assert digest!=fresh
    result=stopcli.terminal("tick",stopcli.DROP,fresh,["yes","yes"],0)
    assert result["chat"]=="tick" and result["stoppedSchedule"] and result["deleted"]
    with readonly(root) as db:
        assert not db.execute("SELECT * FROM session_schedule_receipts").fetchall()
        assert not db.execute("SELECT * FROM run_records").fetchall()
    assert set(one(swift("read"),"read")["chats"])=={"origin","other"}
    assert {x["id"] for x in cli("sessions")["chats"]}=={"origin","other"}
    stable()


if __name__=="__main__":
    choices=dict(screen=screen,button=screen,legacy=legacy,identity=identity,guest=guest,corrupt=corrupt,active=active,lookup=lookup,metadata=metadata,
        draft=draft,branch=branch,single=single,archive=archive,batch=batch,migration=migration,reference=reference,
        rich=rich,queued=queued,indexfault=indexfault,protected=batch,protectedone=batch,protectedarchive=batch,
        guestbound=guestbound,stopped=stopped,batchreview=batchreview,pendingarchive=pendingarchive,
        livearchive=livearchive,crossstop=crossstop)
    choices[case]()
    print("PASS",case)
